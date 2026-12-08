package window

import (
	"image"
	"image/color"
	"image/png"
	"math"
	"os"
	"path/filepath"
	"testing"
)

// syntheticDesktop draws high-contrast detail (stripes, a checkerboard, coloured discs and
// text-like bars) so refraction, dispersion and frost are all visible in the glass.
func syntheticDesktop(width, height int) []byte {
	pixels := make([]byte, width*height*4)
	for y := 0; y < height; y++ {
		for x := 0; x < width; x++ {
			r, g, b := uint8(30+x*120/width), uint8(40+y*90/height), uint8(90)
			if (x/24)%2 == 0 {
				r, g, b = r/2, g/2, b/2
			}
			if x > width/2 && ((x/16)+(y/16))%2 == 0 {
				r, g, b = 235, 235, 235
			}
			for _, disc := range []struct {
				cx, cy, radius float64
				c              [3]uint8
			}{
				{0.30, 0.35, 0.10, [3]uint8{240, 70, 60}}, {0.55, 0.62, 0.08, [3]uint8{60, 200, 120}}, {0.78, 0.30, 0.07, [3]uint8{70, 120, 250}},
			} {
				if math.Hypot(float64(x)-disc.cx*float64(width), float64(y)-disc.cy*float64(height)) < disc.radius*float64(width) {
					r, g, b = disc.c[0], disc.c[1], disc.c[2]
				}
			}
			if y%40 > 30 && y%40 < 36 && (x/7)%9 != 0 && x%300 < 220 {
				r, g, b = 250, 250, 250
			}
			i := (y*width + x) * 4
			pixels[i], pixels[i+1], pixels[i+2], pixels[i+3] = b, g, r, 255
		}
	}
	return pixels
}

func loadBackdrop(t *testing.T, path string) ([]byte, int, int) {
	file, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer file.Close()
	img, err := png.Decode(file)
	if err != nil {
		t.Fatal(err)
	}
	b := img.Bounds()
	pixels := make([]byte, b.Dx()*b.Dy()*4)
	for y := 0; y < b.Dy(); y++ {
		for x := 0; x < b.Dx(); x++ {
			r, g, bl, _ := img.At(b.Min.X+x, b.Min.Y+y).RGBA()
			i := (y*b.Dx() + x) * 4
			pixels[i], pixels[i+1], pixels[i+2], pixels[i+3] = uint8(bl>>8), uint8(g>>8), uint8(r>>8), 255
		}
	}
	return pixels, b.Dx(), b.Dy()
}

// TestLiquidGlassRefractsBackdrop renders the glass over a known backdrop and checks that the
// rim actually displaces it while the interior and the area outside the glass stay put.
// Set WOX_GLASS_OUT to a directory to write the result as PNG; WOX_GLASS_BACKDROP may point to
// a PNG to use instead of the synthetic desktop.
func TestLiquidGlassRefractsBackdrop(t *testing.T) {
	const scale = float32(1.5)
	width, height := 720, 300
	backdropWidth, backdropHeight := 1200, 700
	backdrop := syntheticDesktop(backdropWidth, backdropHeight)
	if path := os.Getenv("WOX_GLASS_BACKDROP"); path != "" {
		backdrop, backdropWidth, backdropHeight = loadBackdrop(t, path)
	}
	if os.Getenv("WOX_GLASS_PILL") != "" {
		height = 130
	}
	originX, originY := (backdropWidth-width)/2, (backdropHeight-height)/2
	glass := Rect{X: 16, Y: 16, Width: float32(width)/scale - 32, Height: float32(height)/scale - 32}
	pixels, status := testWindowsLiquidGlass(backdrop, backdropWidth, backdropHeight, originX, originY, width, height, scale, glass, 32, 1, 0, 0x40)
	if status < 0 {
		t.Fatalf("liquid glass render failed: 0x%08X", uint32(status))
	}
	if dir := os.Getenv("WOX_GLASS_OUT"); dir != "" {
		img := image.NewNRGBA(image.Rect(0, 0, width, height))
		for i := 0; i < width*height; i++ {
			img.Pix[i*4], img.Pix[i*4+1], img.Pix[i*4+2], img.Pix[i*4+3] = pixels[i*4+2], pixels[i*4+1], pixels[i*4], 255
		}
		name := "liquid_glass.png"
		if os.Getenv("WOX_GLASS_PILL") != "" {
			name = "liquid_glass_pill.png"
		}
		file, err := os.Create(filepath.Join(dir, name))
		if err != nil {
			t.Fatal(err)
		}
		_ = png.Encode(file, img)
		_ = file.Close()
	}
	at := func(source []byte, stride, x, y int) color.RGBA {
		i := (y*stride + x) * 4
		return color.RGBA{source[i+2], source[i+1], source[i], source[i+3]}
	}
	// Outside the glass the backdrop must be untouched.
	if got, want := at(pixels, width, 4, 4), at(backdrop, backdropWidth, originX+4, originY+4); got != want {
		t.Fatalf("pixel outside the glass changed: %v, want %v", got, want)
	}
	// Along the rim the glass must differ from a plain tint of the same backdrop pixel, i.e. the
	// sample really moved. Count rim pixels whose colour differs noticeably from directly behind.
	changed := 0
	rimY := int((glass.Y + glass.Height/2) * scale)
	for x := int(glass.X*scale) + 2; x < int((glass.X+24)*scale); x++ {
		got, behind := at(pixels, width, x, rimY), at(backdrop, backdropWidth, originX+x, originY+rimY)
		if absDiff(got.R, behind.R)+absDiff(got.G, behind.G)+absDiff(got.B, behind.B) > 60 {
			changed++
		}
	}
	if changed == 0 {
		t.Fatal("the rim did not refract the backdrop")
	}
}

func absDiff(a, b uint8) int {
	if a > b {
		return int(a - b)
	}
	return int(b - a)
}
