package launcher

import (
	"context"
	"sync"
	"time"

	"wox/util"
	"wox/util/diagnostic"
	"wox/util/keyboard"
)

// startMenuGuard makes the Start menu a double tap of the Windows key. A lone tap is easy to hit
// by accident on the way to Win+Space, and opening Start then steals focus; with the guard a
// single tap does nothing and two taps in quick succession open Start as usual. Win used with
// any other key (Win+Space, Win+E, Win+Shift+S) is a chord and is never touched.
//
// The keyboard hook masks a consumed Win release (see listener_windows.c), so consuming the
// first tap's release is enough to keep Start closed, and Win never sticks down.
type startMenuGuard struct {
	mu           sync.Mutex
	winDown      bool
	usedWithKey  bool
	lastTap      time.Time
	subscription keyboard.RawKeySubscription
}

// startMenuDoubleTap is how close the second tap must follow the first.
const startMenuDoubleTap = 400 * time.Millisecond

func (g *startMenuGuard) start() {
	subscription, err := keyboard.AddRawKeyListener(g.handle)
	if err != nil {
		util.GetLogger().Warn(context.Background(), "start menu double tap unavailable: "+diagnostic.ErrorKind(err))
		return
	}
	g.subscription = subscription
}

func (g *startMenuGuard) stop() {
	if g.subscription != nil {
		_ = g.subscription.Close()
		g.subscription = nil
	}
}

func (g *startMenuGuard) handle(event keyboard.RawKeyEvent) bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	win := event.Key == keyboard.KeyLeftSuper || event.Key == keyboard.KeyRightSuper || event.Key == keyboard.KeySuper
	switch {
	case win && event.Type == keyboard.EventTypeKeyDown:
		if !g.winDown {
			g.winDown, g.usedWithKey = true, false
		}
		return false
	case !win && event.Type == keyboard.EventTypeKeyDown:
		if g.winDown {
			g.usedWithKey = true
		}
		return false
	case win && event.Type == keyboard.EventTypeKeyUp:
		chord := g.usedWithKey
		g.winDown, g.usedWithKey = false, false
		if chord {
			g.lastTap = time.Time{}
			return false
		}
		now := time.Now()
		if !g.lastTap.IsZero() && now.Sub(g.lastTap) <= startMenuDoubleTap {
			g.lastTap = time.Time{}
			return false // the second tap: let Windows open Start
		}
		g.lastTap = now
		return true // the first tap: masked, so Start stays closed
	}
	return false
}
