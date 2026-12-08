package widget

// FadeEdges softly fades the top and bottom of its child without changing its layout, for
// content emerging from a moving edge. Top and Bottom are the ramp lengths; zero disables one.
type FadeEdges struct {
	Top, Bottom float32
	Child       Widget
}

func (w FadeEdges) layout(ctx context, available constraints) *node {
	result := &node{fadeTop: max(0, w.Top), fadeBottom: max(0, w.Bottom)}
	if w.Child != nil {
		child := available.constrainNode(w.Child.layout(ctx, available))
		result.bounds.Width, result.bounds.Height = child.bounds.Width, child.bounds.Height
		result.children = []*node{child}
	}
	return available.constrainNode(result)
}
