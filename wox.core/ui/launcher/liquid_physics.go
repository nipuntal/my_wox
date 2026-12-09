package launcher

import (
	"math"
	"time"

	woxui "wox/ui/runtime"
)

// The results panel moves as a drop of the same liquid as the query pill above it.
//
// Four damped springs carry the motion, each with its own stiffness so that the parts of the drop
// lag each other the way a fluid body does: the panel's height (its leading edge), its top edge,
// its side inset (the drop is born narrow and widens with a wobble), and a small stretch of the
// pill's bottom edge. Opening, the panel is born inside the pill: its leading edge drips out
// first, its top follows more slowly, and while the gap between the pill and the panel is shorter
// than the bridge length a surface-tension bridge pulls the two together. The pill sags towards
// the departing drop; when the gap outgrows the bridge it snaps, and the pill recoils and
// jiggles. Closing runs the same physics backwards: the panel shrinks and rises into the pill,
// the bridge reconnects and tugs the pill as the drop is absorbed.
//
// The glass renderer fuses bodies with the same bridge length (see LiquidGlassField.Blend), so
// the moment the simulated bridge snaps is the moment the rendered neck breaks.

// liquidSpring is a damped harmonic oscillator, integrated with semi-implicit Euler.
type liquidSpring struct {
	value, velocity, target float32
	omega, zeta             float32 // natural frequency (rad/s) and damping ratio
}

func (s *liquidSpring) step(dt, force float32) {
	acceleration := -s.omega*s.omega*(s.value-s.target) - 2*s.zeta*s.omega*s.velocity + force
	s.velocity += acceleration * dt
	s.value += s.velocity * dt
}

func (s *liquidSpring) atRest() bool {
	return float32(math.Abs(float64(s.value-s.target))) < 0.2 && float32(math.Abs(float64(s.velocity))) < 3
}

func (s *liquidSpring) settle() {
	s.value, s.velocity = s.target, 0
}

const (
	liquidPhysicsStep = time.Second / 240
	// liquidPhysicsMaxFrame bounds one frame's simulated time, so a stalled frame slows the
	// motion down instead of letting the springs leap.
	liquidPhysicsMaxFrame = time.Second / 20
	// liquidBridgeStiffness scales the bridge's pull on the pill (per px of gap) relative to the
	// pill's own spring; the panel is heavier and feels a fraction of it.
	// It must stay weak enough that the sagging pill cannot keep the resting gap inside the bridge.
	liquidBridgeStiffness  = 0.4
	liquidBridgePanelShare = 0.35
	// The newborn drop: tucked half into the pill, and this much narrower on each side.
	liquidBirthDepth = 0.5
	liquidBirthInset = 0.32
)

// liquidDropGoal is where the drop is heading.
type liquidDropGoal struct {
	open       bool
	height     float32 // the panel's resting height
	width      float32 // the bodies' width
	pillHeight float32
	gap        float32 // resting distance between the pill and the panel
	bridge     float32 // gap at which the bridge snaps
}

// liquidDrop is the simulated pose of the results panel and the pill's response to it. Lengths
// are logical px; top is measured from the pill's resting bottom edge, downwards.
type liquidDrop struct {
	top, height, inset, stretch liquidSpring
	attached                    bool
	goal                        liquidDropGoal
	// reference is the open height the content fades against, kept while the drop closes.
	reference float32
	elapsed   time.Duration
	clocked   bool
}

func newLiquidDrop() liquidDrop {
	return liquidDrop{
		top:     liquidSpring{omega: 15, zeta: 0.78},
		height:  liquidSpring{omega: 20, zeta: 0.74},
		inset:   liquidSpring{omega: 17, zeta: 0.5},
		stretch: liquidSpring{omega: 34, zeta: 0.28},
	}
}

// born places a closed drop inside the pill, where an opening one emerges from.
func (d *liquidDrop) born(goal liquidDropGoal) {
	d.top.value, d.top.velocity = -goal.pillHeight*liquidBirthDepth, 0
	d.height.value, d.height.velocity = 0, 0
	d.inset.value, d.inset.velocity = goal.width*liquidBirthInset, 0
	d.stretch.value, d.stretch.velocity = 0, 0
	d.attached = true
}

