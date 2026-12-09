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

	// Split layout (see liquidSplitActive): the drop simulation of the results panel, the
	// generation it was started for, and the per-build pose read by buildLauncherAt.
	drop           liquidDrop
	dropGeneration uint64
	dropStarted    bool
	// revealed marks a generation started by showing the launcher, which drips the panel in.
	revealed bool
	split    *liquidSplitPose
	// margins is the transparent margin included in the window's current bounds.
	margins woxwidget.Insets
}

// liquidSplitPose is what one build of the split launcher lays out.
type liquidSplitPose struct {
	margins     woxwidget.Insets
	pillHeight  float32
	panelHeight float32 // layout height of the panel's sections
	drop        *liquidDrop
}

// Split layout geometry, in logical px.
// The margin holds the rim's glow, the springs' overshoot and the whole drop shadow: the shadow
// reaches offset + 1.2 * blur + 4 = 38px below the glass, and a margin smaller than that cuts its
// soft edge off in a straight line that reads as the panel itself ending abruptly.
var liquidWindowMargins = woxwidget.Insets{Left: 36, Top: 20, Right: 36, Bottom: 56}

// Scroll edges on the glass panel: rows passing under the top or bottom edge fade out over this
// distance and blur progressively toward the edge (logical px).
const (
	liquidScrollEdgeFade = float32(28)
	liquidScrollEdgeBlur = float32(5)
)

// The glass's drop shadow (see liquidWindowMargins for the room it needs).
const (
	liquidShadowOffset = float32(8)
	liquidShadowBlur   = float32(22)
)

const (
	liquidPanelGap = float32(14)
	// liquidBlend is the reach of the liquid bridge between the bodies. With the cubic smooth
	// union the neck between two facing edges breaks at a third of it, so the resting gap must
	// be wider than that for the bodies to separate.
	liquidBlend = float32(26)
	// The mode buttons beside the pill: round, as tall as the pill, a little further apart than
	// the bridge reaches so they lean towards the pill without fusing.
	liquidButtonCount   = 2
	liquidButtonSpacing = float32(10)
	// liquidMinPanelLayout keeps the panel's sections laid out at a usable height while the
	// newborn drop is still tiny; the body clips them.
	liquidMinPanelLayout = float32(96)
)

// liquidSplitActive reports whether the launcher is drawn as a separate query pill and results
// panel of liquid glass: a liquid glass theme with the query box on top and no fullscreen view.
func (a *App) liquidSplitActive() bool {
	material := a.appearance.palette.appMaterial
	return material != nil && material.LiquidGlass > 0 && !a.show.QueryBoxAtBottom && !a.show.HideQueryBox &&
		!a.chat.chatFullscreen && !a.terminal.terminalFullscreen && !a.webView.webViewFullscreen
}

// liquidPillWidth is the pill's width once the mode buttons have their room.
func liquidPillWidth(columnWidth, pillHeight float32) float32 {
	return max(columnWidth/2, columnWidth-liquidButtonCount*(pillHeight+liquidButtonSpacing))
}

// liquidStripMargins converts window bounds to the glass column inside the transparent margin.
func liquidStripMargins(bounds woxui.Rect, margins woxwidget.Insets) woxui.Rect {
	return woxui.Rect{X: bounds.X + margins.Left, Y: bounds.Y + margins.Top, Width: bounds.Width - margins.Left - margins.Right, Height: bounds.Height - margins.Top - margins.Bottom}
}

// buildLiquidSplit runs the drop simulation on the frame clock and builds the split launcher at
// its current pose. windowTarget is the window height the layout is heading for.
func (a *App) buildLiquidSplit(frame woxui.FrameInfo, windowTarget float32) woxwidget.Widget {
	margins := liquidWindowMargins
	density := a.appearance.densityMetrics.normalized()
	pillHeight := density.queryBoxHeightForText(a.querySession.editor.State().Text, a.queryLineHeight(density))
	panelRest := windowTarget - margins.Top - margins.Bottom - pillHeight - liquidPanelGap
	goal := liquidDropGoal{
		open: panelRest > 1, height: max(0, panelRest), width: frame.Size.Width - margins.Left - margins.Right,
		pillHeight: pillHeight, gap: liquidPanelGap, bridge: liquidBlend / 3,
	}
	drop := &a.liquid.drop
	switch {
	case !a.liquid.dropStarted || a.liquid.dropGeneration != a.liquid.generation:
		// A fresh show drips the panel out of the pill; other restarts (width) just place it.
		showing := a.liquid.revealed
		*drop = newLiquidDrop()
		closed := goal
		closed.open = false
		drop.snapTo(closed)
		if showing {
			drop.setGoal(goal)
		} else {
			drop.snapTo(goal)
		}
		a.liquid.dropStarted, a.liquid.dropGeneration = true, a.liquid.generation
	case goal != drop.goal:
		drop.setGoal(goal)
	}
	return woxwidget.TimelineAnimation{
		Key: liquidSurfaceKey, PlaybackID: fmt.Sprintf("drop-%d", a.liquid.generation), Paused: drop.atRest(),
		Builder: func(elapsed time.Duration) woxwidget.Widget {
			drop.advance(elapsed)
			layoutHeight := float32(0)
			if goal.open || drop.visible() {
				layoutHeight = max(drop.height.value, min(goal.height, liquidMinPanelLayout))
			}
			a.liquid.split = &liquidSplitPose{margins: margins, pillHeight: pillHeight, panelHeight: layoutHeight, drop: drop}
			a.liquid.edgeFade = min(liquidMaxEdgeFade, float32(math.Abs(float64(drop.height.velocity)))*liquidFadePerVelocity)
			launcher := a.buildLauncherAt(frame)
			a.liquid.split, a.liquid.edgeFade = nil, 0
			return woxwidget.Stack{Width: frame.Size.Width, Height: frame.Size.Height, Children: []woxwidget.StackChild{{Child: launcher}}}
		},
	}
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
		a.liquid.revealed = a.visible && !a.liquid.lastVisible
		a.liquid.generation++
		a.liquid.lastVisible, a.liquid.lastWidth = a.visible, frame.Size.Width
	}
	target := frame.Size.Height
	if a.liquid.surfaceTarget > 0 {
		target = min(target, a.liquid.surfaceTarget)
	}
	if a.liquidSplitActive() {
		return a.buildLiquidSplit(frame, target)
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
	a.scheduleLiquidSettleAfter(target, display, liquidSettleDelay)
}

func (a *App) scheduleLiquidSettleAfter(target woxui.Rect, display screen.Display, delay time.Duration) {
	if a.liquid.settleTimer != nil {
		a.liquid.settleTimer.Stop()
	}
	a.liquid.settleSeq++
	seq := a.liquid.settleSeq
	a.liquid.settleTimer = time.AfterFunc(delay, func() {
		_ = a.runOnUI("settle liquid launcher resize", func() {
			if seq != a.liquid.settleSeq {
				return
			}
			if a.liquidSplitActive() && !a.liquid.drop.atRest() {
				// The drop is still moving through the area the trim would cut; look again shortly.
				a.scheduleLiquidSettleAfter(target, display, 60*time.Millisecond)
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

// effectiveShow is the show configuration the layout follows. The liquid glass panel keeps its
// toolbar, drawn flat as the panel's last row (see LauncherToolbarProps.Plain).
func (a *App) effectiveShow() showAppParams {
	return a.show
}
