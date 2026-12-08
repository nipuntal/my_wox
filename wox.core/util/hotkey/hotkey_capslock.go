package hotkey

import (
	"fmt"
	"sync"
	"time"
	"wox/util"
	"wox/util/keyboard"
)

const (
	darwinSyntheticCapsEventIgnoreMs        = 150
	capsLockComboCallbackReleaseMaxWait     = 1500 * time.Millisecond
	capsLockComboCallbackReleasePollDelay   = 15 * time.Millisecond
	capsLockComboCallbackReleaseSettleDelay = 15 * time.Millisecond
)

type capsLockComboTracker struct {
	capsPressed           bool
	comboTriggered        bool
	capsPressedAt         int64
	capsLockStateCaptured bool
	capsLockStateBefore   bool
	capsLockStateRestored bool
	passthroughCapsEvents int
	ignoreCapsEventsUntil int64
	pressedKeys           map[keyboard.Key]bool
}

func newCapsLockComboTracker() *capsLockComboTracker {
	return &capsLockComboTracker{
		pressedKeys: map[keyboard.Key]bool{},
	}
}

func (t *capsLockComboTracker) HandleEvent(event keyboard.RawKeyEvent, allowCapsLockReplay bool) (keyboard.Key, bool) {
	if event.Key == keyboard.KeyCapsLock {
		// Both Windows and Linux use the same capture-and-restore approach:
		// capture the CapsLock state on key-down, then explicitly set the
		// target state on key-up. On Linux, the system also sees the raw
		// CapsLock events (evdev is read-only), so the restore step toggles
		// the state back if a combo was triggered.
		return t.handleStateCaptureCapsLockEvent(event, allowCapsLockReplay)
	}

	return t.handleDefaultNonCapsLockEvent(event)
}

func (t *capsLockComboTracker) handleDefaultCapsLockEvent(event keyboard.RawKeyEvent, allowCapsLockReplay bool) (keyboard.Key, bool) {
	if event.Key == keyboard.KeyCapsLock {
		if t.passthroughCapsEvents > 0 {
			t.passthroughCapsEvents--
			return keyboard.KeyUnknown, false
		}

		if event.Type == keyboard.EventTypeKeyDown {
			t.capsPressed = true
			t.comboTriggered = false
			return keyboard.KeyUnknown, true
		}

		shouldReplayCaps := allowCapsLockReplay && shouldReplayCapsLockPress(t.comboTriggered)
		t.capsPressed = false
		t.comboTriggered = false
		t.pressedKeys = map[keyboard.Key]bool{}
		if shouldReplayCaps {
			t.passthroughCapsEvents = 2
			util.Go(util.NewTraceContext(), "replay single Caps Lock press", func() {
				if err := keyboard.SimulateCapsLockPress(); err != nil {
					util.GetLogger().Warn(util.NewTraceContext(), fmt.Sprintf("failed to replay single Caps Lock press: %s", err.Error()))
				}
			})
		}
		return keyboard.KeyUnknown, true
	}

	return keyboard.KeyUnknown, false
}

