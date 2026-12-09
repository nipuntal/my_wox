package launcher

import (
	"encoding/json"
	"image"
	"image/png"
	"math"
	"os"
	"path/filepath"
	"testing"

	"wox/common"
	woxcomponent "wox/ui/launcher/component"
	launcherview "wox/ui/launcher/view"
	woxui "wox/ui/runtime"
	woxwidget "wox/ui/widget"
)

// wallpaperBackdrop is a soft multi-colour wallpaper with some detail, BGRA.
func wallpaperBackdrop(width, height int) []byte {
	pixels := make([]byte, width*height*4)
	for y := 0; y < height; y++ {
		for x := 0; x < width; x++ {
			fx, fy := float64(x)/float64(width), float64(y)/float64(height)
			r := 90 + 120*fx + 20*math.Sin(fy*9)
			g := 70 + 60*fy + 30*math.Sin(fx*7)
			b := 160 + 80*(1-fx)
			if (x/60+y/60)%2 == 0 {
				r, g, b = r*0.9, g*0.9, b*0.9
			}
			i := (y*width + x) * 4
			pixels[i], pixels[i+1], pixels[i+2], pixels[i+3] = byte(min(255, b)), byte(min(255, g)), byte(min(255, r)), 255
		}
	}
	return pixels
}

