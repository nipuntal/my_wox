package window

import (
	"fmt"
	"image"
	"image/png"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// gradientDesktop is a calm violet-to-blue wash, the kind of backdrop glass is usually shown on.
func gradientDesktop(width, height int) []byte {
	pixels := make([]byte, width*height*4)
	for y := 0; y < height; y++ {
		for x := 0; x < width; x++ {
			t := (float32(x)/float32(width) + float32(y)/float32(height)) / 2
			r, g, b := 0x58+(0x00-0x58)*t, 0x4c+(0x8a-0x4c)*t, 0xc8+(0xf5-0xc8)*t
			i := (y*width + x) * 4
			pixels[i], pixels[i+1], pixels[i+2], pixels[i+3] = uint8(b), uint8(g), uint8(r), 255
		}
	}
	return pixels
}

func writeGlassPNG(t *testing.T, name string, pixels []byte, width, height int) {
	dir := os.Getenv("WOX_GLASS_OUT")
	if dir == "" {
		return
	}
	img := image.NewNRGBA(image.Rect(0, 0, width, height))
	for i := 0; i < width*height; i++ {
		img.Pix[i*4], img.Pix[i*4+1], img.Pix[i*4+2], img.Pix[i*4+3] = pixels[i*4+2], pixels[i*4+1], pixels[i*4], 255
	}
	file, err := os.Create(filepath.Join(dir, name))
	if err != nil {
		t.Fatal(err)
	}
	defer file.Close()
	if err := png.Encode(file, img); err != nil {
		t.Fatal(err)
	}
}

// launcherField is the launcher's pill above its results panel, `gap` logical px apart.
func launcherField(gap float32) LiquidGlassField {
	pill := LiquidGlassShape{Rect: Rect{X: 40, Y: 30, Width: 400, Height: 52}, Radius: 26}
	panel := LiquidGlassShape{Rect: Rect{X: 40, Y: 30 + 52 + gap, Width: 400, Height: 150}, Radius: 24}
	return LiquidGlassField{
		Shapes: []LiquidGlassShape{pill, panel}, Blend: 26,
		Rim:          Color{R: 255, G: 255, B: 255, A: 85},
		Material:     FloatingMaterialStyle{Sigma: 3, Brightness: 1, Saturation: 1.3, LiquidGlass: 1},
		ShadowOffset: 10, ShadowBlur: 26, ShadowOpacity: 0.26, Glow: 0.45,
	}
}

// TestLiquidGlassFieldFusesNearbyBodies renders the pill and panel at several gaps: far apart the
// gap shows the desktop, close together the bodies fuse through a neck. Set WOX_GLASS_OUT to a
// directory to write each frame as PNG.
func TestLiquidGlassFieldFusesNearbyBodies(t *testing.T) {
	const scale = float32(1.5)
	width, height := 720, 420
	backdropWidth, backdropHeight := 1200, 800
	originX, originY := (backdropWidth-width)/2, (backdropHeight-height)/2
	at := func(source []byte, stride, x, y int) [3]int {
		i := (y*stride + x) * 4
		return [3]int{int(source[i+2]), int(source[i+1]), int(source[i])}
	}
	differs := func(a, b [3]int) bool {
		return absInt(a[0]-b[0])+absInt(a[1]-b[1])+absInt(a[2]-b[2]) > 24
	}
	for _, backdrop := range []struct {
		name   string
		pixels []byte
	}{{"gradient", gradientDesktop(backdropWidth, backdropHeight)}, {"busy", syntheticDesktop(backdropWidth, backdropHeight)}} {
		for _, gap := range []float32{-30, 0, 6, 14, 40} {
			field := launcherField(gap)
			pixels, status := testWindowsLiquidGlassField(backdrop.pixels, backdropWidth, backdropHeight, originX, originY, width, height, scale, field)
			if status < 0 {
				t.Fatalf("field render failed: 0x%08X", uint32(status))
			}
			if status == 1 {
				t.Skip("the liquid glass shader is unavailable on this machine")
			}
			writeGlassPNG(t, fmt.Sprintf("field_%s_gap_%g.png", backdrop.name, gap), pixels, width, height)
			if backdrop.name != "gradient" {
				continue
			}
			// The middle of the gap, at the horizontal centre of the bodies.
			x, y := int(240*scale), int((30+52+gap/2)*scale)
			fused := differs(at(pixels, width, x, y), at(backdrop.pixels, backdropWidth, originX+x, originY+y))
			switch {
			case gap > 0 && gap <= 6 && !fused:
				t.Fatalf("gap %g: bodies this close must fuse: got %v over %v", gap, at(pixels, width, x, y), at(backdrop.pixels, backdropWidth, originX+x, originY+y))
			case gap >= 40 && fused:
				// Far apart, the middle of the gap is only shadowed, never glass: its rim is absent.
				centre := at(pixels, width, x, y)
				if centre[0] > at(backdrop.pixels, backdropWidth, originX+x, originY+y)[0]+8 {
					t.Fatalf("gap %g: the gap is lit like glass", gap)
				}
			}
		}
	}
	// Far from every body the desktop shows through untouched.
	pixels, _ := testWindowsLiquidGlassField(gradientDesktop(backdropWidth, backdropHeight), backdropWidth, backdropHeight, originX, originY, width, height, scale, launcherField(14))
	if got, want := at(pixels, width, 4, height-4), at(gradientDesktop(backdropWidth, backdropHeight), backdropWidth, originX+4, originY+height-4); differs(got, want) {
		t.Fatalf("pixel far outside the glass changed: %v, want %v", got, want)
	}
}

func absInt(v int) int {
	if v < 0 {
		return -v
	}
	return v
}

// TestLiquidGlassFieldSequence renders recorded animation frames (one per line: pill x y w h r,
// then optionally panel x y w h r opacity) from WOX_GLASS_SEQUENCE into a contact sheet in
// WOX_GLASS_OUT. It is a development aid for judging motion; without the variables it skips.
func TestLiquidGlassFieldSequence(t *testing.T) {
	source, dir := os.Getenv("WOX_GLASS_SEQUENCE"), os.Getenv("WOX_GLASS_OUT")
	if source == "" || dir == "" {
		t.Skip("set WOX_GLASS_SEQUENCE and WOX_GLASS_OUT to render a sequence")
	}
	data, err := os.ReadFile(source)
	if err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSpace(string(data)), "\n")
	const scale = float32(1)
	width, height, columns := 480, 300, 6
	backdropWidth, backdropHeight := 900, 600
	backdrop := gradientDesktop(backdropWidth, backdropHeight)
	if os.Getenv("WOX_GLASS_BUSY") != "" {
		backdrop = syntheticDesktop(backdropWidth, backdropHeight)
	}
	stride := max(1, len(lines)/36)
	var picked []string
	for i := 0; i < len(lines); i += stride {
		picked = append(picked, lines[i])
	}
	rows := (len(picked) + columns - 1) / columns
	sheet := make([]byte, width*columns*height*rows*4)
	for index, line := range picked {
		var values []float32
		for _, field := range strings.Fields(line) {
			var v float32
			_, _ = fmt.Sscan(field, &v)
			values = append(values, v)
		}
		field := launcherField(14)
		field.Shapes = []LiquidGlassShape{{Rect: Rect{X: values[0], Y: values[1], Width: values[2], Height: values[3]}, Radius: values[4]}}
		if len(values) >= 10 {
			field.Shapes = append(field.Shapes, LiquidGlassShape{Rect: Rect{X: values[5], Y: values[6], Width: values[7], Height: values[8]}, Radius: values[9]})
		}
		pixels, status := testWindowsLiquidGlassField(backdrop, backdropWidth, backdropHeight, 200, 150, width, height, scale, field)
		if status != 0 {
			t.Fatalf("frame %d: status %d", index, status)
		}
		cellX, cellY := (index%columns)*width, (index/columns)*height
		for y := 0; y < height; y++ {
			copy(sheet[((cellY+y)*width*columns+cellX)*4:], pixels[y*width*4:(y+1)*width*4])
		}
	}
	writeGlassPNG(t, "sequence.png", sheet, width*columns, height*rows)
}