// handleStateCaptureCapsLockEvent keeps Caps Lock behavior aligned by setting
// the final toggle state explicitly after the combo sequence completes.
//
// On Windows: the WH_KEYBOARD_LL hook consumes the raw CapsLock event, so the
// system never toggles. We capture the pre-toggle state on key-down and set
// the target state explicitly on key-up.
//
// On Linux (evdev): we can't consume the raw event, so the kernel toggles
// CapsLock before our handler sees the key-down. We capture the post-toggle
// state on key-down, then on key-up we toggle back if a combo was triggered
// (undoing the system's toggle) or leave it as-is if CapsLock was pressed
// alone (preserving the normal toggle behavior).
func (t *capsLockComboTracker) handleStateCaptureCapsLockEvent(event keyboard.RawKeyEvent, allowCapsLockStateUpdate bool) (keyboard.Key, bool) {
	if t.passthroughCapsEvents > 0 {
		// These events are from our own simulated CapsLock press; let them
		// pass through to the system without processing.
		t.passthroughCapsEvents--
		return keyboard.KeyUnknown, false
	}

	if event.Type == keyboard.EventTypeKeyDown {
		t.capsPressed = true
		t.comboTriggered = false
		t.capsLockStateCaptured = true
		t.capsLockStateBefore = keyboard.IsCapsLockEnabled()
		t.capsLockStateRestored = false
		t.pressedKeys = map[keyboard.Key]bool{}
		return keyboard.KeyUnknown, true
	}

	allowSetState := allowCapsLockStateUpdate && t.capsLockStateCaptured

	// Windows: the system never toggled (event was consumed). Set the target
	// state explicitly.
	targetState := t.capsLockStateBefore
	if !t.comboTriggered {
		targetState = !targetState
	}
	t.resetCapsSequence()
	if allowSetState {
		setCapsLockStateAsync(targetState, "windows-caps-lock-sequence")
	}
	return keyboard.KeyUnknown, true
}

func (t *capsLockComboTracker) handleDefaultNonCapsLockEvent(event keyboard.RawKeyEvent) (keyboard.Key, bool) {
	if !t.capsPressed {
		return keyboard.KeyUnknown, false
	}

	if event.Type == keyboard.EventTypeKeyUp {
		delete(t.pressedKeys, event.Key)
		return keyboard.KeyUnknown, true
	}

	t.comboTriggered = true
	if event.Key == keyboard.KeyUnknown || t.pressedKeys[event.Key] {
		return keyboard.KeyUnknown, true
	}

	t.pressedKeys[event.Key] = true
	return event.Key, true
}

func setCapsLockStateAsync(targetState bool, reason string) {
	util.Go(util.NewTraceContext(), "set Caps Lock state after Caps Lock combo", func() {
		ctx := util.NewTraceContext()
		util.GetLogger().Debug(ctx, fmt.Sprintf("caps-lock state update: current=%t target=%t reason=%s", keyboard.IsCapsLockEnabled(), targetState, reason))
		if err := keyboard.SetCapsLockState(targetState); err != nil {
			util.GetLogger().Warn(ctx, fmt.Sprintf("failed to set Caps Lock state: targetState=%t reason=%s err=%s", targetState, reason, err.Error()))
		}
	})
}

func (t *capsLockComboTracker) resetCapsSequence() {
	t.capsPressed = false
	t.comboTriggered = false
	t.capsPressedAt = 0
	t.capsLockStateCaptured = false
	t.capsLockStateBefore = false
	t.capsLockStateRestored = false
	t.pressedKeys = map[keyboard.Key]bool{}
}

// shouldReplayCapsLockPress keeps Caps Lock's native toggle behavior aligned with the combo state machine.
func shouldReplayCapsLockPress(comboTriggered bool) bool {
	return !comboTriggered
}

var (
	capsLockComboMu        sync.Mutex
	capsLockComboCallbacks = map[keyboard.Key]capsLockComboCallback{}
	capsLockComboListener  keyboard.RawKeySubscription
	capsLockComboState     = newCapsLockComboTracker()
)

// HasRegisteredCapsLockCombos reports whether any Caps Lock shortcut has subscribed to keyboard events.
func HasRegisteredCapsLockCombos() bool {
	capsLockComboMu.Lock()
	defer capsLockComboMu.Unlock()
	return capsLockComboListener != nil
}

type capsLockComboCallback struct {
	callback                func()
	canTriggerBeforeRelease func() bool
}

func registerCapsLockComboHotKey(key keyboard.Key, callback func(), canTriggerBeforeRelease func() bool) error {
	capsLockComboMu.Lock()
	if _, exists := capsLockComboCallbacks[key]; exists {
		capsLockComboMu.Unlock()
		return fmt.Errorf("caps lock hotkey already registered for key: %s", key.Character())
	}
	capsLockComboCallbacks[key] = capsLockComboCallback{callback: callback, canTriggerBeforeRelease: canTriggerBeforeRelease}
	capsLockComboMu.Unlock()

	if err := ensureCapsLockComboListener(); err != nil {
		capsLockComboMu.Lock()
		delete(capsLockComboCallbacks, key)
		capsLockComboMu.Unlock()
		return err
	}

	return nil
}

