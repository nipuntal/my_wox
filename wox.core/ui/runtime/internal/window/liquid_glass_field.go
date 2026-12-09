package window

// A liquid glass field renders several glass bodies as one liquid surface: bodies further apart
// than about Blend/2 are separate pieces of glass, closer ones reach towards each other, and
// touching ones fuse through a smooth neck. On Windows a pixel shader draws the whole field over
// the live desktop behind the window, with its refraction, lighting, inner glow and drop shadow
// (see liquid_glass_field_windows.h). Elsewhere, and where the shader cannot run, each body is
// painted as its own glass or tint.

// MaxLiquidGlassShapes is how many bodies one field can fuse.
const MaxLiquidGlassShapes = 4

// LiquidGlassShape is one body of a field, a rounded rectangle in the current drawing space.
type LiquidGlassShape struct {
	Rect   Rect
	Radius float32
}

// LiquidGlassField describes a field. Lengths are logical pixels.
type LiquidGlassField struct {
	Shapes []LiquidGlassShape
	// Blend is the smooth-union radius: the reach of the liquid bridge between bodies.
	Blend float32
	Tint  Color
	// Rim is the specular hairline along the silhouette.
	Rim Color
	// Material carries the refraction strength (LiquidGlass), frost (Sigma), brightness and
	// saturation, as for a single liquid glass surface.
	Material FloatingMaterialStyle
	// The drop shadow, drawn outside the silhouette by the same pass.
	ShadowOffset  float32
	ShadowBlur    float32
	ShadowOpacity float32
	// Glow scales the light trapped inside the edge and the halo just outside the lit edge.
	Glow float32
}

// extent is the area the field can draw into: the bodies plus the shadow and halo around them.
func (f *LiquidGlassField) extent() Rect {
	bounds := Rect{}
	for index, shape := range f.Shapes {
		if index == 0 {
			bounds = shape.Rect
			continue
		}
		bounds = unionRects(bounds, shape.Rect)
	}
	spread := max(float32(1), f.ShadowBlur)*1.2 + 4
	return Rect{X: bounds.X - spread, Y: bounds.Y - spread, Width: bounds.Width + 2*spread, Height: bounds.Height + 2*spread + max(0, f.ShadowOffset)}
}

func liquidGlassFieldsEqual(left, right *LiquidGlassField) bool {
	if left == nil || right == nil {
		return left == right
	}
	if len(left.Shapes) != len(right.Shapes) || !displayListFloatsEqual(left.Blend, right.Blend) || left.Tint != right.Tint || left.Rim != right.Rim || left.Material != right.Material ||
		!displayListFloatsEqual(left.ShadowOffset, right.ShadowOffset) || !displayListFloatsEqual(left.ShadowBlur, right.ShadowBlur) ||
		!displayListFloatsEqual(left.ShadowOpacity, right.ShadowOpacity) || !displayListFloatsEqual(left.Glow, right.Glow) {
		return false
	}
	for index := range left.Shapes {
		if !displayListRectsEqual(left.Shapes[index].Rect, right.Shapes[index].Rect) || !displayListFloatsEqual(left.Shapes[index].Radius, right.Shapes[index].Radius) {
			return false
		}
	}
	return true
}

// LiquidGlassField records a field. Bodies with no area are dropped; past MaxLiquidGlassShapes
// the rest are ignored.
func (d *DisplayList) LiquidGlassField(field LiquidGlassField) {
	shapes := make([]LiquidGlassShape, 0, min(len(field.Shapes), MaxLiquidGlassShapes))
	for _, shape := range field.Shapes {
		if shape.Rect.Width > 0 && shape.Rect.Height > 0 && len(shapes) < MaxLiquidGlassShapes {
			shape.Radius = max(0, min(shape.Radius, min(shape.Rect.Width, shape.Rect.Height)/2))
			shapes = append(shapes, shape)
		}
	}
	if len(shapes) == 0 {
		return
	}
	field.Shapes = shapes
	field.Material = field.Material.Resolved()
	paintBodies := func(tint Color) {
		for _, shape := range shapes {
			if tint.A != 0 {
				d.FillRoundedRect(shape.Rect, shape.Radius, tint)
			}
			if field.Rim.A != 0 {
				d.StrokeRoundedRect(shape.Rect, shape.Radius, 1, field.Rim)
			}
		}
	}
	if nativeFloatingMaterialMode() != floatingMaterialRendered {
		paintBodies(field.Tint)
		return
	}
	if d.overlayBegun {
		// Nothing beneath an overlay can be sampled; keep the bodies readable.
		paintBodies(opaqueFloatingMaterialTint(field.Tint))
		return
	}
	extent := field.extent()
	if d.shouldRecord(extent) {
		d.appendCommand(displayCommand{kind: displayCommandLiquidGlassField, rect: extent, color: field.Tint, edge: field.Rim, material: field.Material, glass: &field})
	}
}

// EdgeBlur blurs what has already been drawn in rect, progressively: fully at the edge (rect's
// top when edgeAtTop, otherwise its bottom) and not at all at the opposite side. Scroll views use
// it so content passing under an edge softens instead of being cut by it. sigma is logical px.
// Platforms without a renderer blur leave the content sharp.
func (d *DisplayList) EdgeBlur(rect Rect, sigma float32, edgeAtTop bool) {
	if rect.Width <= 0 || rect.Height <= 0 || sigma <= 0 || nativeFloatingMaterialMode() != floatingMaterialRendered || d.overlayBegun {
		return
	}
	if d.shouldRecord(rect) {
		d.appendCommand(displayCommand{kind: displayCommandEdgeBlur, rect: rect, stroke: sigma, blurTop: edgeAtTop})
	}
}
