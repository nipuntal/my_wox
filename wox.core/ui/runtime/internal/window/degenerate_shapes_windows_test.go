package window

import "testing"

// TestDegenerateShapesDoNotFailTheFrame covers geometry that collapses to zero size, which the
// liquid launcher resize produces while the surface passes through small heights. Any failed
// draw command aborts the frame and exits Wox, so these must draw nothing (or a hairline)
// instead of returning an error.
func TestDegenerateShapesDoNotFailTheFrame(t *testing.T) {
	r, err := newWindowsOffscreenRenderer(64, 64)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(r.destroy)
	d := &DisplayList{}
	// A 1px stroke on a 2px-tall rounded box: the inset path has zero height.
	d.StrokeRoundedRect(Rect{X: 4, Y: 4, Width: 30, Height: 2}, 8, 1, Color{R: 255, A: 255})
	// A fill thinner than a physical pixel with a pill radius.
	d.FillRoundedRect(Rect{X: 4, Y: 10, Width: 30, Height: 0.0001}, 100, Color{G: 255, A: 255})
	// An edge fade over content that has collapsed to zero height.
	d.BeginEdgeFade(Rect{X: 4, Y: 20, Width: 30, Height: 0}, 0, 8)
	d.FillRect(Rect{X: 4, Y: 20, Width: 30, Height: 4}, Color{B: 255, A: 255})
	d.EndEdgeFade(Rect{X: 4, Y: 20, Width: 30, Height: 0}, 0, 8)
	// Liquid glass on a sliver.
	d.FloatingMaterial(Rect{X: 4, Y: 40, Width: 30, Height: 0.0001}, 32, Color{A: 64}, Color{}, &FloatingMaterialStyle{LiquidGlass: 1})
	if err := r.render(d, 1.5); err != nil {
		t.Fatalf("degenerate shapes failed the frame: %v", err)
	}
}