// ensureCapsLockComboListener starts the shared raw listener used by registered Caps Lock hotkeys.
func ensureCapsLockComboListener() error {
	capsLockComboMu.Lock()
	if capsLockComboListener != nil {
		capsLockComboMu.Unlock()
		return nil
	}
	capsLockComboMu.Unlock()

	listener, err := addRawKeyListener(func(event keyboard.RawKeyEvent) bool {
		triggeredKey, consume := handleCapsLockComboEvent(event)
		if triggeredKey == keyboard.KeyUnknown {
			return consume
		}

		capsLockComboMu.Lock()
		callback := capsLockComboCallbacks[triggeredKey]
		capsLockComboMu.Unlock()
		util.GetLogger().Debug(util.NewTraceContext(), fmt.Sprintf("caps-lock combo matched: hotkey=%s callbackRegistered=%t", capsLockComboToHotkeyString(triggeredKey), callback.callback != nil))
		if callback.callback != nil {
			util.Go(util.NewTraceContext(), "caps lock hotkey callback", func() {
				// Other platforms retain their release/replay ordering. Windows can start
				// capture while Caps is held, provided the action does not inject keys.
				if callback.canTriggerBeforeRelease != nil && callback.canTriggerBeforeRelease() {
					util.GetLogger().Debug(util.NewTraceContext(), fmt.Sprintf("caps-lock callback triggered before release: hotkey=%s", capsLockComboToHotkeyString(triggeredKey)))
				} else {
					waitForCapsLockComboRelease(triggeredKey)
				}
				callback.callback()
			})
		}

		return consume
	})
	if err != nil {
		return err
	}

	capsLockComboMu.Lock()
	if capsLockComboListener != nil {
		capsLockComboMu.Unlock()
		_ = listener.Close()
		return nil
	}
	capsLockComboListener = listener
	capsLockComboMu.Unlock()
	return nil
}

func unregisterCapsLockComboHotKey(key keyboard.Key) {
	var listenerToClose keyboard.RawKeySubscription

	capsLockComboMu.Lock()
	delete(capsLockComboCallbacks, key)
	shouldClose := len(capsLockComboCallbacks) == 0
	if shouldClose && capsLockComboListener != nil {
		listenerToClose = capsLockComboListener
		capsLockComboListener = nil
	}
	capsLockComboMu.Unlock()

	if !shouldClose {
		return
	}

	if listenerToClose != nil {
		if err := listenerToClose.Close(); err != nil {
			util.GetLogger().Warn(util.NewTraceContext(), fmt.Sprintf("failed to close Caps Lock combo listener after unregister: %s", err.Error()))
		}
	}

	capsLockComboMu.Lock()
	capsLockComboState = newCapsLockComboTracker()
	capsLockComboMu.Unlock()
}

func handleCapsLockComboEvent(event keyboard.RawKeyEvent) (keyboard.Key, bool) {
	capsLockComboMu.Lock()
	pressedBefore := capsLockComboState.capsPressed
	comboBefore := capsLockComboState.comboTriggered
	repeatedKey := capsLockComboState.pressedKeys[event.Key]
	triggeredKey, consume := capsLockComboState.HandleEvent(event, true)
	pressedAfter := capsLockComboState.capsPressed
	comboAfter := capsLockComboState.comboTriggered
	capsLockComboMu.Unlock()
	// Log only Caps sequences, not ordinary typing, and keep logger I/O outside the state lock.
	if event.Key == keyboard.KeyCapsLock || pressedBefore || pressedAfter {
		util.GetLogger().Debug(util.NewTraceContext(), fmt.Sprintf(
			"caps-lock event: key=%s nativeKey=%d type=%v modifiers=%d pressed=%t->%t combo=%t->%t repeatedKey=%t triggered=%s consume=%t",
			rawKeyLogLabel(event.Key), event.NativeKeyCode, event.Type, event.Modifiers, pressedBefore, pressedAfter, comboBefore, comboAfter, repeatedKey, capsLockComboToHotkeyString(triggeredKey), consume))
	}
	return triggeredKey, consume
}