// setGoal retargets the springs. Motion already under way keeps its momentum.
func (d *liquidDrop) setGoal(goal liquidDropGoal) {
	wasOpen := d.goal.open
	d.goal = goal
	if goal.open {
		if !wasOpen && d.height.value <= 0.5 {
			d.born(goal)
		}
		d.top.target, d.height.target, d.inset.target = goal.gap, goal.height, 0
		d.reference = goal.height
	} else {
		d.top.target, d.height.target, d.inset.target = -goal.pillHeight*liquidBirthDepth, 0, goal.width*liquidBirthInset
	}
	d.stretch.target = 0
}

// snapTo jumps to the goal's resting pose without animating.
func (d *liquidDrop) snapTo(goal liquidDropGoal) {
	d.setGoal(goal)
	d.top.settle()
	d.height.settle()
	d.inset.settle()
	d.stretch.settle()
	d.attached = !goal.open
}

// advance integrates the drop to the clock time `elapsed`. Repeated layouts of one frame see the
// same time and do not step twice.
func (d *liquidDrop) advance(elapsed time.Duration) {
	if !d.clocked || elapsed < d.elapsed {
		d.elapsed, d.clocked = elapsed, true
		return
	}
	frame := min(elapsed-d.elapsed, liquidPhysicsMaxFrame)
	d.elapsed = elapsed
	for ; frame > 0; frame -= liquidPhysicsStep {
		d.step(float32(min(frame, liquidPhysicsStep).Seconds()))
	}
	// Once a closing drop has been absorbed nothing of it is drawn; finish as soon as the pill
	// stops jiggling instead of waiting for the invisible springs.
	if d.atRest() || !d.goal.open && !d.visible() && d.stretch.atRest() {
		d.top.settle()
		d.height.settle()
		d.inset.settle()
		d.stretch.settle()
	}
}

func (d *liquidDrop) step(dt float32) {
	gap := d.top.value - d.stretch.value
	switch {
	case d.attached && gap > d.goal.bridge:
		d.attached = false // the bridge snaps; the stretched pill recoils from here on
	case !d.attached && gap < d.goal.bridge*0.6 && d.height.value > 0.5:
		d.attached = true // a rising drop touches the pill again
	}
	var pull float32
	if d.attached && gap > 0 {
		pull = liquidBridgeStiffness * d.stretch.omega * d.stretch.omega * gap
	}
	d.stretch.step(dt, pull)
	d.top.step(dt, -pull*liquidBridgePanelShare*d.top.omega*d.top.omega/(d.stretch.omega*d.stretch.omega))
	d.height.step(dt, 0)
	d.inset.step(dt, 0)
	// Physical limits: a body never turns inside out, and the pill only gives so much.
	if d.height.value < 0 {
		d.height.value, d.height.velocity = 0, max(0, d.height.velocity)
	}
	d.inset.value = max(0, min(d.inset.value, d.goal.width*0.45))
	d.stretch.value = max(-4, min(d.stretch.value, 10))
}

// atRest reports that nothing will move until the goal changes.
func (d *liquidDrop) atRest() bool {
	return d.top.atRest() && d.height.atRest() && d.inset.atRest() && d.stretch.atRest()
}

// visible reports whether the panel body exists at all.
func (d *liquidDrop) visible() bool {
	return d.height.value > 0.5
}

// contentOpacity fades the panel's content in as the drop fills out, and out as it drains.
func (d *liquidDrop) contentOpacity() float32 {
	if d.reference <= 0 {
		return 0
	}
	progress := d.height.value / d.reference
	t := max(0, min(1, (progress-0.4)/0.5))
	return t * t * (3 - 2*t)
}

// liquidBodies places the pill and the panel for the drop's current pose, with the pill's top
// left corner at origin. The pill narrows a little as it is stretched, keeping its volume.
func (d *liquidDrop) liquidBodies(origin woxui.Point, pillWidth, width, pillHeight float32) (pill, panel woxui.Rect) {
	stretch := d.stretch.value
	pill = woxui.Rect{X: origin.X + stretch*0.3, Y: origin.Y, Width: pillWidth - stretch*0.6, Height: pillHeight + stretch}
	if !d.visible() {
		return pill, woxui.Rect{}
	}
	inset := d.inset.value
	panel = woxui.Rect{X: origin.X + inset, Y: origin.Y + pillHeight + d.top.value, Width: max(0, width-2*inset), Height: d.height.value}
	return pill, panel
}