// TestRenderLiquidLauncher renders the split liquid launcher (pill, mode buttons, results panel
// with its toolbar) through the native renderer with the Wox Glass theme, as PNG into
// WOX_GLASS_OUT. The launcher window cannot be screen-captured, so this is how it is looked at.
func TestRenderLiquidLauncher(t *testing.T) {
	dir := os.Getenv("WOX_GLASS_OUT")
	if dir == "" {
		t.Skip("set WOX_GLASS_OUT to render the launcher")
	}
	raw, err := os.ReadFile("../../resource/themes/glass.json")
	if err != nil {
		t.Fatal(err)
	}
	var core common.Theme
	if err := json.Unmarshal(raw, &core); err != nil {
		t.Fatal(err)
	}
	resolved, err := core.ResolveForTarget("windows", "win11")
	if err != nil {
		t.Fatal(err)
	}
	palette := paletteForTheme(fromCoreTheme(resolved))
	theme := palette.componentTheme()

	const scale = float32(1.5)
	margins := liquidWindowMargins
	columnWidth, pillHeight, panelHeight := float32(720), float32(55), float32(5*56+16+40)
	width := columnWidth + margins.Left + margins.Right
	height := margins.Top + pillHeight + liquidPanelGap + panelHeight + margins.Bottom
	column := woxui.Rect{X: margins.Left, Y: margins.Top, Width: columnWidth, Height: pillHeight + liquidPanelGap + panelHeight}

	drop := newLiquidDrop()
	drop.snapTo(liquidDropGoal{open: true, height: panelHeight, width: columnWidth, pillHeight: pillHeight, gap: liquidPanelGap, bridge: liquidBlend / 3})
	pillWidth := liquidPillWidth(columnWidth, pillHeight)
	pill, panel := drop.liquidBodies(woxui.Point{X: column.X, Y: column.Y}, pillWidth, columnWidth, pillHeight)

	text := func(value string, size float32, color woxui.Color) woxwidget.Widget {
		return woxwidget.Text{Value: value, Style: woxui.TextStyle{Size: size}, Color: color}
	}
	// Ten rows in a list scrolled partway, so content passes under both edges. Each row has an
	// icon-like block and text-like bars (the offscreen host does not draw glyphs).
	rows := make([]woxwidget.Widget, 0, 10)
	palette10 := []woxui.Color{{R: 66, G: 133, B: 244, A: 255}, {R: 234, G: 67, B: 53, A: 255}, {R: 251, G: 188, B: 5, A: 255}, {R: 52, G: 168, B: 83, A: 255}, {R: 171, G: 71, B: 188, A: 255}}
	for i := 0; i < 10; i++ {
		bars := woxwidget.Flex{Axis: woxwidget.Vertical, Gap: 6, Children: []woxwidget.Widget{
			woxwidget.Container{Width: 220 - float32(i%3)*40, Height: 9, Radius: 4, Color: woxui.Color{R: 255, G: 255, B: 255, A: 230}},
			woxwidget.Container{Width: 320 - float32(i%4)*30, Height: 7, Radius: 3, Color: woxui.Color{R: 255, G: 255, B: 255, A: 120}},
		}}
		row := woxwidget.Container{Width: columnWidth - 20, Height: 56, Radius: 28, Padding: woxwidget.Insets{Left: 12, Top: 10}, Child: woxwidget.Flex{Axis: woxwidget.Horizontal, Gap: 14, Children: []woxwidget.Widget{
			woxwidget.Container{Width: 36, Height: 36, Radius: 9, Color: palette10[i%5]},
			woxwidget.Container{Padding: woxwidget.Insets{Top: 4}, Child: bars},
		}}}
		if i == 3 {
			row.Color = theme.SelectedBackground
		}
		rows = append(rows, row)
	}
	listHeight := panelHeight - 40 - 16
	content := woxwidget.Container{Width: columnWidth, Height: panelHeight - 40, Padding: woxwidget.Insets{Left: 10, Top: 8, Right: 10, Bottom: 8}, Child: woxcomponent.WoxScrollView(woxcomponent.ScrollViewProps{
		Key: "render-results", Width: columnWidth - 20, Height: listHeight, ContentHeight: 560, Offset: 120,
		Content: woxwidget.Flex{Axis: woxwidget.Vertical, Children: rows}, Theme: theme.Controls,
		EdgeFade: liquidScrollEdgeFade, EdgeBlur: liquidScrollEdgeBlur,
	})}
	footer := launcherview.LauncherToolbarBoundary(launcherview.LauncherToolbarProps{
		Plain: true, Width: columnWidth, Height: 40, Padding: palette.toolbarPadding, Theme: theme, DensityScale: 1,
		Actions: []launcherview.LauncherToolbarAction{{ID: "open", Label: "Open", HotkeyLabels: []string{"Enter"}, Pinned: true}, {ID: "more", Label: "Actions", HotkeyLabels: []string{"Ctrl", "K"}}},
	})
	_ = text
	header := woxwidget.Container{Width: pillWidth, Height: pillHeight, Padding: woxwidget.Insets{Left: 22, Top: 22}, Child: woxwidget.Container{Width: 90, Height: 11, Radius: 5, Color: woxui.Color{R: 255, G: 255, B: 255, A: 235}}}
	material := woxui.DefaultFloatingMaterialStyle()
	if theme.AppMaterial != nil {
		material = *theme.AppMaterial
	}
	view := launcherview.LiquidLauncherView(launcherview.LiquidLauncherViewProps{
		Width: width, Height: height, Column: column, PillHeight: pillHeight, Gap: liquidPanelGap, PanelHeight: panelHeight,
		Pill: pill, Panel: panel, PanelRadius: 32, PanelOpacity: 1, Header: header, Content: content, Footer: footer,
		Buttons: []launcherview.LiquidButton{
			{ID: "files", Rect: woxui.Rect{X: pill.X + pillWidth + liquidButtonSpacing, Y: column.Y, Width: pillHeight, Height: pillHeight}},
			{ID: "ai", Rect: woxui.Rect{X: pill.X + pillWidth + 2*liquidButtonSpacing + pillHeight, Y: column.Y, Width: pillHeight, Height: pillHeight}},
		},
		Glass: woxui.LiquidGlassField{Blend: liquidBlend, Rim: woxui.Color{R: 255, G: 255, B: 255, A: 85}, Material: material,
			ShadowOffset: liquidShadowOffset, ShadowBlur: liquidShadowBlur, ShadowOpacity: 0.26, Glow: 0.45},
	})
	host := woxwidget.NewHost(func(woxui.FrameInfo) woxwidget.Widget { return view })
	host.AttachServices(formTableHostServices{})
	defer host.Dispose()
	pixelWidth, pixelHeight := int(width*scale), int(height*scale)
	var list woxui.DisplayList
	host.Frame(&list, woxui.FrameInfo{Size: woxui.Size{Width: width, Height: height}, PixelSize: woxui.PixelSize{Width: pixelWidth, Height: pixelHeight}, Scale: scale})

	backdropWidth, backdropHeight := pixelWidth+400, pixelHeight+400
	pixels, err := woxui.RenderOffscreenOverBackdrop(&list, pixelWidth, pixelHeight, scale, wallpaperBackdrop(backdropWidth, backdropHeight), backdropWidth, backdropHeight, 200, 200)
	if err != nil {
		t.Fatal(err)
	}
	img := image.NewNRGBA(image.Rect(0, 0, pixelWidth, pixelHeight))
	copy(img.Pix, pixels)
	file, err := os.Create(filepath.Join(dir, "launcher.png"))
	if err != nil {
		t.Fatal(err)
	}
	defer file.Close()
	if err := png.Encode(file, img); err != nil {
		t.Fatal(err)
	}
}