// waitForCapsLockComboRelease keeps synthetic keyboard input from being swallowed by the active Caps Lock raw-key sequence.
func waitForCapsLockComboRelease(triggeredKey keyboard.Key) {
	started := time.Now()
	ctx := util.NewTraceContext()
	util.GetLogger().Debug(ctx, fmt.Sprintf("caps-lock callback waiting for release: hotkey=%s", capsLockComboToHotkeyString(triggeredKey)))
	deadline := started.Add(capsLockComboCallbackReleaseMaxWait)
	var hookPressed, capsPressed, keyPressed bool
	for time.Now().Before(deadline) {
		// Windows suppresses consumed keys before GetAsyncKeyState sees them.
		// Wait for our hook's key-up state too, or it will swallow synthetic Copy.
		hookPressed = false
		capsLockComboMu.Lock()
		hookPressed = capsLockComboState.capsPressed
		capsLockComboMu.Unlock()
		capsPressed = keyboard.IsKeyPressed(keyboard.KeyCapsLock)
		keyPressed = triggeredKey != keyboard.KeyUnknown && keyboard.IsKeyPressed(triggeredKey)
		if !hookPressed && !capsPressed && !keyPressed {
			time.Sleep(capsLockComboCallbackReleaseSettleDelay)
			util.GetLogger().Debug(ctx, fmt.Sprintf("caps-lock callback release ready: hotkey=%s waitedMs=%d", capsLockComboToHotkeyString(triggeredKey), time.Since(started).Milliseconds()))
			return
		}

		time.Sleep(capsLockComboCallbackReleasePollDelay)
	}
	util.GetLogger().Warn(ctx, fmt.Sprintf("caps-lock callback release timed out, continuing: hotkey=%s waitedMs=%d hookPressed=%t nativeCapsPressed=%t nativeKeyPressed=%t", capsLockComboToHotkeyString(triggeredKey), time.Since(started).Milliseconds(), hookPressed, capsPressed, keyPressed))
}

func capsLockComboToHotkeyString(key keyboard.Key) string {
	if character := key.Character(); character != "" {
		return "capslock+" + character
	}

	switch key {
	case keyboard.KeySpace:
		return "capslock+space"
	case keyboard.KeyReturn:
		return "capslock+enter"
	case keyboard.KeyEscape:
		return "capslock+escape"
	case keyboard.KeyTab:
		return "capslock+tab"
	case keyboard.KeyDelete:
		return "capslock+delete"
	case keyboard.KeyInsert:
		return "capslock+insert"
	case keyboard.KeyLeft:
		return "capslock+left"
	case keyboard.KeyRight:
		return "capslock+right"
	case keyboard.KeyUp:
		return "capslock+up"
	case keyboard.KeyDown:
		return "capslock+down"
	case keyboard.KeyF1:
		return "capslock+f1"
	case keyboard.KeyF2:
		return "capslock+f2"
	case keyboard.KeyF3:
		return "capslock+f3"
	case keyboard.KeyF4:
		return "capslock+f4"
	case keyboard.KeyF5:
		return "capslock+f5"
	case keyboard.KeyF6:
		return "capslock+f6"
	case keyboard.KeyF7:
		return "capslock+f7"
	case keyboard.KeyF8:
		return "capslock+f8"
	case keyboard.KeyF9:
		return "capslock+f9"
	case keyboard.KeyF10:
		return "capslock+f10"
	case keyboard.KeyF11:
		return "capslock+f11"
	case keyboard.KeyF12:
		return "capslock+f12"
	default:
		return ""
	}
}