// TestLiquidGlassFieldShadowFadesInsideLauncherMargin renders the launcher's panel with its
// window margins and checks the shadow has faded out before the window's edges, so it is never
// cut off in a straight line.
func TestLiquidGlassFieldShadowFadesInsideLauncherMargin(t *testing.T) {
	const scale = float32(1.5)
	const marginSide, marginBottom = 36, 56
	field := launcherField(14)
	field.ShadowOffset, field.ShadowBlur, field.ShadowOpacity = 8, 22, 0.26
	panel := field.Shapes[1].Rect
	width := int((panel.X + panel.Width + marginSide) * scale)
	height := int((panel.Y + panel.Height + marginBottom) * scale)
	backdropWidth, backdropHeight := 1400, 1000
	backdrop := gradientDesktop(backdropWidth, backdropHeight)
	originX, originY := 100, 100
	pixels, status := testWindowsLiquidGlassField(backdrop, backdropWidth, backdropHeight, originX, originY, width, height, scale, field)
	if status != 0 {
		t.Skipf("shader unavailable: %d", status)
	}
	writeGlassPNG(t, "field_margin.png", pixels, width, height)
	edge := func(x, y int) int {
		i := (y*width + x) * 4
		j := ((originY+y)*backdropWidth + originX + x) * 4
		return absInt(int(pixels[i])-int(backdrop[j])) + absInt(int(pixels[i+1])-int(backdrop[j+1])) + absInt(int(pixels[i+2])-int(backdrop[j+2]))
	}
	for x := 0; x < width; x += 7 {
		if d := edge(x, height-1); d > 6 {
			t.Fatalf("shadow reaches the window's bottom edge at x=%d (difference %d)", x, d)
		}
	}
	for y := 0; y < height; y += 7 {
		if d := edge(width-1, y); d > 6 {
			t.Fatalf("shadow reaches the window's side edge at y=%d (difference %d)", y, d)
		}
	}
}
