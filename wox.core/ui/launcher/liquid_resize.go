package launcher

import (
	"context"
	"fmt"
	"math"
	"time"

	woxui "wox/ui/runtime"
	woxwidget "wox/ui/widget"
	"wox/util"
	"wox/util/diagnostic"
	"wox/util/screen"
)

// Liquid resize: when the result list changes the launcher's height, the glass surface flows to
// the new size on a spring instead of snapping. The whole launcher is laid out at the spring's
// current height each frame, so the toolbar rides the moving edge and rows are revealed as it
// passes. The native window only changes size where nobody can see it: it grows ahead of the
// surface (with headroom for the overshoot) and shrinks after the surface has settled, both in
// the transparent area outside the glass.

const (
	liquidSurfaceKey = "launcher-liquid-surface"
	// liquidSettleDelay outlasts the spring (about 0.22s to rest) before the window is trimmed.
	liquidSettleDelay = 380 * time.Millisecond
	// liquidMaxHeadroom caps the extra window height reserved for the spring's overshoot.
	liquidMaxHeadroom = float32(48)
	// Motion-driven effects, per logical px/s of surface velocity.
	liquidSqueezePerVelocity = float32(0.004) // horizontal contraction (volume conservation)
	liquidMaxSqueeze         = float32(8)
	liquidFadePerVelocity    = float32(0.012) // soft fade of content emerging at the moving edge
	liquidMaxEdgeFade        = float32(48)
)

// liquidResizeState is UI-thread state for the spring-driven surface.
type liquidResizeState struct {
	// surfaceTarget is the surface height while the window is taller than it (growing with
	// headroom, or waiting to shrink); zero means the surface follows the window.
	surfaceTarget float32
	// generation restarts the spring at its target without animating, after a show or a width
	// change, so a reopened launcher never flows from a stale size.
	generation  uint64
	lastVisible bool
	lastWidth   float32
	settleTimer *time.Timer
	settleSeq   uint64
	// Per-build motion effects, set while the launcher is built at the spring's height.
	squeeze  float32
	edgeFade float32
}

// liquidResizeSupported keeps the flow to top-anchored launchers; a bottom-anchored query box
// grows upward and keeps the existing resize behavior.
func liquidResizeSupported(params showAppParams) bool {
	return !params.QueryBoxAtBottom
}

func (a *App) buildLauncher(frame woxui.FrameInfo) woxwidget.Widget {
	if !liquidResizeSupported(a.show) {
		a.liquid.squeeze, a.liquid.edgeFade = 0, 0
		return a.buildLauncherAt(frame)
	}
	if a.visible != a.liquid.lastVisible || frame.Size.Width != a.liquid.lastWidth {
		a.liquid.generation++
		a.liquid.lastVisible, a.liquid.lastWidth = a.visible, frame.Size.Width
	}
	target := frame.Size.Height
	if a.liquid.surfaceTarget > 0 {
		target = min(target, a.liquid.surfaceTarget)
	}
	return woxwidget.AnimatedFloat{
		Key: woxwidget.Key(fmt.Sprintf("%s-%d", liquidSurfaceKey, a.liquid.generation)), Target: target,
		Duration: time.Second, Curve: woxwidget.AnimationSpring,
		SpringBuilder: func(height, velocity float32) woxwidget.Widget {
			height = min(max(height, 1), frame.Size.Height)
			speed := float32(math.Abs(float64(velocity)))
			a.liquid.squeeze = min(liquidMaxSqueeze, speed*liquidSqueezePerVelocity)
			a.liquid.edgeFade = min(liquidMaxEdgeFade, speed*liquidFadePerVelocity)
			sized := frame
			sized.Size.Height = height
			launcher := a.buildLauncherAt(sized)
			a.liquid.squeeze, a.liquid.edgeFade = 0, 0
			// The stack keeps the tree shape identical at rest and in motion, so retained
			// widget state (editor, focus, scroll) survives every animation frame.
			return woxwidget.Stack{Width: frame.Size.Width, Height: frame.Size.Height, Children: []woxwidget.StackChild{{Child: launcher}}}
		},
	}
}

// liquidApplyBounds takes over a height-only change of a visible, top-anchored launcher. It
// returns false when the regular resize should run instead.
func (a *App) liquidApplyBounds(params showAppParams, current, target woxui.Rect, display screen.Display) bool {
	samePlace := math.Abs(float64(current.Width-target.Width)) < 0.5 && math.Abs(float64(current.X-target.X)) < 0.5 && math.Abs(float64(current.Y-target.Y)) < 0.5
	if !liquidResizeSupported(params) || !a.visible || !samePlace {
		a.cancelLiquidResize()
		return false
	}
	delta := target.Height - current.Height
	if math.Abs(float64(delta)) < 0.5 {
		a.cancelLiquidResize()
		return false
	}
	a.liquid.surfaceTarget = target.Height
	if delta > 0 {
		// Grow the window now, with headroom so the spring's overshoot is not clipped.
		grown := target
		grown.Height += min(liquidMaxHeadroom, delta*0.08+4)
		a.requestedWindowBounds = grown
		if err := a.window.SetBoundsOnDisplay(grown, display); err != nil {
			a.requestedWindowBounds = woxui.Rect{}
			a.liquid.surfaceTarget = 0
			util.GetLogger().Warn(context.Background(), "liquid launcher grow failed: "+diagnostic.ErrorKind(err))
			return false
		}
	} else {
		// Shrinking: keep the window, let the surface flow up, trim the window once it rests.
		_ = a.window.Invalidate()
	}
	a.scheduleLiquidSettle(target, display)
	return true
}

// scheduleLiquidSettle trims the window to the surface once the spring has come to rest.
func (a *App) scheduleLiquidSettle(target woxui.Rect, display screen.Display) {
	if a.liquid.settleTimer != nil {
		a.liquid.settleTimer.Stop()
	}
	a.liquid.settleSeq++
	seq := a.liquid.settleSeq
	a.liquid.settleTimer = time.AfterFunc(liquidSettleDelay, func() {
		_ = a.runOnUI("settle liquid launcher resize", func() {
			if seq != a.liquid.settleSeq {
				return
			}
			a.liquid.settleTimer = nil
			a.liquid.surfaceTarget = 0
			a.requestedWindowBounds = target
			if err := a.window.SetBoundsOnDisplay(target, display); err != nil {
				a.requestedWindowBounds = woxui.Rect{}
				util.GetLogger().Warn(context.Background(), "liquid launcher settle failed: "+diagnostic.ErrorKind(err))
			}
		})
	})
}

func (a *App) cancelLiquidResize() {
	if a.liquid.settleTimer != nil {
		a.liquid.settleTimer.Stop()
		a.liquid.settleTimer = nil
	}
	a.liquid.settleSeq++
	a.liquid.surfaceTarget = 0
}
