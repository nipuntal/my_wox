package window

/*
#include "renderer_windows.h"
*/
import "C"

import (
	"errors"
	"unsafe"
)

// RenderOffscreenOverBackdrop draws a display list with the production Direct2D renderer on an
// offscreen WARP target, with liquid glass sampling backdrop (BGRA, backdropWidth x
// backdropHeight) as the desktop behind a window whose client origin sits at (originX, originY).
// It returns RGBA pixels (width x height physical px) composited over that backdrop. The
// launcher window cannot be screen-captured, so this is how its look is inspected in tests.
func RenderOffscreenOverBackdrop(list *DisplayList, width, height int, scale float32, backdrop []byte, backdropWidth, backdropHeight, originX, originY int) ([]byte, error) {
	if list == nil || width <= 0 || height <= 0 || len(backdrop) < backdropWidth*backdropHeight*4 {
		return nil, errors.New("invalid offscreen render request")
	}
	r, err := newWindowsOffscreenRenderer(width, height)
	if err != nil {
		return nil, err
	}
	defer r.destroy()
	if result := C.wox_renderer_test_liquid_glass_backdrop(r.handle, (*C.uint8_t)(unsafe.Pointer(&backdrop[0])), C.uint32_t(backdropWidth), C.uint32_t(backdropHeight), C.int32_t(originX), C.int32_t(originY)); result < 0 {
		return nil, hresultError("set offscreen backdrop", result)
	}
	if err := r.render(list, scale); err != nil {
		return nil, err
	}
	pixels, err := readWindowsOffscreenPixels(r, width, height)
	if err != nil {
		return nil, err
	}
	// The window's pixels are premultiplied BGRA; lay them over the desktop behind it.
	out := make([]byte, width*height*4)
	for y := 0; y < height; y++ {
		for x := 0; x < width; x++ {
			i := (y*width + x) * 4
			bx, by := min(max(originX+x, 0), backdropWidth-1), min(max(originY+y, 0), backdropHeight-1)
			j := (by*backdropWidth + bx) * 4
			alpha := int(pixels[i+3])
			for c := 0; c < 3; c++ {
				out[i+c] = byte(min(255, int(pixels[i+c])+int(backdrop[j+2-c])*(255-alpha)/255))
			}
			out[i+3] = 255
		}
	}
	return out, nil
}
