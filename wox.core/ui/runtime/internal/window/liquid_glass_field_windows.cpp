#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d2d1_1.h>
#include <d2d1effectauthor.h>
#include <d3dcompiler.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

#include "liquid_glass_field_windows.h"

namespace liquid_glass_field {

namespace {

// {6C1B9E52-3F0A-4D8E-9B57-2C7A41E8D913}
constexpr GUID kEffectId = {0x6c1b9e52, 0x3f0a, 0x4d8e, {0x9b, 0x57, 0x2c, 0x7a, 0x41, 0xe8, 0xd9, 0x13}};
// {A4F27C3D-81B6-4E1F-A0D2-5E9C33B7F648}
constexpr GUID kShaderId = {0xa4f27c3d, 0x81b6, 0x4e1f, {0xa0, 0xd2, 0x5e, 0x9c, 0x33, 0xb7, 0xf6, 0x48}};

// The shader. Distances are physical pixels; negative inside the glass.
//
// Geometry. Each body is a rounded box; the bodies are combined with a cubic smooth minimum of
// radius k, which is what makes them behave like liquid: far apart they are separate, within
// about k/2 of each other their facing edges reach out, and closer still they fuse through a
// smooth neck whose waist narrows as they separate until it snaps.
//
// Bevel. Inside a band of `bezel` pixels from the silhouette the surface is a convex squircle
// rim (height h(x) = H (1 - (1-x)^4)^(1/4)); the interior is flat. The surface normal is the rim
// slope along the field gradient, so a neck or a fused corner is lit and refracts exactly like
// any other edge.
//
// Optics. A vertical view ray refracts at the bevel (Snell, n = 1.50; red and blue use their own
// index for dispersion) and travels through the slab to the backplane, so the rim shows the
// backdrop from further inside: the compressed, lensed band of thick glass. A gentle dome
// magnification about the body's centre lenses the whole surface. Fresnel reflection takes
// light away from the transmitted image at steep angles and returns a sky-like environment;
// grazing light catches as a glint on the edge facing the key light, with a weaker counter-arc
// opposite. A soft inner glow and a hairline specular rim give the glass its lit thickness.
//
// Shadow. Outside the silhouette the field is evaluated again, offset towards the ground, for a
// soft penumbra, plus a tight contact shadow hugging the edge and a faint halo on the lit side.
const char kShaderSource[] = R"HLSL(
Texture2D InputTexture : register(t0);
SamplerState InputSampler : register(s0);

cbuffer Constants : register(b0) {
  float4 shapeRects[4];
  float4 shapeRadii;
  float4 fieldParams;   // count, blend, bezel, strength
  float4 optics;        // magnify, px, brightness, unused
  float4 shadowParams;  // offset y, blur, penumbra opacity, contact opacity
  float4 lightParams;   // light dir x, y, glow, rim
  float4 tintColor;
  float4 rimColor;
};

static const float kDomeHeight = 0.9;
static const float kBaseThickness = 0.5;

float boxDistance(float2 p, float4 rect, float radius) {
  float2 center = (rect.xy + rect.zw) * 0.5;
  float2 halfSize = max((rect.zw - rect.xy) * 0.5, 0.0);
  radius = min(radius, min(halfSize.x, halfSize.y));
  float2 q = abs(p - center) - halfSize + radius;
  return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - radius;
}

float smoothUnion(float a, float b, float k) {
  float h = max(k - abs(a - b), 0.0) / max(k, 1e-4);
  return min(a, b) - h * h * h * k * (1.0 / 6.0);
}

float sceneDistance(float2 p) {
  float d = 1e5;
  [unroll] for (int i = 0; i < 4; ++i) {
    if (i < (int)fieldParams.x) d = smoothUnion(d, boxDistance(p, shapeRects[i], shapeRadii[i]), fieldParams.y);
  }
  return d;
}

// Centre of the lens a pixel belongs to: the body centres weighted towards the body the pixel
// is deepest in, so a fused neck blends smoothly between its two lenses.
float2 lensCenter(float2 p, float px) {
  float2 sum = 0.0;
  float total = 0.0;
  [unroll] for (int i = 0; i < 4; ++i) {
    if (i < (int)fieldParams.x) {
      float d = boxDistance(p, shapeRects[i], shapeRadii[i]);
      float w = exp(-clamp(d, -40.0 * px, 40.0 * px) / (10.0 * px));
      sum += w * (shapeRects[i].xy + shapeRects[i].zw) * 0.5;
      total += w;
    }
  }
  return total > 0.0 ? sum / total : p;
}

float refractionOffset(float h, float slope, float ior) {
  float theta = atan(slope);
  float transmitted = asin(sin(theta) / ior);
  return (h + kBaseThickness) * tan(theta - transmitted);
}

float4 main(float4 pos : SV_POSITION, float4 scene : SCENE_POSITION, float4 uv : TEXCOORD0) : SV_Target {
  float2 p = scene.xy;
  float px = max(optics.y, 0.5);
  float d = sceneDistance(p);

  float e = 0.5;
  float2 g = float2(sceneDistance(p + float2(e, 0.0)) - sceneDistance(p - float2(e, 0.0)),
                    sceneDistance(p + float2(0.0, e)) - sceneDistance(p - float2(0.0, e)));
  float gl = length(g);
  float2 n = gl > 1e-5 ? g / gl : float2(0.0, -1.0);  // outward
  float facing = dot(n, lightParams.xy);
  float coverage = saturate(0.5 - d);

  // Outside: penumbra cast towards the ground, a contact shadow along the edge, and a faint
  // halo where the lit edge scatters light outwards.
  float4 outside = 0.0;
  if (coverage < 1.0) {
    float blur = max(shadowParams.y, 1.0);
    float cast = sceneDistance(p - float2(0.0, shadowParams.x));
    float penumbra = 1.0 - smoothstep(-0.4 * blur, blur, cast);
    float contact = 1.0 - smoothstep(0.0, 0.3 * blur, d);
    float shade = saturate(shadowParams.z * penumbra * penumbra + shadowParams.w * contact * contact);
    float halo = lightParams.z * 0.22 * exp(-max(d, 0.0) / (2.5 * px)) * saturate(facing);
    outside = float4(halo, halo, halo, shade + halo * (1.0 - shade));
  }
  if (coverage <= 0.0) return outside;

  float bezel = max(fieldParams.z, 1.0);
  float depth = max(-d, 0.0);
  float x = clamp(depth / bezel, 0.002, 1.0);
  float s = 1.0 - x;
  float inner = max(1.0 - s * s * s * s, 1e-6);
  float h = kDomeHeight * pow(inner, 0.25);
  float slope = depth >= bezel ? 0.0 : kDomeHeight * s * s * s * pow(inner, -0.75);
  float strength = fieldParams.w;

  // Refraction: rays bend towards the inward normal; the dome magnifies about the lens centre.
  float2 inward = -n;
  float2 magnify = (lensCenter(p, px) - p) * optics.x;
  float2 dr = magnify + inward * refractionOffset(h, slope, 1.47) * bezel * strength;
  float2 dg = magnify + inward * refractionOffset(h, slope, 1.50) * bezel * strength;
  float2 db = magnify + inward * refractionOffset(h, slope, 1.54) * bezel * strength;
  float3 color;
  color.r = InputTexture.Sample(InputSampler, uv.xy + dr * uv.zw).r;
  color.g = InputTexture.Sample(InputSampler, uv.xy + dg * uv.zw).g;
  color.b = InputTexture.Sample(InputSampler, uv.xy + db * uv.zw).b;
  color *= optics.z;
  color = lerp(color, tintColor.rgb, tintColor.a);

  // Reflection and glints from the bevel normal.
  float3 normal = normalize(float3(n * slope, 1.0));
  float cosView = saturate(normal.z);
  float fresnel = 0.04 + 0.96 * pow(1.0 - cosView, 5.0);
  float environment = 0.25 + 0.55 * saturate(0.5 - 0.5 * n.y);
  float steep = pow(1.0 - cosView, 4.0);
  float glint = (0.5 * pow(saturate(facing), 2.5) + 0.18 * pow(saturate(-facing), 3.0)) * steep;
  float reflected = fresnel * 0.4;
  float lightAlpha = saturate(reflected + glint);
  float lightAdd = min(saturate(reflected * environment + glint), lightAlpha);
  color = color * (1.0 - lightAlpha) + lightAdd;

  // Inner glow: light trapped in the slab brightens the inside of the edge, most on the lit
  // side; the far side keeps a hint of shade so the glass reads as thick.
  // The edge a pixel faces is only meaningful within the bevel: further in, the nearest edge
  // switches abruptly along the medial axis, which would show as a crease.
  float band = exp(-depth / (9.0 * px));
  float directional = band * saturate(1.0 - depth / bezel);
  color += lightParams.z * (0.05 * band + 0.16 * directional * pow(saturate(facing), 1.5));
  color *= 1.0 - lightParams.z * 0.16 * directional * saturate(-facing);

  // Specular rim: a hairline along the silhouette, brightest towards the key light.
  float hair = saturate(1.0 - abs(depth - 0.7 * px) / (1.0 * px));
  float rimAngle = 0.3 + 0.7 * pow(saturate(facing), 1.5) + 0.45 * pow(saturate(-facing), 2.0);
  color = lerp(color, rimColor.rgb, saturate(rimColor.a * lightParams.w * hair * rimAngle));

  float4 glass = float4(saturate(color), 1.0) * coverage;
  return glass + outside * (1.0 - coverage);
}
)HLSL";

const wchar_t kEffectXml[] =
    L"<?xml version='1.0'?>"
    L"<Effect>"
    L"<Property name='DisplayName' type='string' value='Wox Liquid Glass Field'/>"
    L"<Property name='Author' type='string' value='Wox'/>"
    L"<Property name='Category' type='string' value='Stylize'/>"
    L"<Property name='Description' type='string' value='Refracting glass over smoothly fused rounded bodies'/>"
    L"<Inputs><Input name='Source'/></Inputs>"
    L"<Property name='Constants' type='blob'><Property name='DisplayName' type='string' value='Constants'/></Property>"
    L"</Effect>";

std::mutex shader_mutex;
bool shader_compiled = false;
bool shader_failed = false;
std::vector<BYTE> shader_bytecode;

// compile_shader runs D3DCompile from the system d3dcompiler_47.dll once per process. Loading it
// dynamically keeps the import table unchanged and lets the glass fall back when it is missing.
bool compile_shader() {
  std::lock_guard<std::mutex> lock(shader_mutex);
  if (shader_compiled) return true;
  if (shader_failed) return false;
  shader_failed = true;
  HMODULE module = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (module == nullptr) return false;
  const auto compile = reinterpret_cast<pD3DCompile>(reinterpret_cast<void *>(GetProcAddress(module, "D3DCompile")));
  if (compile == nullptr) return false;
  ID3DBlob *blob = nullptr;
  ID3DBlob *errors = nullptr;
  const HRESULT result = compile(kShaderSource, sizeof(kShaderSource) - 1, "wox_liquid_glass_field", nullptr, nullptr, "main", "ps_4_0",
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
  if (errors != nullptr) {
    OutputDebugStringA(static_cast<const char *>(errors->GetBufferPointer()));
    errors->Release();
  }
  if (FAILED(result) || blob == nullptr) {
    if (blob != nullptr) blob->Release();
    return false;
  }
  const BYTE *bytes = static_cast<const BYTE *>(blob->GetBufferPointer());
  shader_bytecode.assign(bytes, bytes + blob->GetBufferSize());
  blob->Release();
  shader_compiled = true;
  shader_failed = false;
  return true;
}

D2D1_RECT_L to_rect_l(const float rect[4]) {
  return D2D1::RectL(static_cast<LONG>(std::floor(rect[0])), static_cast<LONG>(std::floor(rect[1])), static_cast<LONG>(std::ceil(rect[2])),
                     static_cast<LONG>(std::ceil(rect[3])));
}

// GlassFieldEffect is the effect implementation: one draw transform running the shader, whose
// output is exactly the configured rectangle and whose input is that rectangle plus the
// furthest any pixel samples away from itself.
class GlassFieldEffect final : public ID2D1EffectImpl, public ID2D1DrawTransform {
 public:
  static HRESULT CALLBACK create(IUnknown **effect) {
    auto *impl = new (std::nothrow) GlassFieldEffect();
    if (impl == nullptr) return E_OUTOFMEMORY;
    *effect = static_cast<ID2D1EffectImpl *>(impl);
    return S_OK;
  }

  static HRESULT CALLBACK set_constants_property(IUnknown *effect, const BYTE *data, UINT32 size) {
    if (size != sizeof(Constants)) return E_INVALIDARG;
    auto *impl = static_cast<GlassFieldEffect *>(reinterpret_cast<ID2D1EffectImpl *>(effect));
    std::memcpy(&impl->constants_, data, sizeof(Constants));
    return S_OK;
  }

  static HRESULT CALLBACK get_constants_property(const IUnknown *effect, BYTE *data, UINT32 size, UINT32 *actual) {
    if (actual != nullptr) *actual = sizeof(Constants);
    if (data == nullptr) return S_OK;
    if (size < sizeof(Constants)) return E_NOT_SUFFICIENT_BUFFER;
    const auto *impl = static_cast<const GlassFieldEffect *>(reinterpret_cast<const ID2D1EffectImpl *>(effect));
    std::memcpy(data, &impl->constants_, sizeof(Constants));
    return S_OK;
  }

  // ID2D1EffectImpl
  IFACEMETHODIMP Initialize(ID2D1EffectContext *context, ID2D1TransformGraph *graph) override {
    if (!compile_shader()) return D2DERR_INVALID_CALL;
    if (!context->IsShaderLoaded(kShaderId)) {
      const HRESULT result = context->LoadPixelShader(kShaderId, shader_bytecode.data(), static_cast<UINT32>(shader_bytecode.size()));
      if (FAILED(result)) return result;
    }
    return graph->SetSingleTransformNode(static_cast<ID2D1DrawTransform *>(this));
  }

  IFACEMETHODIMP PrepareForRender(D2D1_CHANGE_TYPE) override {
    if (draw_info_ == nullptr) return E_UNEXPECTED;
    // Only the leading rows are the shader's cbuffer; the rest is host-side bookkeeping.
    return draw_info_->SetPixelShaderConstantBuffer(reinterpret_cast<const BYTE *>(&constants_), offsetof(Constants, output_rect));
  }

  IFACEMETHODIMP SetGraph(ID2D1TransformGraph *) override { return E_NOTIMPL; }

  // ID2D1DrawTransform
  IFACEMETHODIMP SetDrawInfo(ID2D1DrawInfo *info) override {
    if (draw_info_ != nullptr) draw_info_->Release();
    draw_info_ = info;
    if (draw_info_ == nullptr) return E_INVALIDARG;
    draw_info_->AddRef();
    HRESULT result = draw_info_->SetPixelShader(kShaderId, D2D1_PIXEL_OPTIONS_NONE);
    if (SUCCEEDED(result)) {
      D2D1_INPUT_DESCRIPTION description = {D2D1_FILTER_MIN_MAG_MIP_LINEAR, 0};
      result = draw_info_->SetInputDescription(0, description);
    }
    return result;
  }

  IFACEMETHODIMP MapOutputRectToInputRects(const D2D1_RECT_L *output, D2D1_RECT_L *inputs, UINT32 count) const override {
    if (count != 1) return E_INVALIDARG;
    const LONG margin = static_cast<LONG>(std::ceil(constants_.input_margin[0]));
    inputs[0] = D2D1::RectL(output->left - margin, output->top - margin, output->right + margin, output->bottom + margin);
    return S_OK;
  }

  IFACEMETHODIMP MapInputRectsToOutputRect(const D2D1_RECT_L *, const D2D1_RECT_L *, UINT32 count, D2D1_RECT_L *output, D2D1_RECT_L *opaque) override {
    if (count != 1) return E_INVALIDARG;
    *output = to_rect_l(constants_.output_rect);
    *opaque = D2D1::RectL(0, 0, 0, 0);
    return S_OK;
  }

  IFACEMETHODIMP MapInvalidRect(UINT32, D2D1_RECT_L, D2D1_RECT_L *output) const override {
    *output = to_rect_l(constants_.output_rect);
    return S_OK;
  }

  IFACEMETHODIMP_(UINT32) GetInputCount() const override { return 1; }

  // IUnknown, shared by both interfaces.
  IFACEMETHODIMP QueryInterface(REFIID iid, void **object) override {
    if (object == nullptr) return E_POINTER;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(ID2D1EffectImpl)) {
      *object = static_cast<ID2D1EffectImpl *>(this);
    } else if (iid == __uuidof(ID2D1DrawTransform) || iid == __uuidof(ID2D1Transform) || iid == __uuidof(ID2D1TransformNode)) {
      *object = static_cast<ID2D1DrawTransform *>(this);
    } else {
      *object = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override { return ++references_; }

  IFACEMETHODIMP_(ULONG) Release() override {
    const ULONG remaining = --references_;
    if (remaining == 0) delete this;
    return remaining;
  }

 private:
  GlassFieldEffect() { std::memset(&constants_, 0, sizeof(constants_)); }
  ~GlassFieldEffect() {
    if (draw_info_ != nullptr) draw_info_->Release();
  }

  std::atomic<ULONG> references_{1};
  ID2D1DrawInfo *draw_info_ = nullptr;
  Constants constants_;
};

static_assert(offsetof(Constants, output_rect) % 16 == 0, "the shader constants must be whole 16-byte rows");

}  // namespace

bool available() { return compile_shader(); }

HRESULT register_effect(ID2D1Factory1 *factory) {
  if (!compile_shader()) return D2DERR_INVALID_CALL;
  const D2D1_PROPERTY_BINDING bindings[] = {
      {L"Constants", &GlassFieldEffect::set_constants_property, &GlassFieldEffect::get_constants_property},
  };
  return factory->RegisterEffectFromString(kEffectId, kEffectXml, bindings, 1, &GlassFieldEffect::create);
}

HRESULT create_effect(ID2D1DeviceContext *context, ID2D1Effect **effect) { return context->CreateEffect(kEffectId, effect); }

HRESULT set_constants(ID2D1Effect *effect, const Constants &constants) {
  return effect->SetValue(0, D2D1_PROPERTY_TYPE_BLOB, reinterpret_cast<const BYTE *>(&constants), sizeof(Constants));
}

}  // namespace liquid_glass_field
