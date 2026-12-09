package view

import (
	woxui "wox/ui/runtime"
	woxwidget "wox/ui/widget"
)

// LiquidLauncherViewProps describes the launcher drawn as two bodies of liquid glass: the query
// pill and, below it, the results panel. Geometry is in window coordinates. The transparent
// margin around the bodies holds their shadow and glow; a click there dismisses the launcher.
type LiquidLauncherViewProps struct {
	Width, Height float32
	// Column is the area the launcher's sections are laid out in: the pill, the gap, then the
	// panel at its layout height. Floating panels and overlays use its coordinates.
	Column      woxui.Rect
	PillHeight  float32
	Gap         float32
	PanelHeight float32 // layout height of the panel's sections
	// Pill and Panel are the glass bodies for this frame; an empty Panel is not drawn.
	Pill, Panel woxui.Rect
	PanelRadius float32
	// PanelOffset moves the panel's sections with the body's top edge (0 at rest).
	PanelOffset   float32
	PanelOpacity  float32
	Header        woxwidget.Widget
	Refinements   woxwidget.Widget
	Content       woxwidget.Widget
	Footer        woxwidget.Widget
	FooterOverlay bool
	Floating      *LauncherFloatingView
	Overlay       woxwidget.Widget
	// Buttons float beside the pill as small bodies of the same glass.
	Buttons []LiquidButton
	// Glass styles every body; its Shapes are filled in from Pill, Panel and Buttons.
	Glass     woxui.LiquidGlassField
	OnDismiss func()
}

// LiquidButton is a round glass button beside the pill, in window coordinates.
type LiquidButton struct {
	ID     string
	Rect   woxui.Rect
	Icon   *woxui.Image
	Active bool
	OnTap  func()
}

// LiquidLauncherView builds the split launcher. The tree has the same shape whether or not the
// panel is showing, so the query editor and other retained state survive the panel coming and
// going.
func LiquidLauncherView(props LiquidLauncherViewProps) woxwidget.Widget {
	column := props.Column
	glass := woxwidget.Painter{Width: props.Width, Height: props.Height, Paint: func(list *woxui.DisplayList, bounds woxui.Rect) {
		field := props.Glass
		field.Shapes = []woxui.LiquidGlassShape{{Rect: offsetRect(props.Pill, bounds), Radius: props.Pill.Height / 2}}
		if props.Panel.Width > 0 && props.Panel.Height > 0 {
			field.Shapes = append(field.Shapes, woxui.LiquidGlassShape{Rect: offsetRect(props.Panel, bounds), Radius: min(props.PanelRadius, props.Panel.Height/2, props.Panel.Width/2)})
		}
		for _, button := range props.Buttons {
			field.Shapes = append(field.Shapes, woxui.LiquidGlassShape{Rect: offsetRect(button.Rect, bounds), Radius: button.Rect.Height / 2})
		}
		list.LiquidGlassField(field)
	}}

	sections := make([]woxwidget.Widget, 0, 3)
	for _, section := range []woxwidget.Widget{props.Refinements, props.Content} {
		if section != nil {
			sections = append(sections, section)
		}
	}
	if props.Footer != nil && !props.FooterOverlay {
		sections = append(sections, props.Footer)
	}
	panelLayers := []woxwidget.StackChild{
		{Child: woxwidget.Flex{Axis: woxwidget.Vertical, Children: sections}},
		// Embedded WebView previews present above the panel; flush the backdrop under them.
		{Child: woxwidget.Painter{Width: column.Width, Height: props.PanelHeight, Paint: func(list *woxui.DisplayList, _ woxui.Rect) {
			list.FlushEmbeddedSurfaceOverlay()
		}}},
	}
	if props.Footer != nil && props.FooterOverlay {
		panelLayers = append(panelLayers, woxwidget.StackChild{AnchorBottom: true, Child: props.Footer})
	}
	var panel woxwidget.Widget = woxwidget.Container{Width: column.Width}
	if props.Panel.Height > 0 && props.PanelOpacity > 0 {
		// The sections keep their layout and are revealed by the moving body, fading in as the
		// drop fills out.
		panel = woxwidget.Clip{Width: column.Width, Height: props.Panel.Height, Child: woxwidget.Opacity{Value: props.PanelOpacity,
			Child: woxwidget.Stack{Width: column.Width, Height: props.PanelHeight, Children: panelLayers}}}
	}
	overlays := make([]woxwidget.StackChild, 0, 2)
	if props.Floating != nil && props.Floating.Child != nil {
		overlays = append(overlays, woxwidget.StackChild{Left: props.Floating.Left, Top: props.Floating.Top, Bottom: props.Floating.Bottom, AnchorBottom: props.Floating.AnchorBottom, Child: props.Floating.Child})
	}
	if props.Overlay != nil {
		overlays = append(overlays, woxwidget.StackChild{Child: props.Overlay})
	}

	layers := []woxwidget.StackChild{{Child: glass}}
	layers = append(layers, liquidDismissAreas(props)...)
	layers = append(layers,
		woxwidget.StackChild{Left: column.X, Top: column.Y, Child: woxwidget.Container{Width: props.Pill.Width, Height: props.PillHeight, Child: props.Header}},
		woxwidget.StackChild{Left: column.X, Top: column.Y + props.PillHeight + props.Gap + props.PanelOffset, Child: panel},
		woxwidget.StackChild{Left: column.X, Top: column.Y, Child: woxwidget.Stack{Width: column.Width, Height: column.Height, Children: overlays}},
	)
	for _, button := range props.Buttons {
		layers = append(layers, woxwidget.StackChild{Left: button.Rect.X, Top: button.Rect.Y, Child: liquidButton(button)})
	}
	return woxwidget.Semantics{
		Key: "launcher-window-key", AutomationID: "launcher.window", Role: woxui.AccessibilityRoleWindow, Label: "Wox",
		Child: woxwidget.Stack{Width: props.Width, Height: props.Height, Children: layers},
	}
}

