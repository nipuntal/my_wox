package launcher

import (
	"testing"
	"time"

	"wox/util/keyboard"
)

func TestStartMenuGuardNeedsDoubleTap(t *testing.T) {
	g := &startMenuGuard{}
	tap := func() bool {
		g.handle(keyboard.RawKeyEvent{Key: keyboard.KeyLeftSuper, Type: keyboard.EventTypeKeyDown})
		return g.handle(keyboard.RawKeyEvent{Key: keyboard.KeyLeftSuper, Type: keyboard.EventTypeKeyUp})
	}
	if !tap() {
		t.Fatal("a single tap must be held back")
	}
	if tap() {
		t.Fatal("a quick second tap must open Start")
	}
	if !tap() {
		t.Fatal("after opening Start the next tap starts a new pair")
	}
	g.lastTap = time.Now().Add(-time.Second)
	if !tap() {
		t.Fatal("a slow second tap is a new first tap")
	}
	// Win+Space is a chord: its release passes and resets the pair.
	g.handle(keyboard.RawKeyEvent{Key: keyboard.KeyLeftSuper, Type: keyboard.EventTypeKeyDown})
	g.handle(keyboard.RawKeyEvent{Key: keyboard.KeySpace, Type: keyboard.EventTypeKeyDown})
	if g.handle(keyboard.RawKeyEvent{Key: keyboard.KeyLeftSuper, Type: keyboard.EventTypeKeyUp}) {
		t.Fatal("a Win chord must not be touched")
	}
	if !tap() {
		t.Fatal("a tap after a chord is a first tap")
	}
}
