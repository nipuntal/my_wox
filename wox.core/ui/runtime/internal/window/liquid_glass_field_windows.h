#ifndef WOX_UI_LIQUID_GLASS_FIELD_WINDOWS_H
#define WOX_UI_LIQUID_GLASS_FIELD_WINDOWS_H

#ifdef __cplusplus

#include <d2d1_1.h>

// Liquid glass field: a custom Direct2D effect whose pixel shader renders several rounded glass
// bodies as one liquid surface. The bodies are fused by a smooth union of their signed distance
// fields, so two bodies that come close grow a neck between them and pull apart like a drop of
// liquid. Everything visible about the glass is derived per pixel from that one field: the bevel
// height and normal, Snell refraction with per-channel dispersion, Fresnel reflection, the lit
// rim, the inner glow, and the drop shadow cast outside the silhouette.
//
// The single input is the desktop behind the window (already frosted and saturated), placed in
// the window's client pixel space; the shapes are in the same space.

namespace liquid_glass_field {

constexpr int kMaxShapes = 4;

// Constants mirrors the shader's cbuffer, 16-byte rows. Lengths are physical pixels.
struct Constants {
  float shape_rects[kMaxShapes][4];  // left, top, right, bottom
  float shape_radii[4];
  float field[4];    // shape count, smooth-union radius, bezel width, refraction strength
  float optics[4];   // dome magnification, physical px per logical px, brightness, unused
  float shadow[4];   // offset y, blur radius, penumbra opacity, contact opacity
  float light[4];    // key light direction x, y (towards the light), glow strength, rim strength
  float tint[4];     // straight rgb, alpha
  float rim[4];      // straight rgb, alpha
  // Not read by the shader: the effect's output rectangle and how far outside it input is read.
  float output_rect[4];
  float input_margin[4];
};

// Available reports whether the shader compiled on this machine; it is compiled once per process.
bool available();

// Register adds the effect to a factory (idempotent per factory is the caller's concern).
HRESULT register_effect(ID2D1Factory1 *factory);

// Create instantiates the effect on a device context of a factory it was registered with.
HRESULT create_effect(ID2D1DeviceContext *context, ID2D1Effect **effect);

// Configure stores new constants on the effect.
HRESULT set_constants(ID2D1Effect *effect, const Constants &constants);

}  // namespace liquid_glass_field

#endif  // __cplusplus

#endif  // WOX_UI_LIQUID_GLASS_FIELD_WINDOWS_H