func offsetRect(rect, by woxui.Rect) woxui.Rect {
	rect.X += by.X
	rect.Y += by.Y
	return rect
}

// liquidDismissAreas covers the transparent space around and between the bodies, where a click
// is a click outside the launcher.
func liquidDismissAreas(props LiquidLauncherViewProps) []woxwidget.StackChild {
	if props.OnDismiss == nil {
		return nil
	}
	area := func(id string, rect woxui.Rect) woxwidget.StackChild {
		return woxwidget.StackChild{Left: rect.X, Top: rect.Y, Child: woxwidget.Gesture{ID: id, OnTap: props.OnDismiss, Child: woxwidget.Container{Width: max(0, rect.Width), Height: max(0, rect.Height)}}}
	}
	column := props.Column
	bottom := props.Pill.Y + props.Pill.Height
	areas := []woxwidget.StackChild{
		area("launcher-liquid-dismiss-top", woxui.Rect{Width: props.Width, Height: column.Y}),
		area("launcher-liquid-dismiss-left", woxui.Rect{Y: column.Y, Width: column.X, Height: props.Height - column.Y}),
		area("launcher-liquid-dismiss-right", woxui.Rect{X: column.X + column.Width, Y: column.Y, Width: props.Width - column.X - column.Width, Height: props.Height - column.Y}),
	}
	if props.Panel.Height > 0 {
		areas = append(areas, area("launcher-liquid-dismiss-gap", woxui.Rect{X: column.X, Y: bottom, Width: column.Width, Height: props.Panel.Y - bottom}))
		bottom = props.Panel.Y + props.Panel.Height
	}
	return append(areas, area("launcher-liquid-dismiss-bottom", woxui.Rect{X: column.X, Y: bottom, Width: column.Width, Height: props.Height - bottom}))
}

// liquidButton draws a button's face; its glass body is part of the field. The active mode
// glows from inside and shows its icon at full strength.
func liquidButton(button LiquidButton) woxwidget.Widget {
	size := button.Rect.Height
	face := woxui.Color{}
	iconOpacity := float32(0.62)
	if button.Active {
		face, iconOpacity = woxui.Color{R: 255, G: 255, B: 255, A: 0x2E}, 1
	}
	var icon woxwidget.Widget = woxwidget.Container{}
	if button.Icon != nil {
		iconSize := size * 0.4
		icon = woxwidget.Opacity{Value: iconOpacity, Child: woxwidget.Image{Source: button.Icon, Width: iconSize, Height: iconSize, Fit: woxwidget.ImageFitContain}}
	}
	return woxwidget.Gesture{ID: button.ID, Cursor: woxui.PointerCursorHand, OnTap: button.OnTap, Child: woxwidget.Container{
		Width: size, Height: size, Radius: size / 2, Color: face,
		Child: woxwidget.Align{Width: size, Height: size, Horizontal: 0.5, Vertical: 0.5, Child: icon},
	}}
}
