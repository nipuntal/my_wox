package widget

import (
	"math"
	"testing"
	"time"
)

func TestSpringStartsAtRestOvershootsLittleAndSettles(t *testing.T) {
	start := time.Unix(0, 0)
	a := &floatAnimation{start: 0, target: 100, startedAt: start, curve: AnimationSpring}
	if v := a.valueAt(start); v != 0 {
		t.Fatalf("spring moved before time advanced: %v", v)
	}
	peak := float32(0)
	for ms := 0; ms <= 600; ms += 4 {
		peak = max(peak, a.valueAt(start.Add(time.Duration(ms)*time.Millisecond)))
	}
	if peak <= 100 || peak > 106 {
		t.Fatalf("overshoot peak %v, want a small liquid overshoot (100, 106]", peak)
	}
	if v := a.valueAt(start.Add(400 * time.Millisecond)); v != 100 {
		t.Fatalf("spring not at rest after 400ms: %v", v)
	}
}

func TestSpringRetargetKeepsPositionAndVelocity(t *testing.T) {
	start := time.Unix(0, 0)
	h := &animationHost{}
	frame := animationFrame{host: h, generation: 1, now: start}
	h.valueFrom(frame, "s", 0, time.Second, AnimationSpring, nil)
	h.valueFrom(frame, "s", 100, time.Second, AnimationSpring, nil)
	mid := animationFrame{host: h, generation: 2, now: start.Add(60 * time.Millisecond)}
	before, velocity := h.values["s"].stateAt(mid.now)
	after := h.valueFrom(mid, "s", 300, time.Second, AnimationSpring, nil)
	if math.Abs(float64(after-before)) > 1e-3 {
		t.Fatalf("retarget jumped from %v to %v", before, after)
	}
	_, carried := h.values["s"].stateAt(mid.now)
	if math.Abs(float64(carried-velocity)) > 1e-2 {
		t.Fatalf("retarget lost momentum: velocity %v became %v", velocity, carried)
	}
}
