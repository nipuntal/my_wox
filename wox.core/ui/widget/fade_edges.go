package widget

// FadeEdges softly fades the top and bottom of its child without changing its layout, for
// content emerging from a moving edge. Top and Bottom are the ramp lengths; zero disables one.
type FadeEdges struct {
	Top, Bottom float32
	Child       Widget
}

func (w FadeEdges) layout(ctx context, available constraints) *node {
	result := &node{}
	if w.Child != nil {
		child := available.constrainNode(w.Child.layout(ctx, available))
		result.bounds.Width, result.bounds.Height = child.bounds.Width, child.bounds.Height
		result.children = []*node{child}
	}
	result = available.constrainNode(result)
	// Fade only content that has area; the ramps never exceed half the height.
	if result.bounds.Width > 0 && result.bounds.Height > 0 {
		result.fadeTop = min(max(0, w.Top), result.bounds.Height/2)
		result.fadeBottom = min(max(0, w.Bottom), result.bounds.Height/2)
	}
	return result
}
