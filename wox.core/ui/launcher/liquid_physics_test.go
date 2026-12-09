package launcher

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	woxui "wox/ui/runtime"
)

func testDropGoal(open bool) liquidDropGoal {
	return liquidDropGoal{open: open, height: 220, width: 400, pillHeight: 55, gap: 14, bridge: 26.0 / 3}
}

// runDrop advances the drop at 60 Hz until it rests (or a deadline passes), recording each frame.
func runDrop(t *testing.T, drop *liquidDrop, start time.Duration, record func(time.Duration)) time.Duration {
	t.Helper()
	elapsed := start
	for frame := 0; frame < 600; frame++ {
		elapsed += time.Second / 60
		drop.advance(elapsed)
		if record != nil {
			record(elapsed)
		}
		if frame > 2 && drop.atRest() {
			return elapsed
		}
	}
	t.Fatal("the drop never came to rest")
	return elapsed
}

// TestLiquidDropDripsOutOfThePillAndSnapsFree checks the physical story of opening: the panel
// starts fused to the pill, the bridge pulls the pill down, snaps, and the pill recoils past its
// rest before settling; the panel ends exactly at its goal. Closing absorbs it back.
func TestLiquidDropDripsOutOfThePillAndSnapsFree(t *testing.T) {
	drop := newLiquidDrop()
	drop.snapTo(testDropGoal(false))
	if drop.visible() {
		t.Fatal("a closed drop must not be visible")
	}
	drop.advance(0)
	drop.setGoal(testDropGoal(true))
	if !drop.attached || drop.top.value >= 0 {
		t.Fatalf("an opening drop is born inside the pill: attached=%t top=%v", drop.attached, drop.top.value)
	}
	var frames []string
	maxStretch, minStretchAfterSnap, snappedAt := float32(0), float32(0), time.Duration(0)
	record := func(elapsed time.Duration) {
		maxStretch = max(maxStretch, drop.stretch.value)
		if !drop.attached && snappedAt == 0 {
			snappedAt = elapsed
		}
		if snappedAt != 0 {
			minStretchAfterSnap = min(minStretchAfterSnap, drop.stretch.value)
		}
		frames = append(frames, dropFrame(&drop))
	}
	end := runDrop(t, &drop, 0, record)
	if snappedAt == 0 {
		t.Fatal("the bridge never snapped")
	}
	if maxStretch < 1 {
		t.Fatalf("the bridge never pulled the pill (max stretch %v)", maxStretch)
	}
	if minStretchAfterSnap > -0.3 {
		t.Fatalf("the pill did not recoil after the snap (min stretch %v)", minStretchAfterSnap)
	}
	if drop.top.value != 14 || drop.height.value != 220 || drop.inset.value != 0 || drop.contentOpacity() != 1 {
		t.Fatalf("open drop at rest: top=%v height=%v inset=%v opacity=%v", drop.top.value, drop.height.value, drop.inset.value, drop.contentOpacity())
	}
	if end > 900*time.Millisecond {
		t.Fatalf("opening took %v; it must feel quick", end)
	}

	drop.setGoal(testDropGoal(false))
	reattached := false
	runDrop(t, &drop, end, func(time.Duration) {
		reattached = reattached || drop.attached
		frames = append(frames, dropFrame(&drop))
	})
	if !reattached {
		t.Fatal("a closing drop must rejoin the pill")
	}
	if drop.visible() || drop.contentOpacity() != 0 {
		t.Fatalf("closed drop still visible: height=%v", drop.height.value)
	}
	if dir := os.Getenv("WOX_GLASS_OUT"); dir != "" {
		_ = os.WriteFile(filepath.Join(dir, "drop_frames.txt"), []byte(strings.Join(frames, "\n")), 0o644)
	}
}

// TestLiquidDropRetargetsWithoutJumping keeps momentum when results change mid-flight.
func TestLiquidDropRetargetsWithoutJumping(t *testing.T) {
	drop := newLiquidDrop()
	drop.snapTo(testDropGoal(true))
	drop.advance(0)
	goal := testDropGoal(true)
	goal.height = 120
	drop.setGoal(goal)
	before := drop.height.value
	drop.advance(time.Second / 60)
	if delta := before - drop.height.value; delta <= 0 || delta > 20 {
		t.Fatalf("one frame moved the panel by %v", delta)
	}
	end := runDrop(t, &drop, time.Second/60, nil)
	if drop.height.value != 120 || drop.attached {
		t.Fatalf("resized drop: height=%v attached=%t after %v", drop.height.value, drop.attached, end)
	}
}

// dropFrame serialises the bodies for the glass renderer's sequence test.
func dropFrame(drop *liquidDrop) string {
	pill, panel := drop.liquidBodies(woxui.Point{X: 40, Y: 30}, 400, 400, 55)
	line := fmt.Sprintf("%.2f %.2f %.2f %.2f %.2f", pill.X, pill.Y, pill.Width, pill.Height, pill.Height/2)
	if panel.Height > 0 {
		line += fmt.Sprintf(" %.2f %.2f %.2f %.2f %.2f %.3f", panel.X, panel.Y, panel.Width, panel.Height, min(float32(24), panel.Height/2, panel.Width/2), drop.contentOpacity())
	}
	return line
}
