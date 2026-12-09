package launcher

import (
	"context"
	"sync"
	"sync/atomic"

	"wox/common"
	launcherview "wox/ui/launcher/view"
	"wox/util"
	"wox/util/diagnostic"
	"wox/util/keyboard"
)

// Launcher modes narrow the global query to one source. They are the floating buttons beside
// the query pill, and while the launcher is open Win+1 and Win+2 select them, so holding Win
// after Win+Space opens it and a digit picks the mode in one gesture. Choosing the active mode
// again returns to searching everything.

type launcherMode uint8

const (
	launcherModeAll launcherMode = iota
	launcherModeFiles
	launcherModeAI
)

// pluginID is the plugin a mode scopes the query to.
func (m launcherMode) pluginID() string {
	switch m {
	case launcherModeFiles:
		return common.FileSearchPluginID
	case launcherModeAI:
		return common.AIChatPluginID
	}
	return ""
}

// currentLauncherMode reads the mode from the query's scope.
func (a *App) currentLauncherMode() launcherMode {
	scope := a.querySession.query.QueryScope.Plugins
	if len(scope) == 1 && scope[0].Command == "" {
		for _, mode := range []launcherMode{launcherModeFiles, launcherModeAI} {
			if scope[0].PluginID == mode.pluginID() {
				return mode
			}
		}
	}
	return launcherModeAll
}

// selectLauncherMode switches the query to mode, keeping what has been typed, and returns the
// query box to the user. It runs on the UI thread.
func (a *App) selectLauncherMode(mode launcherMode) {
	if a.currentLauncherMode() == mode {
		mode = launcherModeAll
	}
	query := plainQuery{QueryType: "input", QueryText: a.querySession.editor.State().Text}
	if id := mode.pluginID(); id != "" {
		query.QueryScope = queryScope{Plugins: []queryScopePlugin{{PluginID: id}}}
	}
	a.setQuery(query)
	a.focusQueryBox()
}

// switchLauncherMode is selectLauncherMode from any goroutine, followed by the query.
func (a *App) switchLauncherMode(mode launcherMode) {
	if err := a.runOnUI("switch launcher mode", func() { a.selectLauncherMode(mode) }); err != nil {
		util.GetLogger().Warn(a.lifecycleCtx, "switch launcher mode failed: "+diagnostic.ErrorKind(err))
		return
	}
	if err := a.sendCurrentQuery(); err != nil {
		util.GetLogger().Warn(a.lifecycleCtx, "query after launcher mode switch failed: "+diagnostic.ErrorKind(err))
	}
}

// launcherModeKeys consumes Win+digit only while the launcher is showing, so the taskbar keeps
// those chords the rest of the time.
type launcherModeKeys struct {
	armed        atomic.Bool
	mu           sync.Mutex
	held         map[keyboard.Key]bool
	subscription keyboard.RawKeySubscription
}

func (k *launcherModeKeys) start(onMode func(launcherMode)) {
	k.held = map[keyboard.Key]bool{}
	subscription, err := keyboard.AddRawKeyListener(func(event keyboard.RawKeyEvent) bool {
		// Every Win+digit belongs to the launcher while it shows, so a slip onto 3 cannot launch
		// the third taskbar app from under it; only 1 and 2 select a mode.
		if event.Key < keyboard.Key0 || event.Key > keyboard.Key9 {
			return false
		}
		mode, selects := launcherModeAll, false
		switch event.Key {
		case keyboard.Key1:
			mode, selects = launcherModeFiles, true
		case keyboard.Key2:
			mode, selects = launcherModeAI, true
		}
		k.mu.Lock()
		defer k.mu.Unlock()
		if event.Type == keyboard.EventTypeKeyUp {
			// Swallow the release of a press we consumed, even if Win was let go first.
			consumed := k.held[event.Key]
			delete(k.held, event.Key)
			return consumed
		}
		if k.held[event.Key] {
			return true // auto-repeat of a consumed press
		}
		if !k.armed.Load() || event.Modifiers != keyboard.ModifierSuper {
			return false
		}
		k.held[event.Key] = true
		keyboard.SendWinMaskKey()
		if selects {
			util.Go(context.Background(), "launcher mode hotkey", func() { onMode(mode) })
		}
		return true
	})
	if err != nil {
		util.GetLogger().Warn(context.Background(), "launcher mode keys unavailable: "+diagnostic.ErrorKind(err))
		return
	}
	k.subscription = subscription
}

func (k *launcherModeKeys) stop() {
	if k.subscription != nil {
		_ = k.subscription.Close()
		k.subscription = nil
	}
}

// focusQueryBox gives the keyboard back to the query box when nothing else may hold it.
func (a *App) focusQueryBox() {
	if a.host == nil || !a.queryCanFocus() {
		return
	}
	a.host.RequestFocus(launcherview.LauncherQueryInputKey)
	if a.host.HasFocus(launcherview.LauncherQueryInputKey) {
		a.restoreQueryTextInput()
	}
}
