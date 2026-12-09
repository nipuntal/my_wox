#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <functional>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <mutex>
#include <string>
#include <vector>

#include "renderer_windows.h"
#include "floating_material_windows_tone.h"
#include "liquid_glass_field_windows.h"

struct CachedImageBitmap {
  uint64_t image_id = 0;
  uint64_t byte_size = 0;
  uint64_t last_used = 0;
  ID2D1Bitmap1 *bitmap = nullptr;
};

// StableLineBox is the line box of a string that contains Latin, Han, Kana, and Hangul.
// Caching it keeps every later string on that same baseline.
struct StableLineBox {
  std::wstring family;
  float font_size = 0;
  uint8_t weight = 0;
  uint8_t italic = 0;
  uint8_t font_slot = 0;
  bool cjk_override = false;
  float baseline = 0;
  float height = 0;
  bool occupied = false;
};

// Groups containing backdrop materials use readable targets. Ordinary groups retain D2D's pooled layers.
struct CompositeLayer {
  ID2D1Bitmap1 *bitmap = nullptr;
  ID2D1Bitmap1 *parent = nullptr;
  ID2D1LinearGradientBrush *mask = nullptr;
  D2D1_RECT_F bounds = {};
  D2D1_MATRIX_3X2_F transform = {};
  float opacity = 1;
};

// CachedTextFormat keeps the few text formats a launcher uses so each draw or measure does not
// rebuild a DirectWrite format. The cache is tied to the renderer's font family.
struct CachedTextFormat {
  float font_size = 0;
  uint8_t weight = 0;
  uint8_t font_slot = 0;
  uint8_t italic = 0;
  IDWriteTextFormat *format = nullptr;
};

// CachedTextLayout retains one immutable shaped layout. Layouts are keyed by their complete
// inputs, so a hit draws exactly what a fresh layout would draw.
struct CachedTextLayout {
  std::string utf8_text;
  uint64_t hash = 0;
  float font_size = 0;
  uint8_t weight = 0;
  uint8_t font_slot = 0;
  uint8_t italic = 0;
  float width = 0;
  float height = 0;
  uint64_t last_used = 0;
  IDWriteTextLayout *layout = nullptr;
};

struct WoxRenderer {
  ID3D11Device *device = nullptr;
  IDXGISwapChain1 *swap_chain = nullptr;
  IDXGISwapChain1 *overlay_swap_chain = nullptr;
  IDCompositionDevice *composition_device = nullptr;
  IDCompositionTarget *composition_target = nullptr;
  IDCompositionVisual *composition_root = nullptr;
 IDCompositionRectangleClip *window_clip = nullptr;
  IDCompositionVisual *composition_visual = nullptr;
  IDCompositionVisual *overlay_visual = nullptr;
  // Optional v3 view of composition_device (Windows 10+), used only for the show/hide blur.
  IDCompositionDevice3 *composition_device3 = nullptr;
  IDCompositionEffectGroup *visibility_group = nullptr;
  IDCompositionScaleTransform *visibility_scale = nullptr;
  IDCompositionGaussianBlurEffect *visibility_blur = nullptr;
  ID2D1Factory1 *d2d_factory = nullptr;
  ID2D1Device *d2d_device = nullptr;
  ID2D1DeviceContext *d2d_context = nullptr;
  ID2D1Bitmap1 *target_bitmap = nullptr;
  ID2D1Bitmap1 *overlay_target_bitmap = nullptr;
  // Only the few physical pixel columns beneath the active caret are retained.
  ID2D1Bitmap1 *caret_backdrop = nullptr;
  D2D1_RECT_F caret_rect = {};
  D2D1_RECT_U caret_pixels = {};
  float caret_scale = 0.0f;
  bool caret_valid = false;
  WoxRendererResourceStats resource_stats = {};
  std::vector<CachedImageBitmap> cached_image_bitmaps;
  // Retain up to two oversized images (e.g. a 5K screenshot desktop capture plus a large padded
  // background card) across frames without evicting ordinary UI textures from the 32 MiB cache.
  CachedImageBitmap cached_large_image_bitmaps[2] = {};
  // Uploads too large for the retained cache but referenced again within the same frame, such as
  // a repeated theme surface slice. They live until EndDraw so one image costs one upload per frame.
  std::vector<CachedImageBitmap> frame_image_bitmaps;
  uint64_t cached_image_bitmap_bytes = 0;
  uint64_t cached_image_use_serial = 0;
  ID2D1SolidColorBrush *brush = nullptr;
  // Floating material blur resources (see wox_renderer_floating_material). The source
  // bitmap holds a copy of the back buffer under the surface and only grows, so a panel
  // that repaints every second reuses it; a hidden window releases it with the image cache.
  ID2D1Bitmap1 *material_source_bitmap = nullptr;
  D2D1_SIZE_U material_source_size = {};
  ID2D1Effect *material_crop_effect = nullptr;
  ID2D1Effect *material_blur_effect = nullptr;
  ID2D1Effect *material_tone_effect = nullptr;
  IDWriteFactory *dwrite_factory = nullptr;
  // Hard bounds: 32 formats and 256 layouts (see get_text_format and cache_text_layout).
  std::vector<CachedTextFormat> cached_text_formats;
  std::vector<CachedTextLayout> cached_text_layouts;
  // Evicted layouts stay alive until EndDraw because the open frame may still reference them.
  std::vector<IDWriteTextLayout *> retired_text_layouts;
  uint64_t cached_text_layout_use_serial = 0;
	std::wstring font_family = L"Segoe UI";
  bool uses_default_font_family = true;
  float scale = 1.0f;
  bool frame_open = false;
  bool overlay_active = false;
  std::vector<CompositeLayer> composite_layers;
  std::vector<ID2D1Bitmap1 *> composite_cache;
  std::vector<ID2D1Bitmap1 *> retired_composite_bitmaps;
  uint64_t composite_bitmap_bytes = 0;
  bool clip_active = false;
  D2D1_RECT_F clip_rect = {};
  ID2D1PathGeometry *clip_polygon = nullptr;
  bool test_offscreen = false;
  bool damage_clip_active = false;
  RECT present_dirty_rect = {};
  bool present_dirty = false;
  bool embedded_surface_overlay_enabled = false;
  bool simulate_device_removed = false;
  bool uses_warp = false;
  D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_9_1;
  DXGI_ADAPTER_DESC adapter_description = {};
  HRESULT last_composition_commit_result = S_OK;
  HRESULT last_end_draw_result = S_OK;
  HRESULT last_present_result = S_OK;
  uint32_t width = 1;
  uint32_t height = 1;
  // Line boxes for the mixed-script sample, keyed by font, size, and style.
  StableLineBox stable_line_boxes[16] = {};
  int stable_line_box_cursor = 0;
  // Owning window, used by the liquid glass backdrop (capture exclusion, polling timer).
  HWND hwnd = nullptr;
  struct LiquidGlass *glass = nullptr;
};

static void destroy_liquid_glass(WoxRenderer *renderer);

static std::mutex shared_d3d_device_mutex;
static ID3D11Device *shared_d3d_device = nullptr;
static uint32_t shared_d3d_device_users = 0;
static bool shared_d3d_uses_warp = false;
static D3D_FEATURE_LEVEL shared_d3d_feature_level = D3D_FEATURE_LEVEL_9_1;

// All renderers run on the UI thread and can share the process GPU device. Screenshot windows
// still own and release their swap chains and D2D contexts, avoiding another slow D3D cold start.
static HRESULT acquire_shared_d3d_device(bool force_warp, ID3D11Device **device_out, bool *uses_warp_out, D3D_FEATURE_LEVEL *feature_level_out) {
  if (device_out == nullptr || uses_warp_out == nullptr || feature_level_out == nullptr) {
    return E_INVALIDARG;
  }
  std::lock_guard<std::mutex> lock(shared_d3d_device_mutex);
  // Existing renderers keep their own COM references, but new renderers must move to a fresh generation.
  if (shared_d3d_device != nullptr && FAILED(shared_d3d_device->GetDeviceRemovedReason())) {
    shared_d3d_device->Release();
    shared_d3d_device = nullptr;
    shared_d3d_device_users = 0;
  }
  if (shared_d3d_device == nullptr) {
    const UINT device_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    shared_d3d_uses_warp = force_warp;
    HRESULT result = E_FAIL;
    if (!force_warp) {
      result = D3D11CreateDevice(
          nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, device_flags, nullptr, 0,
          D3D11_SDK_VERSION, &shared_d3d_device, &shared_d3d_feature_level, nullptr);
    }
    if (force_warp || FAILED(result)) {
      shared_d3d_uses_warp = true;
      result = D3D11CreateDevice(
          nullptr, D3D_DRIVER_TYPE_WARP, nullptr, device_flags, nullptr, 0,
          D3D11_SDK_VERSION, &shared_d3d_device, &shared_d3d_feature_level, nullptr);
    }
    if (FAILED(result)) {
      shared_d3d_device = nullptr;
      return result;
    }
  }
  shared_d3d_device->AddRef();
  *device_out = shared_d3d_device;
  *uses_warp_out = shared_d3d_uses_warp;
  *feature_level_out = shared_d3d_feature_level;
  shared_d3d_device_users++;
  return S_OK;
}

static void release_shared_d3d_device(ID3D11Device **device) {
  if (device == nullptr || *device == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(shared_d3d_device_mutex);
  ID3D11Device *released_device = *device;
  released_device->Release();
  *device = nullptr;
  // A removed shared device can be replaced while another window still owns its old generation.
  if (released_device != shared_d3d_device) {
    return;
  }
  if (shared_d3d_device_users > 0) {
    shared_d3d_device_users--;
  }
  // Keep the final WARP reference across hidden-window trims: destroying the software device
  // can block the UI thread in FreeLibrary/LdrUnloadDll (issue #4637). Reuse it on the next show.
  if (shared_d3d_device_users == 0 && shared_d3d_device != nullptr && !shared_d3d_uses_warp) {
    shared_d3d_device->Release();
    shared_d3d_device = nullptr;
  }
}

// DirectWrite's shared factory is process-wide and holds no GPU memory. Keeping one reference
// alive avoids re-creating the factory every time a hidden renderer is recreated on show.
static std::mutex shared_dwrite_factory_mutex;
static IDWriteFactory *shared_dwrite_factory = nullptr;

static HRESULT acquire_shared_dwrite_factory(IDWriteFactory **factory_out) {
  if (factory_out == nullptr) {
    return E_INVALIDARG;
  }
  std::lock_guard<std::mutex> lock(shared_dwrite_factory_mutex);
  if (shared_dwrite_factory == nullptr) {
    const HRESULT result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&shared_dwrite_factory));
    if (FAILED(result)) {
      shared_dwrite_factory = nullptr;
      return result;
    }
  }
  shared_dwrite_factory->AddRef();
  *factory_out = shared_dwrite_factory;
  return S_OK;
}

// WoxWebViewVisual keeps host placement separate from the visual subtree owned by WebView2.
struct WoxWebViewVisual {
  IDCompositionVisual *host = nullptr;
  IDCompositionVisual *target = nullptr;
  IDCompositionRectangleClip *clip = nullptr;
};

template <typename T>
static void release_com(T **value) {
  if (*value != nullptr) {
    (*value)->Release();
    *value = nullptr;
  }
}

// wox_renderer_process_gpu_memory asks the driver what it currently attributes to this process
// instead of reconstructing a total from the caches we happen to track. DXGI's per-process usage
// already covers swap chain back buffers, uploaded bitmaps, shader and command buffers, and
// driver-internal state, which is what the shared Direct3D device retains while any window lives.
// It reports S_FALSE with zeroed counters when no renderer holds the shared device, so a trimmed
// hidden process is distinguishable from a query failure.
extern "C" int32_t wox_renderer_process_gpu_memory(WoxRendererGpuMemory *memory) {
  if (memory == nullptr) {
    return E_INVALIDARG;
  }
  *memory = {};

  ID3D11Device *device = nullptr;
  {
    std::lock_guard<std::mutex> lock(shared_d3d_device_mutex);
    if (shared_d3d_device == nullptr) {
      return S_FALSE;
    }
    device = shared_d3d_device;
    device->AddRef();
  }

  IDXGIDevice *dxgi_device = nullptr;
  IDXGIAdapter *adapter = nullptr;
  IDXGIAdapter3 *memory_adapter = nullptr;
  HRESULT result = device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void **>(&dxgi_device));
  if (SUCCEEDED(result)) {
    result = dxgi_device->GetAdapter(&adapter);
  }
  if (SUCCEEDED(result)) {
    result = adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void **>(&memory_adapter));
  }
  if (SUCCEEDED(result)) {
    // DXGI reports an adapter-local and a non-local segment, but which one is system memory
    // depends on the adapter. A discrete GPU keeps the local segment in dedicated video memory
    // and uses the non-local segment for system memory. An integrated GPU carves its local
    // segment out of system RAM and leaves the non-local segment unused, so reporting its local
    // usage as video memory would hide it from the process footprint it actually belongs to.
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 options = {};
    const bool unified_memory =
        SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options, sizeof(options))) &&
        options.UnifiedMemoryArchitecture;
    memory->unified_memory = unified_memory ? 1 : 0;

    DXGI_QUERY_VIDEO_MEMORY_INFO local = {};
    const bool has_local = SUCCEEDED(memory_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local));
    DXGI_QUERY_VIDEO_MEMORY_INFO non_local = {};
    const bool has_non_local = SUCCEEDED(memory_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local));

    if (unified_memory) {
      if (has_local) {
        memory->system_bytes = static_cast<int64_t>(local.CurrentUsage);
        memory->system_budget_bytes = static_cast<int64_t>(local.Budget);
      }
    } else {
      if (has_non_local) {
        memory->system_bytes = static_cast<int64_t>(non_local.CurrentUsage);
        memory->system_budget_bytes = static_cast<int64_t>(non_local.Budget);
      }
      if (has_local) {
        memory->dedicated_bytes = static_cast<int64_t>(local.CurrentUsage);
        memory->dedicated_budget_bytes = static_cast<int64_t>(local.Budget);
      }
    }
  }

  release_com(&memory_adapter);
  release_com(&adapter);
  release_com(&dxgi_device);
  device->Release();
  return result;
}

static D2D1_COLOR_F make_color(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  return D2D1_COLOR_F{
      static_cast<float>(red) / 255.0f,
      static_cast<float>(green) / 255.0f,
      static_cast<float>(blue) / 255.0f,
      static_cast<float>(alpha) / 255.0f,
  };
}

static HRESULT create_target_bitmap(WoxRenderer *renderer, IDXGISwapChain1 *swap_chain, ID2D1Bitmap1 **bitmap) {
  IDXGISurface *surface = nullptr;
  HRESULT result = swap_chain->GetBuffer(0, IID_IDXGISurface, reinterpret_cast<void **>(&surface));
  if (FAILED(result)) {
    return result;
  }

  D2D1_BITMAP_PROPERTIES1 properties = {};
  properties.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
  properties.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
  properties.dpiX = 96.0f;
  properties.dpiY = 96.0f;
  properties.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;

  result = renderer->d2d_context->CreateBitmapFromDxgiSurface(surface, &properties, bitmap);
  surface->Release();
  if (FAILED(result)) {
    return result;
  }

  return S_OK;
}

static void clear_cached_image_bitmaps(WoxRenderer *renderer) {
  for (CachedImageBitmap &entry : renderer->cached_image_bitmaps) {
    release_com(&entry.bitmap);
  }
  renderer->cached_image_bitmaps.clear();
  renderer->cached_image_bitmap_bytes = 0;
  for (CachedImageBitmap &entry : renderer->cached_large_image_bitmaps) {
    release_com(&entry.bitmap);
    entry = {};
  }
}

// Readable groups reuse a bounded pool across frames; in-flight targets cannot be reused before EndDraw.
static HRESULT acquire_composite_bitmap(WoxRenderer *renderer, ID2D1Bitmap1 *parent, ID2D1Bitmap1 **out) {
  const auto size = parent->GetPixelSize();
  const auto format = parent->GetPixelFormat();
  for (auto entry = renderer->composite_cache.begin(); entry != renderer->composite_cache.end(); ++entry) {
    const auto cached_size = (*entry)->GetPixelSize();
    const auto cached_format = (*entry)->GetPixelFormat();
    if (cached_size.width == size.width && cached_size.height == size.height && cached_format.format == format.format && cached_format.alphaMode == format.alphaMode) {
      *out = *entry;
      renderer->composite_cache.erase(entry);
      return S_OK;
    }
  }
  auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, 96, 96);
  const HRESULT result = renderer->d2d_context->CreateBitmap(size, nullptr, 0, &properties, out);
  if (SUCCEEDED(result)) renderer->composite_bitmap_bytes += static_cast<uint64_t>(size.width) * size.height * 4;
  return result;
}

static void retire_composite_bitmap(WoxRenderer *renderer, ID2D1Bitmap1 **bitmap) {
  if (*bitmap != nullptr) renderer->retired_composite_bitmaps.push_back(*bitmap);
  *bitmap = nullptr;
}

// A hidden/resized renderer drops the pool; completed frames retain at most 16 MiB of group targets.
static void finish_composite_bitmaps(WoxRenderer *renderer, bool discard) {
  for (auto bitmap : renderer->retired_composite_bitmaps) renderer->composite_cache.push_back(bitmap);
  renderer->retired_composite_bitmaps.clear();
  uint64_t retained = 0;
  for (auto entry = renderer->composite_cache.begin(); entry != renderer->composite_cache.end();) {
    const auto size = (*entry)->GetPixelSize();
    const uint64_t bytes = static_cast<uint64_t>(size.width) * size.height * 4;
    if (discard || retained + bytes > 16 * 1024 * 1024) {
      (*entry)->Release();
      renderer->composite_bitmap_bytes -= bytes;
      entry = renderer->composite_cache.erase(entry);
    } else {
      retained += bytes;
      ++entry;
    }
  }
}

static void release_material_resources(WoxRenderer *renderer) {
  release_com(&renderer->caret_backdrop);
  renderer->caret_valid = false;
  release_com(&renderer->material_tone_effect);
  release_com(&renderer->material_blur_effect);
  release_com(&renderer->material_crop_effect);
  release_com(&renderer->material_source_bitmap);
  renderer->material_source_size = {};
}

// release_retired_image_bitmaps keeps evicted and frame-scoped resources alive until EndDraw has
// consumed every bitmap referenced by the current frame.
static void release_retired_image_bitmaps(WoxRenderer *renderer) {
  for (CachedImageBitmap &entry : renderer->frame_image_bitmaps) {
    release_com(&entry.bitmap);
  }
  renderer->frame_image_bitmaps.clear();
}

static ID2D1Bitmap1 *find_cached_image_bitmap(WoxRenderer *renderer, uint64_t image_id) {
  for (CachedImageBitmap &entry : renderer->cached_image_bitmaps) {
    if (entry.image_id == image_id) {
      entry.last_used = ++renderer->cached_image_use_serial;
      renderer->resource_stats.cache_hits++;
      return entry.bitmap;
    }
  }
  for (CachedImageBitmap &entry : renderer->cached_large_image_bitmaps) {
    if (entry.bitmap != nullptr && entry.image_id == image_id) {
      entry.last_used = ++renderer->cached_image_use_serial;
      renderer->resource_stats.cache_hits++;
      return entry.bitmap;
    }
  }
  for (const CachedImageBitmap &entry : renderer->frame_image_bitmaps) {
    if (entry.image_id == image_id) {
      renderer->resource_stats.cache_hits++;
      return entry.bitmap;
    }
  }
  return nullptr;
}

// Scenes need several atlases/backgrounds resident together. One byte-bounded LRU also
// covers medium images, which previously fell between the icon and single-preview caches.
static bool cache_image_bitmap(WoxRenderer *renderer, uint64_t image_id, uint64_t byte_size, ID2D1Bitmap1 *bitmap) {
  constexpr size_t max_cached_image_count = 128;
  constexpr uint64_t max_cached_image_bytes = 32ULL * 1024ULL * 1024ULL;
  if (image_id == 0 || bitmap == nullptr || byte_size > max_cached_image_bytes) {
    return false;
  }

  while (!renderer->cached_image_bitmaps.empty() &&
         (renderer->cached_image_bitmaps.size() >= max_cached_image_count ||
          renderer->cached_image_bitmap_bytes + byte_size > max_cached_image_bytes)) {
    auto oldest = std::min_element(
        renderer->cached_image_bitmaps.begin(), renderer->cached_image_bitmaps.end(),
        [](const CachedImageBitmap &left, const CachedImageBitmap &right) {
          return left.last_used < right.last_used;
        });
    renderer->cached_image_bitmap_bytes -= oldest->byte_size;
    // Retain identity until EndDraw: repeated tiles still reuse an evicted image.
    renderer->frame_image_bitmaps.push_back(*oldest);
    renderer->resource_stats.cache_evictions++;
    oldest->bitmap = nullptr;
    renderer->cached_image_bitmaps.erase(oldest);
  }

  if (renderer->cached_image_bitmap_bytes + byte_size > max_cached_image_bytes) {
    return false;
  }
  renderer->cached_image_bitmaps.push_back(CachedImageBitmap{
      image_id,
      byte_size,
      ++renderer->cached_image_use_serial,
      bitmap,
  });
  renderer->cached_image_bitmap_bytes += byte_size;
  return true;
}

static DXGI_SWAP_CHAIN_DESC1 composition_swap_chain_description(uint32_t width, uint32_t height) {
  DXGI_SWAP_CHAIN_DESC1 description = {};
  description.Width = width == 0 ? 1 : width;
  description.Height = height == 0 ? 1 : height;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  description.BufferCount = 2;
  description.Scaling = DXGI_SCALING_STRETCH;
  description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  description.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
  return description;
}

// The overlay is uncommon, so keep its double-buffered surface lazy while preserving its visual layer.
static HRESULT ensure_embedded_surface_overlay(WoxRenderer *renderer) {
  if (!renderer->embedded_surface_overlay_enabled || renderer->overlay_visual == nullptr) {
    return E_UNEXPECTED;
  }
  if (renderer->overlay_swap_chain != nullptr && renderer->overlay_target_bitmap != nullptr) {
    return S_OK;
  }

  IDXGIDevice *dxgi_device = nullptr;
  IDXGIAdapter *adapter = nullptr;
  IDXGIFactory2 *factory = nullptr;
  HRESULT result = renderer->device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void **>(&dxgi_device));
  if (SUCCEEDED(result)) {
    result = dxgi_device->GetAdapter(&adapter);
  }
  if (SUCCEEDED(result)) {
    result = adapter->GetParent(IID_IDXGIFactory2, reinterpret_cast<void **>(&factory));
  }
  if (SUCCEEDED(result)) {
    const DXGI_SWAP_CHAIN_DESC1 description = composition_swap_chain_description(renderer->width, renderer->height);
    result = factory->CreateSwapChainForComposition(renderer->device, &description, nullptr, &renderer->overlay_swap_chain);
  }
  if (SUCCEEDED(result)) {
    result = create_target_bitmap(renderer, renderer->overlay_swap_chain, &renderer->overlay_target_bitmap);
  }
  if (SUCCEEDED(result)) {
    result = renderer->overlay_visual->SetContent(renderer->overlay_swap_chain);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->Commit();
  }

  release_com(&factory);
  release_com(&adapter);
  release_com(&dxgi_device);
  if (FAILED(result)) {
    if (renderer->overlay_visual != nullptr) {
      renderer->overlay_visual->SetContent(nullptr);
    }
    release_com(&renderer->overlay_target_bitmap);
    release_com(&renderer->overlay_swap_chain);
  }
  return result;
}

static std::wstring utf8_to_wide_len(const char *text, int32_t text_len) {
  if (text == nullptr || text_len <= 0) {
    return {};
  }
  const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, text_len, nullptr, 0);
  if (length <= 0) {
    return {};
  }
  std::wstring result(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, text_len, result.data(), length);
  return result;
}

static std::wstring utf8_to_wide(const char *text) {
  if (text == nullptr || *text == '\0') {
    return {};
  }
  return utf8_to_wide_len(text, static_cast<int32_t>(std::strlen(text)));
}

static bool native_ui_font_weight(uint8_t font_weight, DWRITE_FONT_WEIGHT *native_font_weight) {
  if (native_font_weight == nullptr) {
    return false;
  }
  switch (font_weight) {
  case 0:
    *native_font_weight = DWRITE_FONT_WEIGHT_NORMAL;
    return true;
  case 1:
    *native_font_weight = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    return true;
  default:
    return false;
  }
}

// create_text_format keeps drawing and measurement on identical DirectWrite settings.
static HRESULT create_text_format(WoxRenderer *renderer, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, IDWriteTextFormat **format) {
  if (renderer == nullptr || renderer->dwrite_factory == nullptr || format == nullptr || font_size <= 0.0f) {
    return E_INVALIDARG;
  }
  DWRITE_FONT_WEIGHT native_font_weight;
  if (!native_ui_font_weight(font_weight, &native_font_weight)) {
    return E_INVALIDARG;
  }
  const wchar_t *family = font_family == 1 ? L"Consolas" : renderer->font_family.c_str();
  if (font_family > 1 || italic > 1) {
    return E_INVALIDARG;
  }
  HRESULT result = renderer->dwrite_factory->CreateTextFormat(
		family,
      nullptr,
      native_font_weight,
      italic == 1 ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
      DWRITE_FONT_STRETCH_NORMAL,
      font_size,
      L"en-us",
      format);
  if (SUCCEEDED(result)) {
    (*format)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  }
  return result;
}

static constexpr bool is_cjk_codepoint(uint32_t codepoint) {
  return (codepoint >= 0x2E80 && codepoint <= 0x303F) ||
         (codepoint >= 0x31C0 && codepoint <= 0x31EF) ||
         (codepoint >= 0x3400 && codepoint <= 0x4DBF) ||
         (codepoint >= 0x4E00 && codepoint <= 0x9FFF) ||
         (codepoint >= 0xF900 && codepoint <= 0xFAFF) ||
         (codepoint >= 0xFE30 && codepoint <= 0xFE4F) ||
         (codepoint >= 0xFF00 && codepoint <= 0xFFEF) ||
         (codepoint >= 0x20000 && codepoint <= 0x2FA1F);
}

static_assert(is_cjk_codepoint(0x4E2D));
static_assert(is_cjk_codepoint(0x20000));
static_assert(!is_cjk_codepoint(L'A'));

// apply_default_cjk_font keeps the Windows default aligned with Flutter without
// overriding a configured application font. YaHei UI is required because the
// print YaHei face has no Semibold; CJK then silently renders as Regular.
static HRESULT apply_default_cjk_font(IDWriteTextLayout *layout, const std::wstring &text, DWRITE_FONT_WEIGHT font_weight) {
  // Contiguous CJK code points share one range so a long Chinese title costs two DirectWrite
  // calls instead of two per character.
  UINT32 index = 0;
  while (index < text.size()) {
    UINT32 run_start = 0;
    bool in_run = false;
    while (index < text.size()) {
      const UINT32 unit_start = index;
      uint32_t codepoint = text[index++];
      if (codepoint >= 0xD800 && codepoint <= 0xDBFF && index < text.size()) {
        const uint32_t low = text[index];
        if (low >= 0xDC00 && low <= 0xDFFF) {
          codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
          index++;
        }
      }
      if (is_cjk_codepoint(codepoint)) {
        if (!in_run) {
          run_start = unit_start;
          in_run = true;
        }
        continue;
      }
      if (in_run) {
        index = unit_start;
        break;
      }
    }
    if (!in_run) {
      break;
    }
    const DWRITE_TEXT_RANGE range = {run_start, index - run_start};
    HRESULT result = layout->SetFontFamilyName(L"Microsoft YaHei UI", range);
    if (FAILED(result)) {
      return result;
    }
    result = layout->SetFontWeight(font_weight, range);
    if (FAILED(result)) {
      return result;
    }
  }
  return S_OK;
}

// Ag中あ한. Han is assigned Microsoft YaHei UI on the default UI font; Kana and
// Hangul stay on DirectWrite's fallback (Yu Gothic UI and Malgun Gothic here).
// One line box has to cover every run or the baseline moves as scripts come and go.
static const wchar_t kStableScriptSample[] = L"Ag\u4E2D\u3042\uD55C";

// layout_line_box reads the tallest baseline and the deepest descent in a layout.
static bool layout_line_box(IDWriteTextLayout *layout, float *baseline, float *height) {
  // Most launcher labels are one line, so a stack buffer answers in a single call.
  DWRITE_LINE_METRICS stack_lines[4];
  std::vector<DWRITE_LINE_METRICS> heap_lines;
  const DWRITE_LINE_METRICS *lines = stack_lines;
  UINT32 line_count = 0;
  const HRESULT line_result = layout->GetLineMetrics(stack_lines, 4, &line_count);
  if (line_result == E_NOT_SUFFICIENT_BUFFER) {
    if (line_count == 0) {
      return false;
    }
    heap_lines.resize(line_count);
    if (FAILED(layout->GetLineMetrics(heap_lines.data(), line_count, &line_count))) {
      return false;
    }
    lines = heap_lines.data();
  } else if (FAILED(line_result)) {
    return false;
  }
  if (line_count == 0) {
    return false;
  }
  float line_baseline = 0;
  float descent = 0;
  for (UINT32 index = 0; index < line_count; index++) {
    line_baseline = std::max(line_baseline, lines[index].baseline);
    descent = std::max(descent, lines[index].height - lines[index].baseline);
  }
  *baseline = line_baseline;
  *height = line_baseline + descent;
  return true;
}

// get_text_format returns a renderer-owned format; callers must not release it. The cache is
// capped at 32 entries and dropped whenever the font family changes.
static HRESULT get_text_format(WoxRenderer *renderer, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, IDWriteTextFormat **format) {
  for (const CachedTextFormat &entry : renderer->cached_text_formats) {
    if (entry.font_size == font_size && entry.weight == font_weight && entry.font_slot == font_family && entry.italic == italic) {
      *format = entry.format;
      return S_OK;
    }
  }
  IDWriteTextFormat *created = nullptr;
  const HRESULT result = create_text_format(renderer, font_size, font_weight, font_family, italic, &created);
  if (FAILED(result)) {
    return result;
  }
  constexpr size_t max_cached_text_formats = 32;
  if (renderer->cached_text_formats.size() >= max_cached_text_formats) {
    renderer->cached_text_formats.front().format->Release();
    renderer->cached_text_formats.erase(renderer->cached_text_formats.begin());
  }
  renderer->cached_text_formats.push_back(CachedTextFormat{font_size, font_weight, font_family, italic, created});
  *format = created;
  return S_OK;
}

// retire_text_layout keeps a layout alive until EndDraw when a frame may still reference it.
static void retire_text_layout(WoxRenderer *renderer, IDWriteTextLayout *layout) {
  if (layout == nullptr) {
    return;
  }
  if (renderer->frame_open) {
    renderer->retired_text_layouts.push_back(layout);
  } else {
    layout->Release();
  }
}

static void release_retired_text_layouts(WoxRenderer *renderer) {
  for (IDWriteTextLayout *layout : renderer->retired_text_layouts) {
    layout->Release();
  }
  renderer->retired_text_layouts.clear();
}

// clear_text_caches drops every cached layout and format, for hide, trim, and font changes.
static void clear_text_caches(WoxRenderer *renderer) {
  for (CachedTextLayout &entry : renderer->cached_text_layouts) {
    retire_text_layout(renderer, entry.layout);
  }
  renderer->cached_text_layouts.clear();
  for (CachedTextFormat &entry : renderer->cached_text_formats) {
    release_com(&entry.format);
  }
  renderer->cached_text_formats.clear();
  if (!renderer->frame_open) {
    release_retired_text_layouts(renderer);
  }
}

static uint64_t text_layout_hash(const char *text, int32_t text_len, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float width, float height) {
  uint64_t hash = 1469598103934665603ULL;
  const auto mix = [&hash](const void *data, size_t size) {
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    for (size_t index = 0; index < size; index++) {
      hash ^= bytes[index];
      hash *= 1099511628211ULL;
    }
  };
  mix(text, static_cast<size_t>(text_len));
  mix(&font_size, sizeof(font_size));
  mix(&width, sizeof(width));
  mix(&height, sizeof(height));
  mix(&font_weight, 1);
  mix(&font_family, 1);
  mix(&italic, 1);
  return hash;
}

static IDWriteTextLayout *find_cached_text_layout(WoxRenderer *renderer, uint64_t hash, const char *text, int32_t text_len, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float width, float height) {
  for (CachedTextLayout &entry : renderer->cached_text_layouts) {
    if (entry.hash == hash && entry.font_size == font_size && entry.weight == font_weight && entry.font_slot == font_family && entry.italic == italic &&
        entry.width == width && entry.height == height && entry.utf8_text.size() == static_cast<size_t>(text_len) && std::memcmp(entry.utf8_text.data(), text, static_cast<size_t>(text_len)) == 0) {
      entry.last_used = ++renderer->cached_text_layout_use_serial;
      return entry.layout;
    }
  }
  return nullptr;
}

// cache_text_layout takes ownership of one reference. Texts over 256 bytes are never retained so
// long previews cannot pin memory; the cache holds at most 256 layouts and evicts the coldest.
static bool cache_text_layout(WoxRenderer *renderer, uint64_t hash, const char *text, int32_t text_len, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float width, float height, IDWriteTextLayout *layout) {
  constexpr int32_t max_cached_text_bytes = 256;
  constexpr size_t max_cached_text_layouts = 256;
  if (text_len > max_cached_text_bytes) {
    return false;
  }
  if (renderer->cached_text_layouts.size() >= max_cached_text_layouts) {
    auto oldest = std::min_element(
        renderer->cached_text_layouts.begin(), renderer->cached_text_layouts.end(),
        [](const CachedTextLayout &left, const CachedTextLayout &right) { return left.last_used < right.last_used; });
    retire_text_layout(renderer, oldest->layout);
    renderer->cached_text_layouts.erase(oldest);
  }
  CachedTextLayout entry;
  entry.utf8_text.assign(text, static_cast<size_t>(text_len));
  entry.hash = hash;
  entry.font_size = font_size;
  entry.weight = font_weight;
  entry.font_slot = font_family;
  entry.italic = italic;
  entry.width = width;
  entry.height = height;
  entry.last_used = ++renderer->cached_text_layout_use_serial;
  entry.layout = layout;
  renderer->cached_text_layouts.push_back(std::move(entry));
  return true;
}

// create_text_layout_unpinned builds one layout on the same font path as drawing, without a stable line box.
static HRESULT create_text_layout_unpinned(WoxRenderer *renderer, const std::wstring &text, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float width, float height, IDWriteTextLayout **layout) {
  IDWriteTextFormat *format = nullptr;
  HRESULT result = get_text_format(renderer, font_size, font_weight, font_family, italic, &format);
  if (FAILED(result)) {
    return result;
  }
  result = renderer->dwrite_factory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format, width, height, layout);
  DWRITE_FONT_WEIGHT native_font_weight;
  if (SUCCEEDED(result) && renderer->uses_default_font_family && font_family == 0 && native_ui_font_weight(font_weight, &native_font_weight)) {
    result = apply_default_cjk_font(*layout, text, native_font_weight);
    if (FAILED(result)) {
      release_com(layout);
    }
  }
  return result;
}

// stable_script_line_box returns the line box of the mixed-script sample for this face.
static bool stable_script_line_box(WoxRenderer *renderer, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float *baseline, float *height) {
  const bool cjk_override = renderer->uses_default_font_family && font_family == 0;
  const int slot_count = static_cast<int>(sizeof(renderer->stable_line_boxes) / sizeof(renderer->stable_line_boxes[0]));
  for (const StableLineBox &slot : renderer->stable_line_boxes) {
    if (slot.occupied && slot.family == renderer->font_family && slot.font_size == font_size && slot.weight == font_weight && slot.italic == italic && slot.font_slot == font_family && slot.cjk_override == cjk_override) {
      *baseline = slot.baseline;
      *height = slot.height;
      return true;
    }
  }
  IDWriteTextLayout *layout = nullptr;
  HRESULT result = create_text_layout_unpinned(renderer, kStableScriptSample, font_size, font_weight, font_family, italic, 1000000.0f, 1000000.0f, &layout);
  if (FAILED(result)) {
    return false;
  }
  const bool measured = layout_line_box(layout, baseline, height);
  layout->Release();
  if (!measured) {
    return false;
  }
  StableLineBox &slot = renderer->stable_line_boxes[renderer->stable_line_box_cursor % slot_count];
  renderer->stable_line_box_cursor++;
  slot.family = renderer->font_family;
  slot.font_size = font_size;
  slot.weight = font_weight;
  slot.italic = italic;
  slot.font_slot = font_family;
  slot.cjk_override = cjk_override;
  slot.baseline = *baseline;
  slot.height = *height;
  slot.occupied = true;
  return true;
}

// pin_stable_script_line_box keeps Han, Kana, Hangul, and Latin on one baseline.
// A line otherwise adopts whichever fallback face it happens to use: YaHei UI is
// shorter than Segoe UI, and Malgun Gothic is taller, so the glyphs jump as the
// script mix changes.
static void pin_stable_script_line_box(WoxRenderer *renderer, IDWriteTextLayout *layout, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic) {
  float baseline = 0;
  float height = 0;
  if (!stable_script_line_box(renderer, font_size, font_weight, font_family, italic, &baseline, &height)) {
    return;
  }
  float content_baseline = 0;
  float content_height = 0;
  if (!layout_line_box(layout, &content_baseline, &content_height)) {
    return;
  }
  const float descent = std::max(height - baseline, content_height - content_baseline);
  baseline = std::max(baseline, content_baseline);
  height = baseline + descent;
  if (content_baseline + 0.01f < baseline || content_height + 0.01f < height) {
    layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, height, baseline);
  }
}

// create_text_layout keeps drawing and measurement on the same font fallback path.
static HRESULT create_text_layout(WoxRenderer *renderer, const std::wstring &text, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float width, float height, IDWriteTextLayout **layout) {
  HRESULT result = create_text_layout_unpinned(renderer, text, font_size, font_weight, font_family, italic, width, height, layout);
  if (SUCCEEDED(result)) {
    pin_stable_script_line_box(renderer, *layout, font_size, font_weight, font_family, italic);
  }
  return result;
}

extern "C" int32_t wox_renderer_set_font_family(WoxRenderer *renderer, const char *font_family) {
	if (renderer == nullptr) {
		return E_INVALIDARG;
	}
	const std::wstring family = utf8_to_wide(font_family);
	// Cached layouts and formats embed the previous family, so none may survive a change.
	clear_text_caches(renderer);
	renderer->uses_default_font_family = family.empty();
	renderer->font_family = family.empty() ? L"Segoe UI" : family;
	return S_OK;
}

static void destroy_renderer(WoxRenderer *renderer) {
  if (renderer == nullptr) {
    return;
  }
  destroy_liquid_glass(renderer);

  if (renderer->frame_open && renderer->d2d_context != nullptr) {
    wox_renderer_clear_clip(renderer);
    while (!renderer->composite_layers.empty()) wox_renderer_end_edge_fade(renderer);
    if (renderer->damage_clip_active) {
      renderer->d2d_context->PopAxisAlignedClip();
      renderer->damage_clip_active = false;
    }
    renderer->d2d_context->EndDraw();
  }
  release_retired_image_bitmaps(renderer);
  clear_text_caches(renderer);
  release_retired_text_layouts(renderer);
  finish_composite_bitmaps(renderer, true);
  if (renderer->d2d_context != nullptr) {
    renderer->d2d_context->SetTarget(nullptr);
  }
  release_com(&renderer->brush);
  clear_cached_image_bitmaps(renderer);
  release_material_resources(renderer);
  release_com(&renderer->overlay_target_bitmap);
  release_com(&renderer->target_bitmap);
  release_com(&renderer->d2d_context);
  if (renderer->d2d_device != nullptr) {
    renderer->d2d_device->ClearResources(0);
  }
  release_com(&renderer->d2d_device);
  release_com(&renderer->d2d_factory);
  release_com(&renderer->dwrite_factory);
  release_com(&renderer->visibility_blur);
  release_com(&renderer->visibility_scale);
  release_com(&renderer->visibility_group);
  release_com(&renderer->overlay_visual);
  release_com(&renderer->composition_visual);
  release_com(&renderer->window_clip);
 release_com(&renderer->composition_root);
  release_com(&renderer->composition_target);
  release_com(&renderer->composition_device3);
  release_com(&renderer->composition_device);
  release_com(&renderer->overlay_swap_chain);
  release_com(&renderer->swap_chain);
  // Trim driver allocations when a secondary window (such as the 5K screenshot overlay) closes
  // while the launcher still holds a reference to the shared D3D device.
  if (!renderer->test_offscreen && renderer->device != nullptr) {
    IDXGIDevice3 *dxgi_device = nullptr;
    if (SUCCEEDED(renderer->device->QueryInterface(__uuidof(IDXGIDevice3), reinterpret_cast<void **>(&dxgi_device)))) {
      dxgi_device->Trim();
      dxgi_device->Release();
    }
  }
  release_shared_d3d_device(&renderer->device);
  delete renderer;
}

extern "C" int32_t wox_renderer_create(uintptr_t window_handle, uint32_t width, uint32_t height, int32_t enable_embedded_surface_overlay, int32_t force_warp, WoxRenderer **renderer_out) {
  if (window_handle == 0 || renderer_out == nullptr) {
    return E_INVALIDARG;
  }

  auto *renderer = new WoxRenderer();
  *renderer_out = nullptr;
  renderer->hwnd = reinterpret_cast<HWND>(window_handle);
  renderer->embedded_surface_overlay_enabled = enable_embedded_surface_overlay != 0;
  renderer->width = width == 0 ? 1 : width;
  renderer->height = height == 0 ? 1 : height;

  HRESULT result = acquire_shared_d3d_device(force_warp != 0, &renderer->device, &renderer->uses_warp, &renderer->feature_level);
  if (FAILED(result)) {
    destroy_renderer(renderer);
    return result;
  }

  IDXGIDevice *dxgi_device = nullptr;
  IDXGIAdapter *adapter = nullptr;
  IDXGIFactory2 *dxgi_factory = nullptr;

  result = renderer->device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void **>(&dxgi_device));
  if (SUCCEEDED(result)) {
    result = dxgi_device->GetAdapter(&adapter);
  }
  if (SUCCEEDED(result)) {
    adapter->GetDesc(&renderer->adapter_description);
  }
  if (SUCCEEDED(result)) {
    result = adapter->GetParent(IID_IDXGIFactory2, reinterpret_cast<void **>(&dxgi_factory));
  }
  if (SUCCEEDED(result)) {
    result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), reinterpret_cast<void **>(&renderer->d2d_factory));
  }
  if (SUCCEEDED(result)) {
    result = renderer->d2d_factory->CreateDevice(dxgi_device, &renderer->d2d_device);
  }
  if (SUCCEEDED(result)) {
    result = renderer->d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &renderer->d2d_context);
  }
  if (SUCCEEDED(result)) {
    result = acquire_shared_dwrite_factory(&renderer->dwrite_factory);
  }

  const DXGI_SWAP_CHAIN_DESC1 swap_chain_description = composition_swap_chain_description(width, height);

  if (SUCCEEDED(result)) {
    result = dxgi_factory->CreateSwapChainForComposition(renderer->device, &swap_chain_description, nullptr, &renderer->swap_chain);
  }
  if (SUCCEEDED(result)) {
    // The v3 entry point still serves the v1 interface used everywhere here, and additionally
    // exposes IDCompositionDevice3 for the launcher's show/hide blur. Older systems fall back.
    result = DCompositionCreateDevice3(dxgi_device, __uuidof(IDCompositionDevice), reinterpret_cast<void **>(&renderer->composition_device));
    if (FAILED(result)) {
      result = DCompositionCreateDevice(dxgi_device, __uuidof(IDCompositionDevice), reinterpret_cast<void **>(&renderer->composition_device));
    }
    if (SUCCEEDED(result) && FAILED(renderer->composition_device->QueryInterface(__uuidof(IDCompositionDevice3), reinterpret_cast<void **>(&renderer->composition_device3)))) {
      renderer->composition_device3 = nullptr;
    }
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->CreateTargetForHwnd(reinterpret_cast<HWND>(window_handle), FALSE, &renderer->composition_target);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->CreateVisual(&renderer->composition_root);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->CreateVisual(&renderer->composition_visual);
  }
  if (SUCCEEDED(result) && renderer->embedded_surface_overlay_enabled) {
    result = renderer->composition_device->CreateVisual(&renderer->overlay_visual);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_visual->SetContent(renderer->swap_chain);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_root->AddVisual(renderer->composition_visual, FALSE, nullptr);
  }
  if (SUCCEEDED(result) && renderer->embedded_surface_overlay_enabled) {
    result = renderer->composition_root->AddVisual(renderer->overlay_visual, TRUE, renderer->composition_visual);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_target->SetRoot(renderer->composition_root);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->Commit();
    renderer->last_composition_commit_result = result;
  }
  if (SUCCEEDED(result)) {
    result = create_target_bitmap(renderer, renderer->swap_chain, &renderer->target_bitmap);
  }
  if (SUCCEEDED(result)) {
    const D2D1_COLOR_F initial_color = make_color(255, 255, 255, 255);
    result = renderer->d2d_context->CreateSolidColorBrush(initial_color, &renderer->brush);
  }
  if (SUCCEEDED(result)) {
    renderer->d2d_context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    renderer->d2d_context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  }

  release_com(&dxgi_factory);
  release_com(&adapter);
  release_com(&dxgi_device);

  if (FAILED(result)) {
    destroy_renderer(renderer);
    return result;
  }

  *renderer_out = renderer;
  return S_OK;
}

// wox_renderer_get_diagnostics returns a compact snapshot suitable for user-provided logs.
extern "C" int32_t wox_renderer_get_diagnostics(WoxRenderer *renderer, char *buffer, uint32_t buffer_size) {
  if (renderer == nullptr || buffer == nullptr || buffer_size == 0) {
    return E_INVALIDARG;
  }
  char adapter_name[256] = {};
  WideCharToMultiByte(CP_UTF8, 0, renderer->adapter_description.Description, -1, adapter_name, sizeof(adapter_name), nullptr, nullptr);
  const HRESULT removed_reason = renderer->device == nullptr ? E_UNEXPECTED : renderer->device->GetDeviceRemovedReason();
  std::snprintf(
      buffer,
      buffer_size,
      "adapter=%s vendorId=0x%04X deviceId=0x%04X subsystemId=0x%08X revision=%u luid=%08X:%08X warp=%d featureLevel=0x%04X size=%ux%u swapEffect=flip_sequential bufferCount=2 alpha=premultiplied compositionCommit=0x%08X endDraw=0x%08X present=0x%08X deviceRemovedReason=0x%08X",
      adapter_name,
      renderer->adapter_description.VendorId,
      renderer->adapter_description.DeviceId,
      renderer->adapter_description.SubSysId,
      renderer->adapter_description.Revision,
      static_cast<uint32_t>(renderer->adapter_description.AdapterLuid.HighPart),
      renderer->adapter_description.AdapterLuid.LowPart,
      renderer->uses_warp,
      static_cast<uint32_t>(renderer->feature_level),
      renderer->width,
      renderer->height,
      static_cast<uint32_t>(renderer->last_composition_commit_result),
      static_cast<uint32_t>(renderer->last_end_draw_result),
      static_cast<uint32_t>(renderer->last_present_result),
      static_cast<uint32_t>(removed_reason));
  buffer[buffer_size - 1] = '\0';
  return S_OK;
}

extern "C" int32_t wox_renderer_uses_software_rendering(WoxRenderer *renderer) {
  return renderer != nullptr && renderer->uses_warp;
}

extern "C" int32_t wox_renderer_resize(WoxRenderer *renderer, uint32_t width, uint32_t height) {
  if (renderer == nullptr || width == 0 || height == 0) {
    return S_OK;
  }
  if (width == renderer->width && height == renderer->height) {
    return S_OK;
  }

  renderer->d2d_context->SetTarget(nullptr);
  finish_composite_bitmaps(renderer, true);
  renderer->caret_valid = false;
  release_com(&renderer->target_bitmap);
  release_com(&renderer->overlay_target_bitmap);

  HRESULT result = renderer->swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
  if (SUCCEEDED(result) && renderer->overlay_swap_chain != nullptr) {
    result = renderer->overlay_swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
  }
  if (FAILED(result)) {
    return result;
  }
  result = create_target_bitmap(renderer, renderer->swap_chain, &renderer->target_bitmap);
  if (SUCCEEDED(result) && renderer->overlay_swap_chain != nullptr) {
    result = create_target_bitmap(renderer, renderer->overlay_swap_chain, &renderer->overlay_target_bitmap);
  }
  if (SUCCEEDED(result)) {
    renderer->width = width;
    renderer->height = height;
  }
  return result;
}

extern "C" int32_t wox_renderer_trim(WoxRenderer *renderer) {
  if (renderer == nullptr || renderer->device == nullptr || renderer->frame_open) {
    return E_UNEXPECTED;
  }
  clear_cached_image_bitmaps(renderer);
  clear_text_caches(renderer);

  IDXGIDevice3 *dxgi_device = nullptr;
  finish_composite_bitmaps(renderer, true);
  const HRESULT result = renderer->device->QueryInterface(__uuidof(IDXGIDevice3), reinterpret_cast<void **>(&dxgi_device));
  if (result == E_NOINTERFACE) {
    return S_OK;
  }
  if (FAILED(result)) {
    return result;
  }
  dxgi_device->Trim();
  dxgi_device->Release();
  return S_OK;
}

extern "C" int32_t wox_renderer_clear_image_cache(WoxRenderer *renderer) {
  if (renderer == nullptr || renderer->d2d_device == nullptr || renderer->frame_open) {
    return E_UNEXPECTED;
  }
  clear_cached_image_bitmaps(renderer);
  clear_text_caches(renderer);
  release_material_resources(renderer);
  finish_composite_bitmaps(renderer, true);
  // Releasing our bitmap references is not enough: Direct2D keeps internal CPU-side resource
  // caches after upload. A hidden window has no useful warm resources, so release them eagerly.
  renderer->d2d_device->ClearResources(0);
  return S_OK;
}

extern "C" int32_t wox_renderer_begin_frame(WoxRenderer *renderer, float scale, float damage_x, float damage_y, float damage_width, float damage_height, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  if (renderer == nullptr || renderer->d2d_context == nullptr || renderer->frame_open) {
    return E_UNEXPECTED;
  }

  if (scale <= 0.0f) {
    return E_INVALIDARG;
  }
  renderer->d2d_context->SetTarget(renderer->target_bitmap);
  renderer->d2d_context->BeginDraw();
  renderer->resource_stats = {};
  renderer->frame_open = true;
  renderer->overlay_active = false;
  renderer->scale = scale;
  renderer->present_dirty = false;
  renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
  const D2D1_COLOR_F color = make_color(red, green, blue, alpha);
  if (damage_width > 0.0f && damage_height > 0.0f) {
    const D2D1_RECT_F damage = {damage_x, damage_y, damage_x + damage_width, damage_y + damage_height};
    const D2D1_SIZE_U target_size = renderer->target_bitmap->GetPixelSize();
    // Present1 dirty rectangles use physical pixels while Direct2D draws in logical coordinates.
    renderer->present_dirty_rect = {
        std::max<LONG>(0, static_cast<LONG>(std::floor(damage_x * scale))),
        std::max<LONG>(0, static_cast<LONG>(std::floor(damage_y * scale))),
        std::min<LONG>(static_cast<LONG>(target_size.width), static_cast<LONG>(std::ceil((damage_x + damage_width) * scale))),
        std::min<LONG>(static_cast<LONG>(target_size.height), static_cast<LONG>(std::ceil((damage_y + damage_height) * scale))),
    };
    renderer->present_dirty = renderer->present_dirty_rect.right > renderer->present_dirty_rect.left && renderer->present_dirty_rect.bottom > renderer->present_dirty_rect.top;
    renderer->d2d_context->PushAxisAlignedClip(damage, D2D1_ANTIALIAS_MODE_ALIASED);
    renderer->damage_clip_active = true;
    renderer->brush->SetColor(color);
    renderer->d2d_context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    renderer->d2d_context->FillRectangle(damage, renderer->brush);
    renderer->d2d_context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
  } else {
    renderer->d2d_context->Clear(&color);
  }
  return S_OK;
}

// Wox draws every rounded shape as a squircle: corners use Figma-style corner smoothing
// (a circular arc blended into the edges with cubic Bézier transitions), which reads as a
// continuous curve instead of the visible "kink" where a circular arc meets a straight edge.
// When the radius reaches half of the shorter side the smoothing budget is exhausted and the
// shape becomes an exact pill, so short controls stay perfect capsules.
static constexpr float kSquircleCornerSmoothing = 0.6f;

struct SquircleCorner {
  float p;          // distance from the corner along each edge where the curve starts
  float a, b, c, d;  // Bézier control distances
  float arc_section; // chord length of the circular arc section, per axis
  float radius;
};

static SquircleCorner squircle_corner(float radius, float budget) {
  SquircleCorner corner = {};
  radius = std::min(radius, budget);
  corner.radius = radius;
  float smoothing = kSquircleCornerSmoothing;
  float p = (1.0f + smoothing) * radius;
  if (p > budget && radius > 0.0f) {
    // Not enough edge length for full smoothing: trade smoothing away first, which turns a
    // half-height radius into a true semicircle.
    smoothing = std::max(0.0f, std::min(smoothing, budget / radius - 1.0f));
    p = std::min(p, budget);
  }
  const float deg = 3.14159265358979323846f / 180.0f;
  const float arc_measure = 90.0f * (1.0f - smoothing);
  corner.arc_section = std::sin(arc_measure * 0.5f * deg) * radius * std::sqrt(2.0f);
  const float alpha = (90.0f - arc_measure) * 0.5f;
  const float p3_to_p4 = radius * std::tan(alpha * 0.5f * deg);
  const float beta = 45.0f * smoothing;
  corner.c = p3_to_p4 * std::cos(beta * deg);
  corner.d = corner.c * std::tan(beta * deg);
  corner.b = (p - corner.arc_section - corner.c - corner.d) / 3.0f;
  corner.a = 2.0f * corner.b;
  corner.p = p;
  return corner;
}

// create_squircle_geometry builds a closed squircle path for rect. A radius of zero or less
// yields a plain rectangle path so callers can use one code path for every corner style.
static HRESULT create_squircle_geometry(ID2D1Factory *factory, const D2D1_RECT_F &rect, float radius, ID2D1Geometry **out) {
  *out = nullptr;
  const float width = rect.right - rect.left;
  const float height = rect.bottom - rect.top;
  if (width <= 0.0f || height <= 0.0f || radius <= 0.0f) {
    // Degenerate rects occur while layouts pass through tiny sizes (a border inset on a 2px box,
    // a collapsing panel). Like Direct2D's own rounded rectangles they must not fail the frame:
    // a plain rectangle geometry fills nothing and strokes as a hairline.
    const D2D1_RECT_F normalized = {std::min(rect.left, rect.right), std::min(rect.top, rect.bottom), std::max(rect.left, rect.right), std::max(rect.top, rect.bottom)};
    ID2D1RectangleGeometry *plain = nullptr;
    const HRESULT result = factory->CreateRectangleGeometry(normalized, &plain);
    *out = plain;
    return result;
  }
  const SquircleCorner k = squircle_corner(radius, std::min(width, height) * 0.5f);
  ID2D1PathGeometry *path = nullptr;
  HRESULT result = factory->CreatePathGeometry(&path);
  ID2D1GeometrySink *sink = nullptr;
  if (SUCCEEDED(result)) result = path->Open(&sink);
  if (FAILED(result)) {
    if (path != nullptr) path->Release();
    return result;
  }
  const float l = rect.left, t = rect.top, r = rect.right, btm = rect.bottom;
  // Each corner is emitted in local (u, v) coordinates: u runs back along the incoming edge
  // from the corner, v forward along the outgoing edge. The second Bézier mirrors the first
  // across the corner diagonal, so both edges meet the arc with matching curvature.
  const auto corner = [&](auto map) {
    sink->AddLine(map(k.p, 0.0f));
    sink->AddBezier(D2D1::BezierSegment(map(k.p - k.a, 0.0f), map(k.p - k.a - k.b, 0.0f), map(k.p - k.a - k.b - k.c, k.d)));
    if (k.arc_section > 0.0f) {
      sink->AddArc(D2D1::ArcSegment(map(k.d, k.p - k.a - k.b - k.c), D2D1::SizeF(k.radius, k.radius), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    }
    sink->AddBezier(D2D1::BezierSegment(map(0.0f, k.p - k.a - k.b), map(0.0f, k.p - k.a), map(0.0f, k.p)));
  };
  sink->SetFillMode(D2D1_FILL_MODE_WINDING);
  sink->BeginFigure(D2D1::Point2F(l + k.p, t), D2D1_FIGURE_BEGIN_FILLED);
  corner([&](float u, float v) { return D2D1::Point2F(r - u, t + v); });   // top-right
  corner([&](float u, float v) { return D2D1::Point2F(r - v, btm - u); }); // bottom-right
  corner([&](float u, float v) { return D2D1::Point2F(l + u, btm - v); }); // bottom-left
  corner([&](float u, float v) { return D2D1::Point2F(l + v, t + u); });   // top-left
  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
  result = sink->Close();
  sink->Release();
  if (FAILED(result)) {
    path->Release();
    return result;
  }
  *out = path;
  return S_OK;
}

extern "C" int32_t wox_renderer_fill_rounded_rect(WoxRenderer *renderer, float x, float y, float width, float height, float radius, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  if (renderer == nullptr || !renderer->frame_open || renderer->brush == nullptr) {
    return E_UNEXPECTED;
  }

  const D2D1_COLOR_F color = make_color(red, green, blue, alpha);
  renderer->brush->SetColor(color);
  const D2D1_RECT_F rect = {x, y, x + width, y + height};
  if (radius <= 0.0f) {
    renderer->d2d_context->FillRectangle(&rect, renderer->brush);
  } else {
    ID2D1Geometry *shape = nullptr;
    const HRESULT result = create_squircle_geometry(renderer->d2d_factory, rect, radius, &shape);
    if (FAILED(result)) return result;
    renderer->d2d_context->FillGeometry(shape, renderer->brush);
    shape->Release();
  }
  return S_OK;
}

extern "C" void wox_renderer_invalidate_caret(WoxRenderer *renderer) {
  renderer->caret_valid = false;
}

// Capture after text/background paint and before the caret, including when it is hidden.
// Failed allocation/copy simply disables the fast path until a later normal frame.
extern "C" void wox_renderer_capture_caret(WoxRenderer *renderer, float x, float y, float width, float height) {
  renderer->caret_valid = false;
  if (!renderer->frame_open || renderer->overlay_active) return;
  const float scale = renderer->scale;
  const D2D1_SIZE_U target = renderer->target_bitmap->GetPixelSize();
  const auto clamp_pixel = [](float value, uint32_t limit) {
    return static_cast<uint32_t>(std::min<float>(std::max(0.0f, value), static_cast<float>(limit)));
  };
  const D2D1_RECT_U source = {
    clamp_pixel(std::floor(x * scale), target.width), clamp_pixel(std::floor(y * scale), target.height),
    clamp_pixel(std::ceil((x + width) * scale), target.width), clamp_pixel(std::ceil((y + height) * scale), target.height)
  };
  if (source.right <= source.left || source.bottom <= source.top) return;
  // Partial updates outside this caret have not restored its background this frame.
  if (renderer->present_dirty && (source.left < static_cast<uint32_t>(renderer->present_dirty_rect.left) ||
      source.top < static_cast<uint32_t>(renderer->present_dirty_rect.top) ||
      source.right > static_cast<uint32_t>(renderer->present_dirty_rect.right) ||
      source.bottom > static_cast<uint32_t>(renderer->present_dirty_rect.bottom))) return;
  const D2D1_SIZE_U size = D2D1::SizeU(source.right - source.left, source.bottom - source.top);
  if (renderer->caret_backdrop != nullptr) {
    const auto old = renderer->caret_backdrop->GetPixelSize();
    if (old.width != size.width || old.height != size.height) release_com(&renderer->caret_backdrop);
  }
  if (renderer->caret_backdrop == nullptr) {
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, renderer->target_bitmap->GetPixelFormat(), 96.0f, 96.0f);
    if (FAILED(renderer->d2d_context->CreateBitmap(size, nullptr, 0, &properties, &renderer->caret_backdrop))) return;
  }
  if (FAILED(renderer->d2d_context->Flush())) return;
  const D2D1_POINT_2U origin = {};
  if (FAILED(renderer->caret_backdrop->CopyFromBitmap(&origin, renderer->target_bitmap, &source))) return;
  renderer->caret_rect = D2D1::RectF(x, y, x + width, y + height);
  renderer->caret_pixels = source;
  renderer->caret_scale = scale;
  renderer->caret_valid = true;
}

// S_FALSE requests normal rendering before any pixels are touched. Restore with SOURCE_COPY
// so translucent backgrounds do not accumulate alpha across successive blink phases.
extern "C" int32_t wox_renderer_repaint_caret(WoxRenderer *renderer, float scale, float x, float y, float width, float height, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  const auto rect = renderer->caret_rect;
  if (!renderer->caret_valid || renderer->caret_backdrop == nullptr || renderer->caret_scale != scale ||
      rect.left != x || rect.top != y || rect.right != x + width || rect.bottom != y + height) return S_FALSE;
  const auto pixels = renderer->caret_pixels;
  // Snap damage outward to physical pixels so restoring antialiased edge pixels is exact.
  HRESULT result = wox_renderer_begin_frame(renderer, scale, pixels.left / scale, pixels.top / scale,
      (pixels.right - pixels.left) / scale, (pixels.bottom - pixels.top) / scale, 0, 0, 0, 0);
  if (FAILED(result)) return result;
  renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
  const D2D1_POINT_2F offset = D2D1::Point2F(static_cast<float>(pixels.left), static_cast<float>(pixels.top));
  renderer->d2d_context->DrawImage(renderer->caret_backdrop, &offset, nullptr, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
  // begin_frame cleared the counters. Reusing the captured backdrop is a real cache hit;
  // the caret fill below is new paint and must not increment this.
  renderer->resource_stats.cache_hits++;
  renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
  return wox_renderer_fill_rounded_rect(renderer, x, y, width, height, 0, red, green, blue, alpha);
}

extern "C" int32_t wox_renderer_fill_convex_polygon(WoxRenderer *renderer, const float *points, int32_t point_count, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  if (renderer == nullptr || !renderer->frame_open || renderer->brush == nullptr || renderer->d2d_factory == nullptr || points == nullptr || point_count < 3 || point_count > 16) {
    return E_INVALIDARG;
  }

  ID2D1PathGeometry *geometry = nullptr;
  HRESULT result = renderer->d2d_factory->CreatePathGeometry(&geometry);
  ID2D1GeometrySink *sink = nullptr;
  if (SUCCEEDED(result)) {
    result = geometry->Open(&sink);
  }
  if (SUCCEEDED(result)) {
    sink->BeginFigure(D2D1::Point2F(points[0], points[1]), D2D1_FIGURE_BEGIN_FILLED);
    for (int32_t index = 1; index < point_count; index++) {
      sink->AddLine(D2D1::Point2F(points[index * 2], points[index * 2 + 1]));
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    result = sink->Close();
  }
  if (SUCCEEDED(result)) {
    renderer->brush->SetColor(make_color(red, green, blue, alpha));
    renderer->d2d_context->FillGeometry(geometry, renderer->brush);
  }
  release_com(&sink);
  release_com(&geometry);
  return result;
}

extern "C" int32_t wox_renderer_stroke_rounded_rect(WoxRenderer *renderer, float x, float y, float width, float height, float radius, float stroke_width, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  if (renderer == nullptr || !renderer->frame_open || renderer->brush == nullptr || width <= 0.0f || height <= 0.0f || stroke_width <= 0.0f) {
    return E_INVALIDARG;
  }

  renderer->brush->SetColor(make_color(red, green, blue, alpha));
  const float inset = stroke_width * 0.5f;
  const D2D1_RECT_F rect = {x + inset, y + inset, x + width - inset, y + height - inset};
  if (radius <= 0.0f) {
    renderer->d2d_context->DrawRectangle(&rect, renderer->brush, stroke_width);
  } else {
    const float inset_radius = std::max(0.0f, radius - inset);
    ID2D1Geometry *shape = nullptr;
    const HRESULT result = create_squircle_geometry(renderer->d2d_factory, rect, inset_radius, &shape);
    if (FAILED(result)) return result;
    renderer->d2d_context->DrawGeometry(shape, renderer->brush, stroke_width);
    shape->Release();
  }
  return S_OK;
}

// wox_renderer_draw_text_utf8 takes an explicit length so Go strings cross the boundary without a copy.
// Shaped layouts are cached by their full inputs, so repeated labels skip DirectWrite shaping.
extern "C" int32_t wox_renderer_draw_text_utf8(WoxRenderer *renderer, const char *text, int32_t text_len, float x, float y, float width, float height, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  if (renderer == nullptr || !renderer->frame_open || renderer->brush == nullptr || renderer->dwrite_factory == nullptr) {
    return E_UNEXPECTED;
  }
  if (text == nullptr || text_len <= 0) {
    return S_OK;
  }

  const uint64_t hash = text_layout_hash(text, text_len, font_size, font_weight, font_family, italic, width, height);
  IDWriteTextLayout *layout = find_cached_text_layout(renderer, hash, text, text_len, font_size, font_weight, font_family, italic, width, height);
  bool retained = layout != nullptr;
  if (layout == nullptr) {
    const std::wstring wide_text = utf8_to_wide_len(text, text_len);
    if (wide_text.empty()) {
      return S_OK;
    }
    renderer->resource_stats.text_rasterizations++;
    const HRESULT result = create_text_layout(renderer, wide_text, font_size, font_weight, font_family, italic, width, height, &layout);
    if (FAILED(result)) {
      return result;
    }
    retained = cache_text_layout(renderer, hash, text, text_len, font_size, font_weight, font_family, italic, width, height, layout);
  }

  const D2D1_COLOR_F color = make_color(red, green, blue, alpha);
  renderer->brush->SetColor(color);
  renderer->d2d_context->DrawTextLayout(D2D1::Point2F(x, y), layout, renderer->brush, static_cast<D2D1_DRAW_TEXT_OPTIONS>(D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT));
  if (!retained) {
    retire_text_layout(renderer, layout);
  }
  return S_OK;
}

extern "C" int32_t wox_renderer_draw_text(WoxRenderer *renderer, const char *text, float x, float y, float width, float height, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha) {
  const int32_t text_len = text == nullptr ? 0 : static_cast<int32_t>(std::strlen(text));
  return wox_renderer_draw_text_utf8(renderer, text, text_len, x, y, width, height, font_size, font_weight, font_family, italic, red, green, blue, alpha);
}

extern "C" int32_t wox_renderer_draw_image(WoxRenderer *renderer, uint64_t image_id, const uint8_t *pixels, uint32_t image_width, uint32_t image_height, uint32_t row_stride, uint8_t pixel_format, float x, float y, float width, float height, float rotation_radians, float corner_radius, float source_x, float source_y, float source_width, float source_height) {
  if (renderer == nullptr || !renderer->frame_open || pixels == nullptr || image_width == 0 || image_height == 0 || row_stride < image_width * 4 || pixel_format > 1 || width <= 0.0f || height <= 0.0f) {
    return E_INVALIDARG;
  }

  const bool bgra_opaque = pixel_format == 1;
  D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_NONE,
      D2D1::PixelFormat(bgra_opaque ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM,
                        bgra_opaque ? D2D1_ALPHA_MODE_IGNORE : D2D1_ALPHA_MODE_PREMULTIPLIED),
      96.0f,
      96.0f);
  ID2D1Bitmap1 *bitmap = nullptr;
  bool release_bitmap = true;
  const uint64_t image_bytes = static_cast<uint64_t>(row_stride) * image_height;
  if (image_id != 0 && (bitmap = find_cached_image_bitmap(renderer, image_id)) != nullptr) {
    release_bitmap = false;
  } else {
    HRESULT result = renderer->d2d_context->CreateBitmap(D2D1::SizeU(image_width, image_height), pixels, row_stride, &properties, &bitmap);
    if (FAILED(result)) {
      return result;
    }
    renderer->resource_stats.image_creates++;
    renderer->resource_stats.image_uploads++;
    if (cache_image_bitmap(renderer, image_id, image_bytes, bitmap)) {
      release_bitmap = false;
    } else if (image_id != 0) {
      constexpr uint64_t max_cached_large_image_bytes = 256ULL * 1024ULL * 1024ULL;
      if (image_bytes <= max_cached_large_image_bytes) {
        auto total_large_bytes = [&]() {
          uint64_t total = 0;
          for (const CachedImageBitmap &entry : renderer->cached_large_image_bitmaps) {
            if (entry.bitmap != nullptr) {
              total += entry.byte_size;
            }
          }
          return total;
        };
        auto find_free_large_slot = [&]() -> CachedImageBitmap * {
          for (CachedImageBitmap &entry : renderer->cached_large_image_bitmaps) {
            if (entry.bitmap == nullptr) {
              return &entry;
            }
          }
          return nullptr;
        };
        while (find_free_large_slot() == nullptr || total_large_bytes() + image_bytes > max_cached_large_image_bytes) {
          CachedImageBitmap *oldest = nullptr;
          for (CachedImageBitmap &entry : renderer->cached_large_image_bitmaps) {
            if (entry.bitmap != nullptr && (oldest == nullptr || entry.last_used < oldest->last_used)) {
              oldest = &entry;
            }
          }
          if (oldest == nullptr) {
            break;
          }
          renderer->frame_image_bitmaps.push_back(*oldest);
          renderer->resource_stats.cache_evictions++;
          *oldest = {};
        }
        if (CachedImageBitmap *slot = find_free_large_slot(); slot != nullptr && total_large_bytes() + image_bytes <= max_cached_large_image_bytes) {
          *slot = CachedImageBitmap{
              image_id,
              image_bytes,
              ++renderer->cached_image_use_serial,
              bitmap,
          };
        } else {
          renderer->frame_image_bitmaps.push_back(CachedImageBitmap{image_id, image_bytes, 0, bitmap});
        }
      } else {
        renderer->frame_image_bitmaps.push_back(CachedImageBitmap{image_id, image_bytes, 0, bitmap});
      }
      release_bitmap = false;
    }
  }
  HRESULT result = S_OK;
  D2D1_MATRIX_3X2_F transform;
  renderer->d2d_context->GetTransform(&transform);
  D2D1_RECT_F destination = {x, y, x + width, y + height};
  // Snap only axis-aligned edges, in physical target coordinates. Rounding local
  // geometry before an affine map makes equivalent snapshot/rebased draws differ.
  if (rotation_radians == 0.0f && transform._12 == 0.0f && transform._21 == 0.0f) {
    const auto snap = [](float value, float scale, float offset) {
      if (scale == 0.0f) return value;
      const float result = (std::round(value * scale + offset) - offset) / scale;
      return std::isfinite(result) ? result : value;
    };
    destination = {snap(x, transform._11, transform._31), snap(y, transform._22, transform._32),
                   snap(x + width, transform._11, transform._31), snap(y + height, transform._22, transform._32)};
  }
  const D2D1_RECT_F source = {source_x, source_y, source_x + source_width, source_y + source_height};
  if (rotation_radians != 0.0f) {
    const float degrees = rotation_radians * 180.0f / 3.14159265358979323846f;
    const D2D1_POINT_2F center = D2D1::Point2F(x + width * 0.5f, y + height * 0.5f);
    renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Rotation(degrees, center) * transform);
  }
  ID2D1Geometry *clip_geometry = nullptr;
  if (corner_radius > 0.0f) {
    const float radius = std::min(corner_radius, std::min(width, height) * 0.5f);
    result = create_squircle_geometry(renderer->d2d_factory, destination, radius, &clip_geometry);
    if (FAILED(result)) {
      renderer->d2d_context->SetTransform(transform);
      if (release_bitmap) {
        bitmap->Release();
      }
      return result;
    }
    D2D1_LAYER_PARAMETERS1 layer = {};
    layer.contentBounds = D2D1::InfiniteRect();
    layer.geometricMask = clip_geometry;
    layer.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    layer.maskTransform = D2D1::Matrix3x2F::Identity();
    layer.opacity = 1.0f;
    layer.layerOptions = D2D1_LAYER_OPTIONS1_NONE;
    renderer->d2d_context->PushLayer(&layer, nullptr);
  }
  renderer->d2d_context->DrawBitmap(bitmap, &destination, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &source);
  if (clip_geometry != nullptr) {
    renderer->d2d_context->PopLayer();
    clip_geometry->Release();
  }
  if (rotation_radians != 0.0f) {
    renderer->d2d_context->SetTransform(transform);
  }
  if (release_bitmap) {
    bitmap->Release();
  }
  return S_OK;
}

// ensure_material_resources lazily creates the crop -> Gaussian blur -> tone graph and grows the
// backdrop copy to at least the requested pixel size. It only grows, so a panel and a
// tooltip of different sizes in the same frame share one bitmap instead of reallocating.
static HRESULT ensure_material_resources(WoxRenderer *renderer, uint32_t width, uint32_t height) {
  if (renderer->material_source_bitmap == nullptr || renderer->material_source_size.width < width || renderer->material_source_size.height < height) {
    release_com(&renderer->material_source_bitmap);
    const D2D1_SIZE_U size = D2D1::SizeU(std::max(width, renderer->material_source_size.width), std::max(height, renderer->material_source_size.height));
    renderer->material_source_size = {};
    // Same pixel format as the swap chain: CopyFromBitmap does not convert.
    D2D1_BITMAP_PROPERTIES1 properties = {};
    properties.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    properties.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    properties.dpiX = 96.0f;
    properties.dpiY = 96.0f;
    properties.bitmapOptions = D2D1_BITMAP_OPTIONS_NONE;
    HRESULT result = renderer->d2d_context->CreateBitmap(size, nullptr, 0, &properties, &renderer->material_source_bitmap);
    if (FAILED(result)) {
      return result;
    }
    renderer->material_source_size = size;
  }
  if (renderer->material_crop_effect == nullptr) {
    HRESULT result = renderer->d2d_context->CreateEffect(CLSID_D2D1Crop, &renderer->material_crop_effect);
    if (FAILED(result)) {
      return result;
    }
  }
  if (renderer->material_blur_effect == nullptr) {
    HRESULT result = renderer->d2d_context->CreateEffect(CLSID_D2D1GaussianBlur, &renderer->material_blur_effect);
    if (FAILED(result)) {
      return result;
    }
    renderer->material_blur_effect->SetInputEffect(0, renderer->material_crop_effect);
    // SPEED lets Direct2D downsample internally for large kernels, which is what a frosted
    // backdrop wants anyway. HARD keeps the output inside the copied region; the margin the
    // caller adds around the surface is what keeps its edge from sampling transparent padding.
    // MinGW's d2d1effects.h lacks the D2D1_GAUSSIANBLUR_OPTIMIZATION enum; SPEED is 0 in the Windows SDK.
    const UINT32 optimization_speed = 0;
    const UINT32 border_mode = D2D1_BORDER_MODE_HARD;
    renderer->material_blur_effect->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, optimization_speed);
    renderer->material_blur_effect->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, border_mode);
  }
  if (renderer->material_tone_effect == nullptr) {
    HRESULT result = renderer->d2d_context->CreateEffect(CLSID_D2D1ColorMatrix, &renderer->material_tone_effect);
    if (FAILED(result)) {
      return result;
    }
    renderer->material_tone_effect->SetInputEffect(0, renderer->material_blur_effect);
  }
  return S_OK;
}

// Clip suspension keeps the authored geometry alive while a backdrop snapshot flushes prior drawing.
static void suspend_renderer_clip(WoxRenderer *renderer) {
  if (!renderer->clip_active) return;
  if (renderer->clip_polygon != nullptr) renderer->d2d_context->PopLayer();
  else renderer->d2d_context->PopAxisAlignedClip();
  renderer->clip_active = false;
}

// Clips are recorded in target logical coordinates and never inherit the current paint matrix.
static void resume_renderer_clip(WoxRenderer *renderer) {
  D2D1_MATRIX_3X2_F transform;
  renderer->d2d_context->GetTransform(&transform);
  renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Scale(renderer->scale, renderer->scale));
  if (renderer->clip_polygon != nullptr) {
    auto layer = D2D1::LayerParameters1(D2D1::InfiniteRect(), renderer->clip_polygon);
    layer.layerOptions = D2D1_LAYER_OPTIONS1_INITIALIZE_FROM_BACKGROUND;
    const auto blend = renderer->d2d_context->GetPrimitiveBlend();
    renderer->d2d_context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    renderer->d2d_context->PushLayer(&layer, nullptr);
    renderer->d2d_context->SetPrimitiveBlend(blend);
  } else {
    renderer->d2d_context->PushAxisAlignedClip(renderer->clip_rect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  }
  renderer->d2d_context->SetTransform(transform);
  renderer->clip_active = true;
}

// blur_floating_material_backdrop replaces the pixels inside the rounded surface with a
// blurred copy of what the frame has drawn there so far. Direct2D runs on the selected device:
// copy the region (plus margin) out of the back buffer, run it through the blur graph, and
// draw it back inside the transformed rounded shape. Every
// step that can fail runs before the target is touched, so a failure leaves it as it was.
static HRESULT blur_floating_material_backdrop(WoxRenderer *renderer, float x, float y, float width, float height, float radius, float blur_sigma, float blur_margin, float brightness, float saturation, uint8_t tint_red, uint8_t tint_green, uint8_t tint_blue) {
  const float scale = renderer->scale;
  D2D1::Matrix3x2F transform;
  renderer->d2d_context->GetTransform(&transform);
  const D2D1_SIZE_U target_size = renderer->target_bitmap->GetPixelSize();
  const auto clamp_pixel = [](float value, uint32_t limit) {
    return static_cast<uint32_t>(std::min<float>(std::max(0.0f, value), static_cast<float>(limit)));
  };
  // Sampling is in physical target axes, not the surface's rotated/scaled local axes.
  const D2D1_POINT_2F points[] = {
      transform.TransformPoint(D2D1::Point2F(x, y)), transform.TransformPoint(D2D1::Point2F(x + width, y)),
      transform.TransformPoint(D2D1::Point2F(x + width, y + height)), transform.TransformPoint(D2D1::Point2F(x, y + height))};
  float min_x = points[0].x, max_x = points[0].x, min_y = points[0].y, max_y = points[0].y;
  for (const auto &point : points) {
    min_x = std::min(min_x, point.x); max_x = std::max(max_x, point.x);
    min_y = std::min(min_y, point.y); max_y = std::max(max_y, point.y);
  }
  const uint32_t left = clamp_pixel(std::floor(min_x - blur_margin * scale), target_size.width);
  const uint32_t top = clamp_pixel(std::floor(min_y - blur_margin * scale), target_size.height);
  const uint32_t right = clamp_pixel(std::ceil(max_x + blur_margin * scale), target_size.width);
  const uint32_t bottom = clamp_pixel(std::ceil(max_y + blur_margin * scale), target_size.height);
  if (right <= left || bottom <= top) {
    return S_OK;
  }
  const uint32_t source_width = right - left;
  const uint32_t source_height = bottom - top;

  HRESULT result = ensure_material_resources(renderer, source_width, source_height);
  if (FAILED(result)) {
    return result;
  }
  // Suppress bright, saturated icon blobs without changing the surface's authored alpha.
  const auto tone = floating_material_tone_matrix(tint_red / 255.0f, tint_green / 255.0f, tint_blue / 255.0f, brightness, saturation);
  result = renderer->material_tone_effect->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, tone);
  if (SUCCEEDED(result)) {
    result = renderer->material_tone_effect->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
  }
  if (FAILED(result)) {
    return result;
  }
  // The copy reads the back buffer, so every primitive recorded before the material
  // must have landed there first.
  const bool restore_clip = renderer->clip_active;
  suspend_renderer_clip(renderer);
  result = renderer->d2d_context->Flush();
  const D2D1_POINT_2U destination = D2D1::Point2U(0, 0);
  const D2D1_RECT_U source = D2D1::RectU(left, top, right, bottom);
  ID2D1Bitmap1 *backdrop = renderer->composite_layers.empty() ? renderer->target_bitmap : renderer->composite_layers.back().bitmap;
  if (SUCCEEDED(result)) result = backdrop == nullptr ? E_UNEXPECTED : renderer->material_source_bitmap->CopyFromBitmap(&destination, backdrop, &source);
  if (restore_clip) resume_renderer_clip(renderer);
  if (FAILED(result)) {
    return result;
  }
  renderer->material_crop_effect->SetInput(0, renderer->material_source_bitmap);
  // The cached bitmap may be larger than this region; crop so stale pixels beyond it never
  // bleed into the kernel.
  const D2D1_VECTOR_4F crop = {0.0f, 0.0f, static_cast<float>(source_width), static_cast<float>(source_height)};
  renderer->material_crop_effect->SetValue(D2D1_CROP_PROP_RECT, crop);
  // The bitmap is in physical pixels and drawn under an identity transform below, so the
  // standard deviation is physical as well.
  const float sigma = blur_sigma * scale;
  renderer->material_blur_effect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma);

  // Keep the exact rounded silhouette; clearing an axis-aligned envelope damages rotated corners.
  const D2D1_RECT_F bounds = {x, y, x + width, y + height};
  const float clamped_radius = std::min(std::max(0.0f, radius), std::min(width, height) * 0.5f);
  ID2D1Geometry *shape = nullptr;
  result = create_squircle_geometry(renderer->d2d_factory, bounds, clamped_radius, &shape);
  if (SUCCEEDED(result)) {
    // COPY on the layer replaces all four channels through its antialiased mask, rather than
    // source-over compositing the blurred translucent backdrop onto the original a second time.
    const D2D1_POINT_2F offset = D2D1::Point2F(static_cast<float>(left), static_cast<float>(top));
    D2D1_LAYER_PARAMETERS1 layer = {};
    layer.contentBounds = D2D1::InfiniteRect();
    layer.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    layer.maskTransform = D2D1::Matrix3x2F::Identity();
    layer.opacity = 1.0f;
    layer.geometricMask = shape;
    layer.layerOptions = D2D1_LAYER_OPTIONS1_INITIALIZE_FROM_BACKGROUND;
    const auto blend = renderer->d2d_context->GetPrimitiveBlend();
    renderer->d2d_context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    renderer->d2d_context->PushLayer(&layer, nullptr);
    renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
    renderer->d2d_context->DrawImage(renderer->material_tone_effect, &offset, nullptr, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
    renderer->d2d_context->SetTransform(transform);
    renderer->d2d_context->PopLayer();
    renderer->d2d_context->SetPrimitiveBlend(blend);
  }
  release_com(&shape);
  // Drop the bitmap reference held by the graph so a later resize can release it promptly.
  renderer->material_crop_effect->SetInput(0, nullptr);
  return result;
}

// wox_renderer_edge_blur softens content scrolling under an edge, the way scroll edges on glass
// behave: the region already drawn under the strip is blurred and laid back over itself through
// a gradient, transparent on the content side and opaque at the edge, so the content goes from
// sharp to fully blurred as it approaches the edge. The copy includes a margin around the strip
// so the kernel never samples empty pixels and darkens the strip's sides.
extern "C" int32_t wox_renderer_edge_blur(WoxRenderer *renderer, float x, float y, float width, float height, float sigma, int32_t edge_at_top) {
  if (renderer == nullptr || !renderer->frame_open || renderer->target_bitmap == nullptr) return E_UNEXPECTED;
  if (!(width > 0.0f && height > 0.0f && sigma > 0.0f)) return S_OK;
  D2D1::Matrix3x2F transform;
  renderer->d2d_context->GetTransform(&transform);
  if (transform._12 != 0.0f || transform._21 != 0.0f) return S_OK;  // only axis-aligned strips
  const D2D1_POINT_2F a = transform.TransformPoint(D2D1::Point2F(x, y));
  const D2D1_POINT_2F b = transform.TransformPoint(D2D1::Point2F(x + width, y + height));
  const float physical_sigma = sigma * transform._11;
  const float margin = std::ceil(3.0f * physical_sigma);
  const D2D1_SIZE_U target_size = renderer->target_bitmap->GetPixelSize();
  const auto clamp_pixel = [](float value, uint32_t limit) {
    return static_cast<uint32_t>(std::min<float>(std::max(0.0f, value), static_cast<float>(limit)));
  };
  const uint32_t left = clamp_pixel(std::floor(std::min(a.x, b.x) - margin), target_size.width);
  const uint32_t top = clamp_pixel(std::floor(std::min(a.y, b.y) - margin), target_size.height);
  const uint32_t right = clamp_pixel(std::ceil(std::max(a.x, b.x) + margin), target_size.width);
  const uint32_t bottom = clamp_pixel(std::ceil(std::max(a.y, b.y) + margin), target_size.height);
  if (right <= left || bottom <= top) return S_OK;
  HRESULT result = ensure_material_resources(renderer, right - left, bottom - top);
  if (FAILED(result)) return result;
  const bool restore_clip = renderer->clip_active;
  suspend_renderer_clip(renderer);
  result = renderer->d2d_context->Flush();
  const D2D1_POINT_2U destination = D2D1::Point2U(0, 0);
  const D2D1_RECT_U source = D2D1::RectU(left, top, right, bottom);
  ID2D1Bitmap1 *backdrop = renderer->composite_layers.empty() ? renderer->target_bitmap : renderer->composite_layers.back().bitmap;
  if (SUCCEEDED(result)) result = backdrop == nullptr ? E_UNEXPECTED : renderer->material_source_bitmap->CopyFromBitmap(&destination, backdrop, &source);
  if (restore_clip) resume_renderer_clip(renderer);
  if (FAILED(result)) return result;
  renderer->material_crop_effect->SetInput(0, renderer->material_source_bitmap);
  renderer->material_crop_effect->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(0.0f, 0.0f, static_cast<float>(right - left), static_cast<float>(bottom - top)));
  renderer->material_blur_effect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, physical_sigma);

  // The ramp: opaque blur at the edge, nothing where the strip meets the content. An ease-in
  // curve keeps the content readable until it is well into the strip.
  const D2D1_GRADIENT_STOP stops[] = {
      {0.0f, D2D1::ColorF(0, 0, 0, 1.0f)}, {0.45f, D2D1::ColorF(0, 0, 0, 0.55f)}, {1.0f, D2D1::ColorF(0, 0, 0, 0.0f)},
  };
  ID2D1GradientStopCollection *collection = nullptr;
  ID2D1LinearGradientBrush *ramp = nullptr;
  result = renderer->d2d_context->CreateGradientStopCollection(stops, 3, &collection);
  const float strip_top = std::min(a.y, b.y), strip_bottom = std::max(a.y, b.y);
  const D2D1_POINT_2F edge = D2D1::Point2F(0.0f, edge_at_top ? strip_top : strip_bottom);
  const D2D1_POINT_2F inner = D2D1::Point2F(0.0f, edge_at_top ? strip_bottom : strip_top);
  if (SUCCEEDED(result)) result = renderer->d2d_context->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(edge, inner), collection, &ramp);
  if (SUCCEEDED(result)) {
    const D2D1_RECT_F strip = D2D1::RectF(std::min(a.x, b.x), strip_top, std::max(a.x, b.x), strip_bottom);
    D2D1_LAYER_PARAMETERS1 layer = {};
    layer.contentBounds = strip;
    layer.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    layer.maskTransform = D2D1::Matrix3x2F::Identity();
    layer.opacity = 1.0f;
    layer.opacityBrush = ramp;
    renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
    renderer->d2d_context->PushLayer(&layer, nullptr);
    const D2D1_POINT_2F offset = D2D1::Point2F(static_cast<float>(left), static_cast<float>(top));
    renderer->d2d_context->DrawImage(renderer->material_blur_effect, &offset, nullptr, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    renderer->d2d_context->PopLayer();
    renderer->d2d_context->SetTransform(transform);
  }
  release_com(&ramp);
  release_com(&collection);
  renderer->material_crop_effect->SetInput(0, nullptr);
  return result;
}

// wox_renderer_floating_material realises DisplayList.FloatingMaterial on Windows: blur the
// main surface under the rounded rectangle in place, then paint the theme tint and hairline
// edge over it. It must run after the content beneath the surface and before the surface
// content, which is the order the display list records. WARP must use the same blur and
// tone graph: tint alone leaves sharp background text showing through floating controls.
// The overlay surface has nothing beneath the panel to sample (WebView pixels live in a
// sibling visual), so its tint remains opaque instead.
extern "C" int32_t wox_renderer_floating_material(WoxRenderer *renderer, float x, float y, float width, float height, float radius, float blur_sigma, float blur_margin, float brightness, float saturation, uint8_t tint_red, uint8_t tint_green, uint8_t tint_blue, uint8_t tint_alpha, uint8_t edge_red, uint8_t edge_green, uint8_t edge_blue, uint8_t edge_alpha) {
  if (renderer == nullptr || !renderer->frame_open || renderer->brush == nullptr || renderer->target_bitmap == nullptr) {
    return E_UNEXPECTED;
  }
  if (width <= 0.0f || height <= 0.0f) {
    return E_INVALIDARG;
  }
  if (!renderer->overlay_active && (blur_sigma > 0.0f || brightness != 1.0f || saturation != 1.0f)) {
    const HRESULT result = blur_floating_material_backdrop(renderer, x, y, width, height, radius, blur_sigma, blur_margin, brightness, saturation, tint_red, tint_green, tint_blue);
    // A lost device must surface through the normal recovery path; any other failure only
    // costs the blur, and the tint below still reads as a panel.
    if (FAILED(result) && (renderer->test_offscreen || FAILED(renderer->device->GetDeviceRemovedReason()))) {
      return result;
    }
  }
  if (renderer->overlay_active && tint_alpha != 0) {
    tint_alpha = 255;
  }
  if (tint_alpha != 0) {
    const int32_t result = wox_renderer_fill_rounded_rect(renderer, x, y, width, height, radius, tint_red, tint_green, tint_blue, tint_alpha);
    if (FAILED(result)) {
      return result;
    }
  }
  if (edge_alpha != 0) {
    return wox_renderer_stroke_rounded_rect(renderer, x, y, width, height, radius, 1.0f, edge_red, edge_green, edge_blue, edge_alpha);
  }
  return S_OK;
}

extern "C" int32_t wox_renderer_begin_embedded_surface_overlay(WoxRenderer *renderer) {
  if (renderer == nullptr || !renderer->frame_open || renderer->overlay_active) {
    return E_UNEXPECTED;
  }
  HRESULT result = ensure_embedded_surface_overlay(renderer);
  if (FAILED(result)) {
    return result;
  }
  const bool restore_clip = renderer->clip_active;
  const D2D1_RECT_F clip_rect = renderer->clip_rect;
  ID2D1PathGeometry *clip_polygon = renderer->clip_polygon;
  if (clip_polygon != nullptr) clip_polygon->AddRef();
  wox_renderer_clear_clip(renderer);
  if (renderer->damage_clip_active) {
    renderer->d2d_context->PopAxisAlignedClip();
    renderer->damage_clip_active = false;
  }
  result = renderer->d2d_context->EndDraw();
  if (FAILED(result)) {
    release_com(&clip_polygon);
    return result;
  }
  renderer->d2d_context->SetTarget(renderer->overlay_target_bitmap);
  renderer->d2d_context->BeginDraw();
  const D2D1_COLOR_F transparent = D2D1::ColorF(0, 0.0f);
  renderer->d2d_context->Clear(&transparent);
  renderer->overlay_active = true;
  if (restore_clip) {
    renderer->clip_rect = clip_rect;
    renderer->clip_polygon = clip_polygon;
    resume_renderer_clip(renderer);
  }
  return S_OK;
}

extern "C" int32_t wox_renderer_create_webview_visual(WoxRenderer *renderer, void **visual, void **root_visual_target) {
  if (renderer == nullptr || visual == nullptr || root_visual_target == nullptr) {
    return E_INVALIDARG;
  }
  *visual = nullptr;
  *root_visual_target = nullptr;
  WoxWebViewVisual *webview_visual = new (std::nothrow) WoxWebViewVisual();
  if (webview_visual == nullptr) {
    return E_OUTOFMEMORY;
  }
  HRESULT result = renderer->composition_device->CreateVisual(&webview_visual->host);
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->CreateVisual(&webview_visual->target);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->CreateRectangleClip(&webview_visual->clip);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->host->AddVisual(webview_visual->target, TRUE, nullptr);
  }
  if (SUCCEEDED(result)) {
    // Insert the WebView between the application background and its overlay UI.
    result = renderer->composition_root->AddVisual(webview_visual->host, FALSE, renderer->overlay_visual);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->Commit();
  }
  if (FAILED(result)) {
    release_com(&webview_visual->clip);
    release_com(&webview_visual->target);
    release_com(&webview_visual->host);
    delete webview_visual;
    return result;
  }
  *visual = webview_visual;
  *root_visual_target = webview_visual->target;
  return S_OK;
}

extern "C" int32_t wox_renderer_set_webview_visual_bounds(WoxRenderer *renderer, void *visual, float x, float y, float width, float height, float corner_radius) {
  if (renderer == nullptr || visual == nullptr) {
    return E_INVALIDARG;
  }
  WoxWebViewVisual *webview_visual = static_cast<WoxWebViewVisual *>(visual);
  HRESULT result = webview_visual->host->SetOffsetX(x);
  if (SUCCEEDED(result)) {
    result = webview_visual->host->SetOffsetY(y);
  }
  const float radius = std::max(0.0f, std::min(corner_radius, std::min(width, height) * 0.5f));
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetLeft(0.0f);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetTop(0.0f);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetRight(width);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetBottom(height);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetTopLeftRadiusX(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetTopLeftRadiusY(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetTopRightRadiusX(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetTopRightRadiusY(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetBottomLeftRadiusX(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetBottomLeftRadiusY(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetBottomRightRadiusX(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->clip->SetBottomRightRadiusY(radius);
  }
  if (SUCCEEDED(result)) {
    result = webview_visual->host->SetClip(webview_visual->clip);
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->Commit();
  }
  return result;
}

extern "C" int32_t wox_renderer_remove_webview_visual(WoxRenderer *renderer, void *visual) {
  if (renderer == nullptr || visual == nullptr) {
    return E_INVALIDARG;
  }
  WoxWebViewVisual *webview_visual = static_cast<WoxWebViewVisual *>(visual);
  HRESULT result = renderer->composition_root->RemoveVisual(webview_visual->host);
  if (webview_visual->host != nullptr) {
    HRESULT remove_children_result = webview_visual->host->RemoveAllVisuals();
    if (SUCCEEDED(result)) {
      result = remove_children_result;
    }
  }
  if (SUCCEEDED(result)) {
    result = renderer->composition_device->Commit();
  }
  release_com(&webview_visual->target);
  release_com(&webview_visual->clip);
  release_com(&webview_visual->host);
  delete webview_visual;
  return result;
}

// Geometry is local logical space; display scaling is applied exactly once at this boundary.
extern "C" int32_t wox_renderer_set_transform(WoxRenderer *renderer, float a, float b, float c, float d, float tx, float ty) {
  if (renderer == nullptr || !renderer->frame_open) return E_UNEXPECTED;
  const auto matrix = D2D1::Matrix3x2F(a, b, c, d, tx, ty) * D2D1::Matrix3x2F::Scale(renderer->scale, renderer->scale);
  if (!std::isfinite(matrix._11) || !std::isfinite(matrix._12) || !std::isfinite(matrix._21) || !std::isfinite(matrix._22) || !std::isfinite(matrix._31) || !std::isfinite(matrix._32)) return E_INVALIDARG;
  renderer->d2d_context->SetTransform(matrix);
  return S_OK;
}

// Recorded clips are already in target logical coordinates, independent of the current paint matrix.
extern "C" int32_t wox_renderer_set_clip_rect(WoxRenderer *renderer, float x, float y, float width, float height) {
  if (renderer == nullptr || !renderer->frame_open) {
    return E_UNEXPECTED;
  }
  wox_renderer_clear_clip(renderer);
  const float clipped_width = width > 0.0f ? width : 0.0f;
  const float clipped_height = height > 0.0f ? height : 0.0f;
  const D2D1_RECT_F rect = {x, y, x + clipped_width, y + clipped_height};
  renderer->clip_rect = rect;
  resume_renderer_clip(renderer);
  return S_OK;
}

// Axis-aligned D2D clips only keep a rotated rectangle's envelope. A path layer preserves its silhouette.
extern "C" int32_t wox_renderer_set_clip_polygon(WoxRenderer *renderer, const float *points, int32_t point_count) {
  if (renderer == nullptr || !renderer->frame_open) return E_UNEXPECTED;
  if (points == nullptr || point_count < 3) return E_INVALIDARG;
  for (int32_t i = 0; i < point_count; i++) {
    if (!std::isfinite(points[i * 2]) || !std::isfinite(points[i * 2 + 1])) return E_INVALIDARG;
  }
  ID2D1PathGeometry *geometry = nullptr;
  ID2D1GeometrySink *sink = nullptr;
  HRESULT result = renderer->d2d_factory->CreatePathGeometry(&geometry);
  if (SUCCEEDED(result)) result = geometry->Open(&sink);
  if (SUCCEEDED(result)) {
    sink->BeginFigure(D2D1::Point2F(points[0], points[1]), D2D1_FIGURE_BEGIN_FILLED);
    for (int32_t i = 1; i < point_count; i++) sink->AddLine(D2D1::Point2F(points[i * 2], points[i * 2 + 1]));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    result = sink->Close();
  }
  release_com(&sink);
  if (FAILED(result)) {
    release_com(&geometry);
    return result;
  }
  wox_renderer_clear_clip(renderer);
  renderer->clip_polygon = geometry;
  resume_renderer_clip(renderer);
  return S_OK;
}

extern "C" int32_t wox_renderer_clear_clip(WoxRenderer *renderer) {
  if (renderer == nullptr || !renderer->frame_open) {
    return E_UNEXPECTED;
  }
  if (renderer->clip_active) {
    suspend_renderer_clip(renderer);
    release_com(&renderer->clip_polygon);
  }
  return S_OK;
}

// Only backdrop-reading groups need an explicit target: D2D's pending layer content is not readable.
static HRESULT begin_composite(WoxRenderer *renderer, float x, float y, float width, float height, float opacity, ID2D1LinearGradientBrush *mask, bool backdrop) {
  wox_renderer_clear_clip(renderer);
  CompositeLayer group;
  group.bounds = D2D1::RectF(x, y, x + width, y + height);
  group.opacity = opacity;
  group.mask = mask;
  renderer->d2d_context->GetTransform(&group.transform);
  if (mask != nullptr) mask->AddRef();
  if (backdrop) {
    group.parent = renderer->composite_layers.empty() ? (renderer->overlay_active ? renderer->overlay_target_bitmap : renderer->target_bitmap) : renderer->composite_layers.back().bitmap;
    // The encoder marks all ancestors of a material, so no opaque native layer can hide its pixels.
    if (group.parent == nullptr) {
      release_com(&group.mask);
      return E_UNEXPECTED;
    }
    HRESULT result = acquire_composite_bitmap(renderer, group.parent, &group.bitmap);
    if (SUCCEEDED(result)) result = renderer->d2d_context->Flush();
    if (SUCCEEDED(result)) result = group.bitmap->CopyFromBitmap(nullptr, group.parent, nullptr);
    if (FAILED(result)) {
      retire_composite_bitmap(renderer, &group.bitmap);
      release_com(&group.mask);
      return result;
    }
    renderer->d2d_context->SetTarget(group.bitmap);
  } else {
    auto layer = D2D1::LayerParameters1(group.bounds, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), opacity, mask);
    renderer->d2d_context->PushLayer(&layer, nullptr);
  }
  renderer->composite_layers.push_back(group);
  return S_OK;
}

// A layer opacity brush fades only its content, preserving the translucent backdrop.
extern "C" int32_t wox_renderer_begin_edge_fade(WoxRenderer *renderer, float x, float y, float width, float height, float top, float bottom, int32_t backdrop) {
  if (renderer == nullptr || !renderer->frame_open || height <= 0) return E_INVALIDARG;
  D2D1_GRADIENT_STOP stops[] = {
      {0, D2D1::ColorF(1, 1, 1, top > 0 ? 0.0f : 1.0f)},
      {top / height, D2D1::ColorF(1, 1, 1, 1)},
      {1 - bottom / height, D2D1::ColorF(1, 1, 1, 1)},
      {1, D2D1::ColorF(1, 1, 1, bottom > 0 ? 0.0f : 1.0f)}};
  ID2D1GradientStopCollection *collection = nullptr;
  ID2D1LinearGradientBrush *mask = nullptr;
  HRESULT result = renderer->d2d_context->CreateGradientStopCollection(stops, 4, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &collection);
  if (SUCCEEDED(result)) {
    const auto gradient = D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(x, y + height));
    result = renderer->d2d_context->CreateLinearGradientBrush(gradient, collection, &mask);
  }
  if (SUCCEEDED(result)) {
    result = begin_composite(renderer, x, y, width, height, 1, mask, backdrop != 0);
  }
  if (mask != nullptr) mask->Release();
  if (collection != nullptr) collection->Release();
  return result;
}

// Uniform alpha applies to the completed layer, preserving opaque overlap inside it.
extern "C" int32_t wox_renderer_begin_opacity(WoxRenderer *renderer, float x, float y, float width, float height, float opacity, int32_t backdrop) {
  if (renderer == nullptr || !renderer->frame_open) return E_UNEXPECTED;
  return begin_composite(renderer, x, y, width, height, opacity, nullptr, backdrop != 0);
}

// Opacity and edge fades share a layer stack. Clear the inner clip before popping;
// Go restores the enclosing clip after the layer boundary.
extern "C" int32_t wox_renderer_end_edge_fade(WoxRenderer *renderer) {
  if (renderer == nullptr || !renderer->frame_open || renderer->composite_layers.empty()) return E_UNEXPECTED;
  wox_renderer_clear_clip(renderer);
  CompositeLayer group = renderer->composite_layers.back();
  renderer->composite_layers.pop_back();
  HRESULT result = S_OK;
  if (group.bitmap != nullptr) {
    result = renderer->d2d_context->Flush();
    D2D1_MATRIX_3X2_F transform;
    renderer->d2d_context->GetTransform(&transform);
    ID2D1Bitmap1 *before = nullptr, *mask = nullptr;
    ID2D1Effect *inside = nullptr, *outside = nullptr, *combined = nullptr;
    if (SUCCEEDED(result)) result = acquire_composite_bitmap(renderer, group.parent, &before);
    if (SUCCEEDED(result)) result = before->CopyFromBitmap(nullptr, group.parent, nullptr);
    if (SUCCEEDED(result)) result = acquire_composite_bitmap(renderer, group.parent, &mask);
    if (SUCCEEDED(result)) result = renderer->d2d_context->CreateEffect(CLSID_D2D1Composite, &inside);
    if (SUCCEEDED(result)) result = renderer->d2d_context->CreateEffect(CLSID_D2D1Composite, &outside);
    if (SUCCEEDED(result)) result = renderer->d2d_context->CreateEffect(CLSID_D2D1Composite, &combined);
    if (SUCCEEDED(result)) {
      renderer->d2d_context->SetTarget(mask);
      renderer->d2d_context->Clear(nullptr);
      renderer->d2d_context->SetTransform(group.transform);
      if (group.mask != nullptr) {
        group.mask->SetOpacity(group.opacity);
        renderer->d2d_context->FillRectangle(group.bounds, group.mask);
      } else {
        renderer->brush->SetColor(D2D1::ColorF(1, 1, 1, group.opacity));
        renderer->d2d_context->FillRectangle(group.bounds, renderer->brush);
      }
      result = renderer->d2d_context->Flush();
    }
    renderer->d2d_context->SetTarget(group.parent);
    if (SUCCEEDED(result)) {
      // Interpolate all premultiplied channels: after*mask + before*(1-mask).
      // D2D layer.opacity scales source alpha under COPY; it does not provide this interpolation.
      inside->SetInput(0, group.bitmap);
      inside->SetInput(1, mask);
      inside->SetValue(D2D1_COMPOSITE_PROP_MODE, D2D1_COMPOSITE_MODE_DESTINATION_IN);
      outside->SetInput(0, before);
      outside->SetInput(1, mask);
      outside->SetValue(D2D1_COMPOSITE_PROP_MODE, D2D1_COMPOSITE_MODE_DESTINATION_OUT);
      combined->SetInputEffect(0, outside);
      combined->SetInputEffect(1, inside);
      combined->SetValue(D2D1_COMPOSITE_PROP_MODE, D2D1_COMPOSITE_MODE_PLUS);
      renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
      renderer->d2d_context->DrawImage(combined, nullptr, nullptr, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
    }
    renderer->d2d_context->SetTransform(transform);
    release_com(&combined);
    release_com(&outside);
    release_com(&inside);
    retire_composite_bitmap(renderer, &mask);
    retire_composite_bitmap(renderer, &before);
    retire_composite_bitmap(renderer, &group.bitmap);
  } else {
    renderer->d2d_context->PopLayer();
  }
  release_com(&group.mask);
  return result;
}

// wox_renderer_measure_text_utf8 measures one line from an explicit-length UTF-8 buffer.
extern "C" int32_t wox_renderer_measure_text_utf8(WoxRenderer *renderer, const char *text, int32_t text_len, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float *width, float *height, float *baseline) {
  if (renderer == nullptr || text == nullptr || width == nullptr || height == nullptr || baseline == nullptr) {
    return E_INVALIDARG;
  }
  *width = 0.0f;
  *height = 0.0f;
  *baseline = 0.0f;
  const std::wstring wide_text = utf8_to_wide_len(text, text_len);
  if (wide_text.empty()) {
    return S_OK;
  }

  IDWriteTextLayout *layout = nullptr;
  HRESULT result = create_text_layout(renderer, wide_text, font_size, font_weight, font_family, italic, 1000000.0f, 1000000.0f, &layout);
  if (FAILED(result)) {
    return result;
  }

  DWRITE_TEXT_METRICS metrics = {};
  result = layout->GetMetrics(&metrics);
  if (SUCCEEDED(result)) {
    *width = metrics.widthIncludingTrailingWhitespace;
    *height = metrics.height;
    // Single-line text, the common case, is answered by one call into a stack buffer.
    DWRITE_LINE_METRICS stack_lines[4];
    UINT32 line_count = 0;
    const HRESULT line_result = layout->GetLineMetrics(stack_lines, 4, &line_count);
    if (SUCCEEDED(line_result)) {
      if (line_count > 0) {
        *baseline = stack_lines[0].baseline;
      }
    } else if (line_result == E_NOT_SUFFICIENT_BUFFER && line_count > 0) {
      std::vector<DWRITE_LINE_METRICS> lines(line_count);
      result = layout->GetLineMetrics(lines.data(), line_count, &line_count);
      if (SUCCEEDED(result)) {
        *baseline = lines[0].baseline;
      }
    }
  }
  layout->Release();
  return result;
}

extern "C" int32_t wox_renderer_measure_text(WoxRenderer *renderer, const char *text, float font_size, uint8_t font_weight, uint8_t font_family, uint8_t italic, float *width, float *height, float *baseline) {
  if (text == nullptr) {
    return E_INVALIDARG;
  }
  return wox_renderer_measure_text_utf8(renderer, text, static_cast<int32_t>(std::strlen(text)), font_size, font_weight, font_family, italic, width, height, baseline);
}

// wox_renderer_measure_default_text_for_test exercises the default UI font path without a window.
extern "C" int32_t wox_renderer_measure_default_text_for_test(const char *text, float font_size, uint8_t font_weight, float *width, float *height, float *baseline) {
  if (text == nullptr || width == nullptr || height == nullptr || baseline == nullptr) {
    return E_INVALIDARG;
  }
  WoxRenderer renderer;
  HRESULT result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&renderer.dwrite_factory));
  if (FAILED(result)) {
    return result;
  }
  renderer.font_family = L"Segoe UI";
  renderer.uses_default_font_family = true;
  result = wox_renderer_measure_text(&renderer, text, font_size, font_weight, 0, 0, width, height, baseline);
  clear_text_caches(&renderer);
  release_com(&renderer.dwrite_factory);
  return result;
}

extern "C" int32_t wox_renderer_end_frame(WoxRenderer *renderer) {
  if (renderer == nullptr || !renderer->frame_open) {
    return E_UNEXPECTED;
  }

  wox_renderer_clear_clip(renderer);
  // Encoding can fail inside a layer; unwind it before ending the frame.
  while (!renderer->composite_layers.empty()) wox_renderer_end_edge_fade(renderer);
  if (renderer->damage_clip_active) {
    renderer->d2d_context->PopAxisAlignedClip();
    renderer->damage_clip_active = false;
  }
  HRESULT result = renderer->d2d_context->EndDraw();
  if (SUCCEEDED(result) && renderer->overlay_target_bitmap != nullptr && !renderer->overlay_active) {
    renderer->d2d_context->SetTarget(renderer->overlay_target_bitmap);
    renderer->d2d_context->BeginDraw();
    const D2D1_COLOR_F transparent = D2D1::ColorF(0, 0.0f);
    renderer->d2d_context->Clear(&transparent);
    result = renderer->d2d_context->EndDraw();
  }
  release_retired_image_bitmaps(renderer);
  release_retired_text_layouts(renderer);
  finish_composite_bitmaps(renderer, false);
  renderer->last_end_draw_result = result;
  renderer->frame_open = false;
  if (renderer->simulate_device_removed) {
    renderer->simulate_device_removed = false;
    result = DXGI_ERROR_DEVICE_REMOVED;
  }
  if (FAILED(result)) {
    return result;
  }
  if (renderer->test_offscreen) return S_OK;
  DXGI_PRESENT_PARAMETERS parameters = {};
  if (renderer->present_dirty) {
    parameters.DirtyRectsCount = 1;
    parameters.pDirtyRects = &renderer->present_dirty_rect;
  }
  // DirectComposition flip-model swap chains are composited by DWM on its own vsync, so a sync
  // interval of 1 only blocks the UI thread. Animations are already paced by DwmFlush in
  // runWindowsAnimationVsync, which keeps the interval-0 present tear-free.
  result = renderer->swap_chain->Present1(0, 0, &parameters);
  renderer->last_present_result = result;
  if (FAILED(result)) {
    return result;
  }
  if (renderer->overlay_swap_chain != nullptr) {
    result = renderer->overlay_swap_chain->Present1(0, 0, &parameters);
    renderer->last_present_result = result;
    return result;
  }
  return S_OK;
}

extern "C" int64_t wox_renderer_resident_bytes(WoxRenderer *renderer) {
  if (renderer == nullptr) {
    return 0;
  }
  uint64_t large_bytes = 0;
  for (const CachedImageBitmap &entry : renderer->cached_large_image_bitmaps) {
    large_bytes += entry.byte_size;
  }
  const auto caret_size = renderer->caret_backdrop == nullptr ? D2D1::SizeU(0, 0) : renderer->caret_backdrop->GetPixelSize();
  return static_cast<int64_t>(renderer->cached_image_bitmap_bytes + large_bytes + renderer->composite_bitmap_bytes + static_cast<uint64_t>(caret_size.width) * caret_size.height * 4);
}

extern "C" int32_t wox_renderer_simulate_device_removed(WoxRenderer *renderer) {
  if (renderer == nullptr) {
    return E_INVALIDARG;
  }
  // Automation injects the HRESULT at EndDraw so the normal Go recovery and retry path remains intact.
  renderer->simulate_device_removed = true;
  return S_OK;
}

extern "C" void wox_renderer_destroy(WoxRenderer *renderer) {
  destroy_renderer(renderer);
}

// The HWND region does not replace clipping the DirectComposition visual tree (including embedded overlays).
extern "C" int32_t wox_renderer_set_corner_radius(WoxRenderer *renderer, float physical_radius) {
 if (renderer == nullptr || renderer->composition_root == nullptr) return E_INVALIDARG;
 HRESULT result = S_OK;
 if (physical_radius < 0) {
  result = renderer->composition_root->SetClip(static_cast<IDCompositionClip *>(nullptr));
 } else {
  if (renderer->window_clip == nullptr) result = renderer->composition_device->CreateRectangleClip(&renderer->window_clip);
  if (FAILED(result)) return result;
  float radius = std::min(physical_radius, std::min(renderer->width, renderer->height) * 0.5f);
  auto clip = renderer->window_clip;
  result = clip->SetLeft(0.0f);
  if (SUCCEEDED(result)) result = clip->SetTop(0.0f);
  if (SUCCEEDED(result)) result = clip->SetRight(static_cast<float>(renderer->width));
  if (SUCCEEDED(result)) result = clip->SetBottom(static_cast<float>(renderer->height));
  if (SUCCEEDED(result)) result = clip->SetTopLeftRadiusX(radius);
  if (SUCCEEDED(result)) result = clip->SetTopLeftRadiusY(radius);
  if (SUCCEEDED(result)) result = clip->SetTopRightRadiusX(radius);
  if (SUCCEEDED(result)) result = clip->SetTopRightRadiusY(radius);
  if (SUCCEEDED(result)) result = clip->SetBottomLeftRadiusX(radius);
  if (SUCCEEDED(result)) result = clip->SetBottomLeftRadiusY(radius);
  if (SUCCEEDED(result)) result = clip->SetBottomRightRadiusX(radius);
  if (SUCCEEDED(result)) result = clip->SetBottomRightRadiusY(radius);
  if (SUCCEEDED(result)) result = renderer->composition_root->SetClip(clip);
 }
 if (SUCCEEDED(result)) result = renderer->composition_device->Commit();
 return result;
}

// ---------------------------------------------------------------------------------------------
// Liquid glass: the launcher background refracts the live desktop behind the window.
//
// Backdrop. The window is excluded from capture (WDA_EXCLUDEFROMCAPTURE), so Desktop
// Duplication on the renderer's own device sees exactly what lies behind it. A GPU copy of the
// output is kept current from the frame's dirty and move rectangles; nothing reaches the CPU.
// Everything runs on the window thread: a 16ms timer (only while the glass is visible) polls
// with a zero timeout, which returns immediately when nothing changed, and only a change under
// the glass invalidates the window.
//
// Optics. Per window size the CPU traces a vertical view ray through a convex squircle bevel
// (Snell's law, n = 1.50) onto the backplane and stores the lateral offset in a half-float
// displacement map; red and blue use their own refractive index for dispersion. A lighting map
// holds two Blinn-Phong highlights and a Schlick Fresnel rim from the same surface normals.
// Both maps are cached, so a frame only runs built-in Direct2D effects on the GPU: frost blur,
// saturation, three displacement passes (one per colour channel) recombined additively, the
// exact squircle silhouette as a layer mask, then tint and lighting.
// ---------------------------------------------------------------------------------------------

namespace liquid_glass {

constexpr UINT_PTR kTimerId = 0x574C47;  // keep in sync with liquidGlassTimerID in window_windows.go
constexpr UINT kPollIntervalMs = 16;
constexpr float kIorGreen = 1.50f;
// Real crown glass disperses by about +-0.01; Liquid Glass exaggerates the fringe for effect.
constexpr float kIorRed = 1.47f;
constexpr float kIorBlue = 1.54f;
// Wide rim: on the bare query bar (half-height ~35px) the whole pill becomes one lens.
constexpr float kBezel = 44.0f;          // logical px of the curved rim
constexpr float kMagnify = 0.035f;       // dome magnification across the whole glass
// Key light direction in screen space (y grows downward): from above, slightly to the left.
constexpr float kKeyLight[2] = {-0.35f, -0.94f};
constexpr float kDomeHeight = 0.9f;      // rim height relative to the bezel width
constexpr float kBaseThickness = 0.5f;   // flat slab under the rim, relative to the bezel width
constexpr DWORD kExcludeFromCapture = 0x00000011;  // WDA_EXCLUDEFROMCAPTURE (Windows 10 2004+)

struct Maps {
  ID2D1Bitmap1 *displacement = nullptr;
  ID2D1Bitmap1 *lighting = nullptr;
  int32_t glass_width = 0, glass_height = 0, margin = 0;
  float radius = -1.0f, bezel = -1.0f;
  float max_offset = 1.0f;            // displacement encoded as [-max_offset, max_offset]
  float ratio_red = 1.0f, ratio_blue = 1.0f;
};

// Slice9 stretches a square optics template to any glass size on the GPU. Rim optics depend
// only on the distance to the nearest edge or corner, so corners are copied, the one-pixel
// centre row and column are stretched along the edges, and nearest-neighbour sampling keeps the
// traced values exact.
struct Slice9 {
  ID2D1Effect *crop[9] = {};
  ID2D1Effect *place[9] = {};
  ID2D1Effect *composite = nullptr;
  ID2D1Image *source = nullptr;   // not owned
  int32_t extent = -1, width = -1, height = -1;
};

}  // namespace liquid_glass

struct LiquidGlass {
  // Desktop backdrop.
  IDXGIOutputDuplication *duplication = nullptr;
  ID3D11Texture2D *desktop_copy = nullptr;
  ID2D1Bitmap1 *desktop_bitmap = nullptr;
  HMONITOR monitor = nullptr;
  RECT output_rect = {};              // desktop coordinates of the duplicated output
  bool has_frame = false;
  bool affinity_set = false;
  bool unavailable = false;           // permanent: OS too old or capture exclusion refused
  ULONGLONG retry_after = 0;          // transient failures (secure desktop, mode change)
  bool timer_running = false;
  bool test_mode = false;
  POINT test_client_origin = {};
  // Glass region in output coordinates, including the refraction margin, for poll filtering.
  RECT watched = {};
  POINT client_origin = {};           // client (0,0) in output coordinates
  // Cached optics: a square template stretched by nine-slice graphs for large glass, or an
  // exact map for glass too small to slice; plus the main effect graph.
  liquid_glass::Maps template_maps;
  liquid_glass::Maps exact_maps;
  liquid_glass::Slice9 displacement_slices;
  liquid_glass::Slice9 lighting_slices;
  ID2D1Effect *crop = nullptr, *translate = nullptr, *border = nullptr, *blur = nullptr, *saturation = nullptr;
  ID2D1Effect *displace[3] = {};
  ID2D1Effect *channel[3] = {};
  ID2D1Effect *composite = nullptr;
  // Fused multi-body glass (see liquid_glass_field_windows.h); shares the backdrop head above.
  ID2D1Effect *field = nullptr;
  bool field_registered = false;
  bool field_failed = false;
  int32_t field_margin = 0;
};

namespace liquid_glass {

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

inline float rounded_rect_sdf(float px, float py, float bx, float by, float r) {
  const float qx = std::fabs(px) - bx + r, qy = std::fabs(py) - by + r;
  const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
  return std::min(std::max(qx, qy), 0.0f) + std::sqrt(ox * ox + oy * oy) - r;
}

// Height and slope of the convex squircle rim at x in [0,1] (0 = outer edge, 1 = top of the
// rim), both in units of the bezel width.
inline void rim_profile(float x, float *height, float *slope) {
  x = clampf(x, 0.002f, 1.0f);
  const float s = 1.0f - x;
  const float s4 = s * s * s * s;
  const float inner = std::max(1.0f - s4, 1e-6f);
  *height = kDomeHeight * std::pow(inner, 0.25f);
  *slope = kDomeHeight * s * s * s * std::pow(inner, -0.75f);
}

// Lateral travel, in bezel widths, of a vertical view ray refracted by the rim at x and carried
// through the glass down to the backplane.
inline float refraction_offset(float x, float ior) {
  float height = 0.0f, slope = 0.0f;
  rim_profile(x, &height, &slope);
  const float theta = std::atan(slope);
  const float theta_t = std::asin(std::sin(theta) / ior);
  return (height + kBaseThickness) * std::tan(theta - theta_t);
}

inline uint16_t to_half(float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  const uint32_t sign = (bits >> 16) & 0x8000u;
  const int32_t exponent = static_cast<int32_t>((bits >> 23) & 0xffu) - 127 + 15;
  const uint32_t mantissa = bits & 0x7fffffu;
  if (exponent <= 0) return static_cast<uint16_t>(sign);
  if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7c00u);
  return static_cast<uint16_t>(sign | ((static_cast<uint32_t>(exponent) << 10) + ((mantissa + 0x1000u) >> 13)));
}

// build_maps traces the optics for one glass size.
//
// Displacement: inside the rim band a vertical view ray is refracted by the convex bevel and
// carried to the backplane (Snell). The dome's gentle magnification across the whole surface is
// applied by the backdrop transform instead, which keeps these maps independent of glass size.
//
// Lighting is premultiplied (c, a): a darkens what lies beneath and c adds light, so one bitmap
// expresses both transmission loss and reflection. Light lost to Fresnel reflection dims the
// refracted backdrop at steep angles; that reflected light carries a sky-like environment
// (bright for normals facing up, dark facing down) instead of a uniform white rim; two sharp
// Blinn-Phong glints give the crisp highlights of polished glass rather than a broad plastic
// sheen. The flat interior gets no lighting at all.
HRESULT build_maps(ID2D1DeviceContext *context, Maps *maps, int32_t glass_width, int32_t glass_height, float radius, float bezel, int32_t margin) {
  release_com(&maps->displacement);
  release_com(&maps->lighting);
  const int32_t width = glass_width + 2 * margin, height = glass_height + 2 * margin;
  const float half_x = glass_width * 0.5f, half_y = glass_height * 0.5f;
  const float r = std::min(radius, std::min(half_x, half_y));
  bezel = std::max(1.0f, std::min(bezel, std::min(half_x, half_y)));
  const float max_offset = std::max(1.0f, refraction_offset(0.002f, kIorBlue) * bezel);
  // Dispersion is applied by scaling one map per channel; the ratio is taken mid-rim, where
  // the fringe is most visible.
  const float reference = refraction_offset(0.12f, kIorGreen);
  maps->ratio_red = refraction_offset(0.12f, kIorRed) / reference;
  maps->ratio_blue = refraction_offset(0.12f, kIorBlue) / reference;

  std::vector<uint16_t> displacement(static_cast<size_t>(width) * height * 4);
  std::vector<uint8_t> lighting(static_cast<size_t>(width) * height * 4, 0);
  const uint16_t neutral = to_half(0.5f), one = to_half(1.0f);
  for (size_t i = 0; i < displacement.size(); i += 4) {
    displacement[i] = neutral;
    displacement[i + 1] = neutral;
    displacement[i + 2] = neutral;
    displacement[i + 3] = one;
  }
  const auto normalize3 = [](float v[3]) {
    const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    v[0] /= n;
    v[1] /= n;
    v[2] /= n;
  };
  const float center_x = margin + half_x, center_y = margin + half_y;
  const float e = 0.5f;
  for (int32_t py = 0; py < height; ++py) {
    for (int32_t px = 0; px < width; ++px) {
      const float x = px + 0.5f - center_x, y = py + 0.5f - center_y;
      const float sdf = rounded_rect_sdf(x, y, half_x, half_y, r);
      if (sdf >= 0.0f) continue;
      const size_t index = (static_cast<size_t>(py) * width + px) * 4;
      float vx = 0.0f, vy = 0.0f;
      const float inward = -sdf;
      if (inward < bezel) {
        float gx = rounded_rect_sdf(x + e, y, half_x, half_y, r) - rounded_rect_sdf(x - e, y, half_x, half_y, r);
        float gy = rounded_rect_sdf(x, y + e, half_x, half_y, r) - rounded_rect_sdf(x, y - e, half_x, half_y, r);
        const float g = std::sqrt(gx * gx + gy * gy);
        if (g > 1e-6f) {
          const float dx = -gx / g, dy = -gy / g;
          const float rim = inward / bezel;
          // The ray bends toward the inward normal, so each rim pixel shows the backdrop further
          // inside: the compressed, lensed band characteristic of thick glass.
          const float offset = refraction_offset(rim, kIorGreen) * bezel;
          vx += dx * offset;
          vy += dy * offset;
          float rim_height = 0.0f, slope = 0.0f;
          rim_profile(rim, &rim_height, &slope);
          float n[3] = {-slope * dx, -slope * dy, 1.0f};
          normalize3(n);
          const float cos_view = clampf(n[2], 0.0f, 1.0f);
          const float fresnel = 0.04f + 0.96f * std::pow(1.0f - cos_view, 5.0f);
          // Environment seen in the reflection: brighter for normals facing up the screen.
          const float environment = 0.25f + 0.55f * clampf(0.5f - 0.5f * n[1] / std::max(1e-3f, std::sqrt(n[0] * n[0] + n[1] * n[1])), 0.0f, 1.0f);
          // Rim glint: light grazing the bevel catches as a thin arc along the edge that faces it,
          // strongest where the bevel is steepest (the outer rim) and fading around the sides; a
          // weaker counter-arc lights the opposite edge, as on polished glass.
          const float facing_key = -dx * kKeyLight[0] - dy * kKeyLight[1];
          const float steep = std::pow(1.0f - cos_view, 4.0f);
          const float glint = (0.85f * std::pow(std::max(0.0f, facing_key), 2.5f) + 0.3f * std::pow(std::max(0.0f, -facing_key), 3.0f)) * steep;
          const float reflected = fresnel * 0.55f;
          const float add = clampf(reflected * environment + glint, 0.0f, 1.0f);
          const float alpha = clampf(reflected + glint, 0.0f, 1.0f);
          const uint8_t c = static_cast<uint8_t>(std::lround(std::min(add, alpha) * 255.0f));
          lighting[index] = lighting[index + 1] = lighting[index + 2] = c;
          lighting[index + 3] = static_cast<uint8_t>(std::lround(alpha * 255.0f));
        }
      }
      displacement[index] = to_half(0.5f + 0.5f * vx / max_offset);
      displacement[index + 1] = to_half(0.5f + 0.5f * vy / max_offset);
    }
  }
  const D2D1_BITMAP_PROPERTIES1 float_props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED));
  HRESULT result = context->CreateBitmap(D2D1::SizeU(width, height), displacement.data(), width * 8, &float_props, &maps->displacement);
  const D2D1_BITMAP_PROPERTIES1 light_props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  if (SUCCEEDED(result)) result = context->CreateBitmap(D2D1::SizeU(width, height), lighting.data(), width * 4, &light_props, &maps->lighting);
  if (FAILED(result)) {
    release_com(&maps->displacement);
    release_com(&maps->lighting);
    return result;
  }
  maps->glass_width = glass_width;
  maps->glass_height = glass_height;
  maps->margin = margin;
  maps->radius = radius;
  maps->bezel = bezel;
  maps->max_offset = max_offset;
  return S_OK;
}

HRESULT ensure_effects(ID2D1DeviceContext *context, LiquidGlass *glass) {
  if (glass->composite != nullptr) return S_OK;
  HRESULT result = context->CreateEffect(CLSID_D2D1Crop, &glass->crop);
  if (SUCCEEDED(result)) result = context->CreateEffect(CLSID_D2D12DAffineTransform, &glass->translate);
  if (SUCCEEDED(result)) result = context->CreateEffect(CLSID_D2D1Border, &glass->border);
  if (SUCCEEDED(result)) result = context->CreateEffect(CLSID_D2D1GaussianBlur, &glass->blur);
  if (SUCCEEDED(result)) result = context->CreateEffect(CLSID_D2D1Saturation, &glass->saturation);
  for (int c = 0; c < 3 && SUCCEEDED(result); ++c) {
    result = context->CreateEffect(CLSID_D2D1DisplacementMap, &glass->displace[c]);
    if (SUCCEEDED(result)) result = context->CreateEffect(CLSID_D2D1ColorMatrix, &glass->channel[c]);
  }
  if (SUCCEEDED(result)) result = context->CreateEffect(CLSID_D2D1Composite, &glass->composite);
  if (FAILED(result)) return result;
  glass->translate->SetInputEffect(0, glass->crop);
  glass->border->SetInputEffect(0, glass->translate);
  glass->border->SetValue(D2D1_BORDER_PROP_EDGE_MODE_X, D2D1_BORDER_EDGE_MODE_CLAMP);
  glass->border->SetValue(D2D1_BORDER_PROP_EDGE_MODE_Y, D2D1_BORDER_EDGE_MODE_CLAMP);
  glass->blur->SetInputEffect(0, glass->border);
  glass->blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
  // MinGW's d2d1effects.h omits these enumerators; the values are fixed by the Direct2D ABI.
  glass->blur->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, static_cast<UINT32>(1));  // BALANCED
  glass->saturation->SetInputEffect(0, glass->blur);
  glass->composite->SetInputCount(3);
  glass->composite->SetValue(D2D1_COMPOSITE_PROP_MODE, D2D1_COMPOSITE_MODE_PLUS);
  for (int c = 0; c < 3; ++c) {
    glass->displace[c]->SetInputEffect(0, glass->saturation);
    glass->displace[c]->SetValue(D2D1_DISPLACEMENTMAP_PROP_X_CHANNEL_SELECT, D2D1_CHANNEL_SELECTOR_R);
    glass->displace[c]->SetValue(D2D1_DISPLACEMENTMAP_PROP_Y_CHANNEL_SELECT, D2D1_CHANNEL_SELECTOR_G);
    // Sample the half-float map at full precision instead of the default 8 bits per channel.
    glass->displace[c]->SetValue(D2D1_PROPERTY_PRECISION, D2D1_BUFFER_PRECISION_16BPC_FLOAT);
    glass->channel[c]->SetInputEffect(0, glass->displace[c]);
    glass->composite->SetInputEffect(c, glass->channel[c]);
  }
  return S_OK;
}

HRESULT ensure_slices(ID2D1DeviceContext *context, Slice9 *slices) {
  if (slices->composite != nullptr) return S_OK;
  HRESULT result = context->CreateEffect(CLSID_D2D1Composite, &slices->composite);
  if (SUCCEEDED(result)) {
    slices->composite->SetInputCount(9);
    slices->composite->SetValue(D2D1_PROPERTY_PRECISION, D2D1_BUFFER_PRECISION_16BPC_FLOAT);
  }
  for (int i = 0; i < 9 && SUCCEEDED(result); ++i) {
    result = context->CreateEffect(CLSID_D2D1Crop, &slices->crop[i]);
    if (SUCCEEDED(result)) result = context->CreateEffect(CLSID_D2D12DAffineTransform, &slices->place[i]);
    if (FAILED(result)) break;
    slices->crop[i]->SetValue(D2D1_PROPERTY_PRECISION, D2D1_BUFFER_PRECISION_16BPC_FLOAT);
    slices->place[i]->SetValue(D2D1_PROPERTY_PRECISION, D2D1_BUFFER_PRECISION_16BPC_FLOAT);
    slices->place[i]->SetValue(D2D1_2DAFFINETRANSFORM_PROP_INTERPOLATION_MODE, D2D1_2DAFFINETRANSFORM_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    slices->place[i]->SetValue(D2D1_2DAFFINETRANSFORM_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    slices->place[i]->SetInputEffect(0, slices->crop[i]);
    slices->composite->SetInputEffect(i, slices->place[i]);
  }
  return result;
}

void release_slices(Slice9 *slices) {
  for (int i = 0; i < 9; ++i) {
    release_com(&slices->crop[i]);
    release_com(&slices->place[i]);
  }
  release_com(&slices->composite);
  slices->source = nullptr;
  slices->extent = slices->width = slices->height = -1;
}

// configure_slices maps a (2*extent+1)-square template onto a width x height image.
void configure_slices(Slice9 *slices, ID2D1Image *source, int32_t extent, int32_t width, int32_t height) {
  if (slices->source == source && slices->extent == extent && slices->width == width && slices->height == height) return;
  const float src[4] = {0.0f, static_cast<float>(extent), static_cast<float>(extent + 1), static_cast<float>(2 * extent + 1)};
  const float dst_x[4] = {0.0f, static_cast<float>(extent), static_cast<float>(width - extent), static_cast<float>(width)};
  const float dst_y[4] = {0.0f, static_cast<float>(extent), static_cast<float>(height - extent), static_cast<float>(height)};
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) {
      const int i = row * 3 + col;
      slices->crop[i]->SetInput(0, source);
      slices->crop[i]->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(src[col], src[row], src[col + 1], src[row + 1]));
      const float sx = (dst_x[col + 1] - dst_x[col]) / (src[col + 1] - src[col]);
      const float sy = (dst_y[row + 1] - dst_y[row]) / (src[row + 1] - src[row]);
      const D2D1_MATRIX_3X2_F place = D2D1::Matrix3x2F::Translation(-src[col], -src[row]) * D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(dst_x[col], dst_y[row]);
      slices->place[i]->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, place);
    }
  }
  slices->source = source;
  slices->extent = extent;
  slices->width = width;
  slices->height = height;
}

void release_backdrop(WoxRenderer *renderer, LiquidGlass *glass) {
  if (glass->timer_running && renderer->hwnd != nullptr) KillTimer(renderer->hwnd, kTimerId);
  glass->timer_running = false;
  release_com(&glass->duplication);
  release_com(&glass->desktop_bitmap);
  release_com(&glass->desktop_copy);
  glass->has_frame = false;
  glass->monitor = nullptr;
}

bool os_supports_capture_exclusion() {
  using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOW *);
  const auto rtl_get_version = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
  OSVERSIONINFOW info = {};
  info.dwOSVersionInfoSize = sizeof(info);
  // Older builds treat WDA_EXCLUDEFROMCAPTURE as WDA_MONITOR, which would capture a black hole.
  return rtl_get_version != nullptr && rtl_get_version(&info) == 0 && info.dwBuildNumber >= 19041;
}

// open_duplication starts duplicating the output under `monitor` on the renderer's adapter and
// seeds the GPU copy with one complete frame.
bool open_duplication(WoxRenderer *renderer, LiquidGlass *glass, HMONITOR monitor) {
  IDXGIDevice *dxgi = nullptr;
  IDXGIAdapter *adapter = nullptr;
  IDXGIOutput1 *output1 = nullptr;
  DXGI_OUTPUT_DESC output_desc = {};
  if (SUCCEEDED(renderer->device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter))) {
    IDXGIOutput *output = nullptr;
    for (UINT i = 0; output1 == nullptr && SUCCEEDED(adapter->EnumOutputs(i, &output)); ++i) {
      if (SUCCEEDED(output->GetDesc(&output_desc)) && output_desc.Monitor == monitor) {
        output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void **>(&output1));
      }
      release_com(&output);
    }
  }
  release_com(&adapter);
  release_com(&dxgi);
  // A monitor driven by another adapter cannot share textures with this device; skip glass there.
  bool ok = output1 != nullptr && SUCCEEDED(output1->DuplicateOutput(renderer->device, &glass->duplication));
  release_com(&output1);
  DXGI_OUTDUPL_DESC dupl = {};
  if (ok) {
    glass->duplication->GetDesc(&dupl);
    ok = dupl.Rotation == DXGI_MODE_ROTATION_IDENTITY || dupl.Rotation == DXGI_MODE_ROTATION_UNSPECIFIED;
  }
  if (ok) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = dupl.ModeDesc.Width;
    desc.Height = dupl.ModeDesc.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ok = SUCCEEDED(renderer->device->CreateTexture2D(&desc, nullptr, &glass->desktop_copy));
  }
  if (ok) {
    IDXGISurface *surface = nullptr;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    ok = SUCCEEDED(glass->desktop_copy->QueryInterface(__uuidof(IDXGISurface), reinterpret_cast<void **>(&surface))) &&
         SUCCEEDED(renderer->d2d_context->CreateBitmapFromDxgiSurface(surface, &props, &glass->desktop_bitmap));
    release_com(&surface);
  }
  if (ok) {
    // The first frame after DuplicateOutput always carries the complete desktop image.
    DXGI_OUTDUPL_FRAME_INFO info = {};
    IDXGIResource *resource = nullptr;
    if (SUCCEEDED(glass->duplication->AcquireNextFrame(200, &info, &resource))) {
      ID3D11Texture2D *frame = nullptr;
      ID3D11DeviceContext *context = nullptr;
      renderer->device->GetImmediateContext(&context);
      if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&frame)))) {
        context->CopyResource(glass->desktop_copy, frame);
        glass->has_frame = true;
      }
      release_com(&frame);
      release_com(&context);
      release_com(&resource);
      glass->duplication->ReleaseFrame();
    }
    ok = glass->has_frame;
  }
  if (!ok) {
    release_backdrop(renderer, glass);
    glass->retry_after = GetTickCount64() + 1000;
    return false;
  }
  glass->monitor = monitor;
  glass->output_rect = output_desc.DesktopCoordinates;
  return true;
}

// ensure_backdrop makes the desktop copy current for a glass at client rect (x, y, w, h) plus
// margin, all in physical pixels, and records where that region sits on the output.
bool ensure_backdrop(WoxRenderer *renderer, LiquidGlass *glass, int32_t x, int32_t y, int32_t w, int32_t h, int32_t margin) {
  if (glass->test_mode) {
    glass->client_origin = glass->test_client_origin;
    return glass->desktop_bitmap != nullptr;
  }
  if (glass->unavailable || renderer->hwnd == nullptr) return false;
  POINT origin = {0, 0};
  if (!ClientToScreen(renderer->hwnd, &origin)) return false;
  const POINT center = {origin.x + x + w / 2, origin.y + y + h / 2};
  const HMONITOR monitor = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
  if (glass->duplication != nullptr && glass->monitor != monitor) release_backdrop(renderer, glass);
  if (glass->duplication == nullptr) {
    if (GetTickCount64() < glass->retry_after) return false;
    if (!glass->affinity_set) {
      if (!os_supports_capture_exclusion() || !SetWindowDisplayAffinity(renderer->hwnd, kExcludeFromCapture)) {
        glass->unavailable = true;
        return false;
      }
      glass->affinity_set = true;
    }
    if (!open_duplication(renderer, glass, monitor)) return false;
  }
  if (!glass->timer_running) {
    glass->timer_running = SetTimer(renderer->hwnd, kTimerId, kPollIntervalMs, nullptr) != 0;
  }
  glass->client_origin = {origin.x - glass->output_rect.left, origin.y - glass->output_rect.top};
  glass->watched = {glass->client_origin.x + x - margin, glass->client_origin.y + y - margin,
                    glass->client_origin.x + x + w + margin, glass->client_origin.y + y + h + margin};
  return glass->has_frame;
}

}  // namespace liquid_glass

static void destroy_liquid_glass(WoxRenderer *renderer) {
  LiquidGlass *glass = renderer->glass;
  if (glass == nullptr) return;
  liquid_glass::release_backdrop(renderer, glass);
  release_com(&glass->template_maps.displacement);
  release_com(&glass->template_maps.lighting);
  release_com(&glass->exact_maps.displacement);
  release_com(&glass->exact_maps.lighting);
  liquid_glass::release_slices(&glass->displacement_slices);
  liquid_glass::release_slices(&glass->lighting_slices);
  release_com(&glass->crop);
  release_com(&glass->translate);
  release_com(&glass->border);
  release_com(&glass->blur);
  release_com(&glass->saturation);
  for (int c = 0; c < 3; ++c) {
    release_com(&glass->displace[c]);
    release_com(&glass->channel[c]);
  }
  release_com(&glass->composite);
  release_com(&glass->field);
  delete glass;
  renderer->glass = nullptr;
}

// wox_renderer_liquid_glass draws the glass for a logical rect, then its tint and edge. It falls
// back to an opaque-enough tint when the backdrop is unavailable.
extern "C" int32_t wox_renderer_liquid_glass(WoxRenderer *renderer, float x, float y, float width, float height, float radius, float strength, float frost_sigma, float brightness, float saturation, uint8_t tint_red, uint8_t tint_green, uint8_t tint_blue, uint8_t tint_alpha, uint8_t edge_red, uint8_t edge_green, uint8_t edge_blue, uint8_t edge_alpha) {
  if (renderer == nullptr || !renderer->frame_open || renderer->brush == nullptr) return E_UNEXPECTED;
  if (!(width > 0.0f && height > 0.0f)) return S_OK;  // a collapsed surface has nothing to draw
  D2D1::Matrix3x2F transform;
  renderer->d2d_context->GetTransform(&transform);
  const bool axis_aligned = transform._12 == 0.0f && transform._21 == 0.0f && transform._11 > 0.0f && transform._22 > 0.0f;
  bool drawn = false;
  if (axis_aligned && !renderer->overlay_active) {
    if (renderer->glass == nullptr) renderer->glass = new (std::nothrow) LiquidGlass();
    LiquidGlass *glass = renderer->glass;
    const int32_t gx = static_cast<int32_t>(std::lround(x * transform._11 + transform._31));
    const int32_t gy = static_cast<int32_t>(std::lround(y * transform._22 + transform._32));
    const int32_t gw = static_cast<int32_t>(std::lround(width * transform._11));
    const int32_t gh = static_cast<int32_t>(std::lround(height * transform._22));
    const float scale = transform._11;
    const float radius_px = radius * scale;
    const float bezel_px = liquid_glass::kBezel * scale;
    const float sigma_px = std::max(0.0f, frost_sigma) * scale;
    strength = liquid_glass::clampf(strength, 0.0f, 3.0f);
    if (glass != nullptr && gw > 2 && gh > 2) {
      // Refraction and magnification only ever sample inward, so the margin covers just the
      // frost kernel; it no longer depends on the glass size, which keeps the template reusable.
      const int32_t margin = static_cast<int32_t>(std::ceil(3.0f * sigma_px)) + 2;
      HRESULT result = S_OK;
      if (liquid_glass::ensure_backdrop(renderer, glass, gx, gy, gw, gh, margin)) {
        const float bezel_eff = std::max(1.0f, std::min(bezel_px, std::min(gw, gh) * 0.5f));
        const float radius_eff = std::min(radius_px, std::min(gw, gh) * 0.5f);
        const int32_t inner_extent = static_cast<int32_t>(std::ceil(std::max(radius_eff, bezel_eff))) + 2;
        const int32_t template_glass = 2 * inner_extent + 1;
        const bool sliced = gw >= template_glass && gh >= template_glass;
        liquid_glass::Maps &maps = sliced ? glass->template_maps : glass->exact_maps;
        const int32_t map_w = sliced ? template_glass : gw, map_h = sliced ? template_glass : gh;
        if (maps.displacement == nullptr || maps.glass_width != map_w || maps.glass_height != map_h || maps.margin != margin || maps.radius != radius_eff || maps.bezel != bezel_eff) {
          result = liquid_glass::build_maps(renderer->d2d_context, &maps, map_w, map_h, radius_eff, bezel_eff, margin);
        }
        if (SUCCEEDED(result)) result = liquid_glass::ensure_effects(renderer->d2d_context, glass);
        ID2D1Image *displacement_map = maps.displacement;
        ID2D1Image *lighting_map = maps.lighting;
        if (SUCCEEDED(result) && sliced) {
          result = liquid_glass::ensure_slices(renderer->d2d_context, &glass->displacement_slices);
          if (SUCCEEDED(result)) result = liquid_glass::ensure_slices(renderer->d2d_context, &glass->lighting_slices);
          if (SUCCEEDED(result)) {
            const int32_t extent = inner_extent + margin;
            liquid_glass::configure_slices(&glass->displacement_slices, maps.displacement, extent, gw + 2 * margin, gh + 2 * margin);
            liquid_glass::configure_slices(&glass->lighting_slices, maps.lighting, extent, gw + 2 * margin, gh + 2 * margin);
            ID2D1Image *output = nullptr;
            glass->displacement_slices.composite->GetOutput(&output);
            displacement_map = output;
            output->Release();  // the effect keeps its output alive
            glass->lighting_slices.composite->GetOutput(&output);
            lighting_map = output;
            output->Release();
          }
        }
        if (SUCCEEDED(result)) {
          const float left = static_cast<float>(glass->client_origin.x + gx - margin);
          const float top = static_cast<float>(glass->client_origin.y + gy - margin);
          const float region_w = static_cast<float>(gw + 2 * margin), region_h = static_cast<float>(gh + 2 * margin);
          glass->crop->SetInput(0, glass->desktop_bitmap);
          glass->crop->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(left, top, left + region_w, top + region_h));
          // Into glass-local space, then the dome's magnification about the glass centre: each
          // pixel samples the backdrop slightly closer to the centre, so the whole surface lenses.
          const float cx = margin + gw * 0.5f, cy = margin + gh * 0.5f;
          const float magnify = 1.0f / std::max(0.5f, 1.0f - liquid_glass::kMagnify * strength);
          glass->translate->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX,
                                     D2D1::Matrix3x2F::Translation(-left - cx, -top - cy) * D2D1::Matrix3x2F::Scale(magnify, magnify) * D2D1::Matrix3x2F::Translation(cx, cy));
          glass->blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma_px);
          glass->saturation->SetValue(static_cast<UINT32>(0) /* D2D1_SATURATION_PROP_SATURATION */, liquid_glass::clampf(saturation, 0.0f, 2.0f));
          const float ratios[3] = {maps.ratio_red, 1.0f, maps.ratio_blue};
          const float gain = liquid_glass::clampf(brightness, 0.0f, 2.0f);
          for (int c = 0; c < 3; ++c) {
            glass->displace[c]->SetInput(1, displacement_map);
            glass->displace[c]->SetValue(D2D1_DISPLACEMENTMAP_PROP_SCALE, 2.0f * maps.max_offset * strength * ratios[c]);
            // Keep one colour channel (with the brightness gain) and full alpha per pass.
            D2D1_MATRIX_5X4_F m = {};
            m.m[c][c] = gain;
            m.m[3][3] = 1.0f;
            glass->channel[c]->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
          }
          ID2D1Geometry *shape = nullptr;
          const D2D1_RECT_F bounds = D2D1::RectF(static_cast<float>(gx), static_cast<float>(gy), static_cast<float>(gx + gw), static_cast<float>(gy + gh));
          result = create_squircle_geometry(renderer->d2d_factory, bounds, radius_px, &shape);
          if (SUCCEEDED(result)) {
            renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
            D2D1_LAYER_PARAMETERS1 layer = {};
            layer.contentBounds = bounds;
            layer.geometricMask = shape;
            layer.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            layer.maskTransform = D2D1::Matrix3x2F::Identity();
            layer.opacity = 1.0f;
            renderer->d2d_context->PushLayer(&layer, nullptr);
            const D2D1_POINT_2F origin = D2D1::Point2F(static_cast<float>(gx - margin), static_cast<float>(gy - margin));
            renderer->d2d_context->DrawImage(glass->composite, &origin, nullptr, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
            if (tint_alpha != 0) {
              renderer->brush->SetColor(make_color(tint_red, tint_green, tint_blue, tint_alpha));
              renderer->d2d_context->FillRectangle(bounds, renderer->brush);
            }
            renderer->d2d_context->DrawImage(lighting_map, &origin, nullptr, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
            renderer->d2d_context->PopLayer();
            renderer->d2d_context->SetTransform(transform);
            shape->Release();
            drawn = true;
          }
        }
      }
      if (FAILED(result) && (renderer->test_offscreen || FAILED(renderer->device->GetDeviceRemovedReason()))) return result;
    }
  }
  if (!drawn && tint_alpha != 0) {
    // Without a live backdrop the authored glass tint is too thin to read on, so firm it up.
    const int32_t result = wox_renderer_fill_rounded_rect(renderer, x, y, width, height, radius, tint_red, tint_green, tint_blue, std::max<uint8_t>(tint_alpha, 224));
    if (FAILED(result)) return result;
  }
  if (edge_alpha != 0) {
    return wox_renderer_stroke_rounded_rect(renderer, x, y, width, height, radius, 1.0f, edge_red, edge_green, edge_blue, edge_alpha);
  }
  return S_OK;
}

// wox_renderer_liquid_glass_field draws several glass bodies as one liquid surface (see
// liquid_glass_field_windows.h): `shapes` holds x, y, width, height, radius per body in the
// current drawing space. `blend` is the smooth-union radius that fuses nearby bodies, and the
// shadow and glow are drawn by the same shader outside the silhouette. Without the shader (or a
// live backdrop) each body falls back to the single-body glass.
extern "C" int32_t wox_renderer_liquid_glass_field(WoxRenderer *renderer, const float *shapes, int32_t count, float blend, float strength, float frost_sigma, float brightness, float saturation, uint8_t tint_red, uint8_t tint_green, uint8_t tint_blue, uint8_t tint_alpha, uint8_t rim_red, uint8_t rim_green, uint8_t rim_blue, uint8_t rim_alpha, float shadow_offset, float shadow_blur, float shadow_opacity, float glow) {
  if (renderer == nullptr || !renderer->frame_open || renderer->brush == nullptr) return E_UNEXPECTED;
  if (shapes == nullptr || count <= 0) return S_OK;
  count = std::min(count, static_cast<int32_t>(liquid_glass_field::kMaxShapes));
  D2D1::Matrix3x2F transform;
  renderer->d2d_context->GetTransform(&transform);
  const bool axis_aligned = transform._12 == 0.0f && transform._21 == 0.0f && transform._11 > 0.0f && transform._22 > 0.0f;
  bool drawn = false;
  if (axis_aligned && !renderer->overlay_active && liquid_glass_field::available()) {
    if (renderer->glass == nullptr) renderer->glass = new (std::nothrow) LiquidGlass();
    LiquidGlass *glass = renderer->glass;
    const float scale = transform._11;
    liquid_glass_field::Constants constants = {};
    int32_t bodies = 0;
    float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f, largest_half = 0.0f, smallest_radius = 1e9f;
    for (int32_t i = 0; i < count; ++i) {
      const float *shape = shapes + i * 5;
      if (!(shape[2] > 0.0f && shape[3] > 0.0f)) continue;  // a collapsed body contributes nothing
      const float l = shape[0] * transform._11 + transform._31, t = shape[1] * transform._22 + transform._32;
      const float r = l + shape[2] * transform._11, b = t + shape[3] * transform._22;
      constants.shape_rects[bodies][0] = l;
      constants.shape_rects[bodies][1] = t;
      constants.shape_rects[bodies][2] = r;
      constants.shape_rects[bodies][3] = b;
      constants.shape_radii[bodies] = std::max(0.0f, shape[4]) * scale;
      left = std::min(left, l);
      top = std::min(top, t);
      right = std::max(right, r);
      bottom = std::max(bottom, b);
      largest_half = std::max(largest_half, std::min(r - l, b - t) * 0.5f);
      smallest_radius = std::min(smallest_radius, std::min(constants.shape_radii[bodies], std::min(r - l, b - t) * 0.5f));
      ++bodies;
    }
    if (bodies == 0 || glass == nullptr) return S_OK;
    strength = liquid_glass::clampf(strength, 0.0f, 3.0f);
    const float sigma_px = std::max(0.0f, frost_sigma) * scale;
    // A bevel wider than a corner's radius would reach the corner's medial axis, where the
    // distance gradient turns abruptly and the lighting shows a diagonal crease.
    const float bezel_px = std::max(1.0f, std::min({liquid_glass::kBezel * scale, largest_half, std::max(smallest_radius, 12.0f * scale)}));
    const float magnify = liquid_glass::kMagnify * strength;
    // The furthest any glass pixel samples from itself: the steepest rim refraction plus the dome
    // magnification at the far edge of the largest body, then the frost kernel around that.
    const float reach = liquid_glass::refraction_offset(0.002f, liquid_glass::kIorBlue) * bezel_px * strength + magnify * std::max(right - left, bottom - top) * 0.5f;
    const int32_t margin = static_cast<int32_t>(std::ceil(reach + 3.0f * sigma_px)) + 2;
    const int32_t gx = static_cast<int32_t>(std::floor(left)), gy = static_cast<int32_t>(std::floor(top));
    const int32_t gw = static_cast<int32_t>(std::ceil(right)) - gx, gh = static_cast<int32_t>(std::ceil(bottom)) - gy;
    HRESULT result = S_OK;
    if (gw > 2 && gh > 2 && !glass->field_failed && liquid_glass::ensure_backdrop(renderer, glass, gx, gy, gw, gh, margin)) {
      glass->field_margin = margin;
      result = liquid_glass::ensure_effects(renderer->d2d_context, glass);
      if (SUCCEEDED(result) && glass->field == nullptr) {
        if (!glass->field_registered) {
          result = liquid_glass_field::register_effect(renderer->d2d_factory);
          glass->field_registered = SUCCEEDED(result);
        }
        if (SUCCEEDED(result)) result = liquid_glass_field::create_effect(renderer->d2d_context, &glass->field);
        if (SUCCEEDED(result)) glass->field->SetInputEffect(0, glass->saturation);
        // A device that cannot run the shader keeps the single-body glass from then on.
        if (FAILED(result)) glass->field_failed = true;
      }
      if (SUCCEEDED(result)) {
        // Everything outside the silhouette the shader can touch: the penumbra spreads by the blur
        // radius around the shadow (which sits lower), the halo by a few pixels.
        const float blur_px = std::max(1.0f, shadow_blur * scale);
        const float spread = blur_px * 1.2f + 4.0f * scale;
        const float out_left = std::max(0.0f, left - spread), out_top = std::max(0.0f, top - spread);
        const float out_right = std::min(static_cast<float>(renderer->width), right + spread);
        const float out_bottom = std::min(static_cast<float>(renderer->height), bottom + std::max(0.0f, shadow_offset * scale) + spread);
        constants.output_rect[0] = out_left;
        constants.output_rect[1] = out_top;
        constants.output_rect[2] = out_right;
        constants.output_rect[3] = out_bottom;
        constants.input_margin[0] = static_cast<float>(margin);
        constants.field[0] = static_cast<float>(bodies);
        constants.field[1] = std::max(0.0f, blend) * scale;
        constants.field[2] = bezel_px;
        constants.field[3] = strength;
        constants.optics[0] = magnify;
        constants.optics[1] = scale;
        constants.optics[2] = liquid_glass::clampf(brightness, 0.0f, 2.0f);
        constants.shadow[0] = shadow_offset * scale;
        constants.shadow[1] = blur_px;
        constants.shadow[2] = liquid_glass::clampf(shadow_opacity, 0.0f, 1.0f);
        constants.shadow[3] = liquid_glass::clampf(shadow_opacity * 0.55f, 0.0f, 1.0f);
        constants.light[0] = liquid_glass::kKeyLight[0];
        constants.light[1] = liquid_glass::kKeyLight[1];
        constants.light[2] = std::max(0.0f, glow);
        constants.light[3] = 1.0f;
        constants.tint[0] = tint_red / 255.0f;
        constants.tint[1] = tint_green / 255.0f;
        constants.tint[2] = tint_blue / 255.0f;
        constants.tint[3] = tint_alpha / 255.0f;
        constants.rim[0] = rim_red / 255.0f;
        constants.rim[1] = rim_green / 255.0f;
        constants.rim[2] = rim_blue / 255.0f;
        constants.rim[3] = rim_alpha / 255.0f;
        // The backdrop graph places the desktop in client pixel space, so the shader's scene
        // position, the shapes and the sampled image all share one coordinate system.
        const float source_left = static_cast<float>(glass->client_origin.x) + out_left - margin;
        const float source_top = static_cast<float>(glass->client_origin.y) + out_top - margin;
        glass->crop->SetInput(0, glass->desktop_bitmap);
        glass->crop->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(source_left, source_top, source_left + (out_right - out_left) + 2 * margin, source_top + (out_bottom - out_top) + 2 * margin));
        glass->translate->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, D2D1::Matrix3x2F::Translation(-static_cast<float>(glass->client_origin.x), -static_cast<float>(glass->client_origin.y)));
        glass->blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma_px);
        glass->saturation->SetValue(static_cast<UINT32>(0) /* D2D1_SATURATION_PROP_SATURATION */, liquid_glass::clampf(saturation, 0.0f, 2.0f));
        result = liquid_glass_field::set_constants(glass->field, constants);
        if (SUCCEEDED(result)) {
          renderer->d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
          renderer->d2d_context->DrawImage(glass->field, nullptr, nullptr, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
          renderer->d2d_context->SetTransform(transform);
          drawn = true;
        }
      }
      if (FAILED(result) && (renderer->test_offscreen || FAILED(renderer->device->GetDeviceRemovedReason()))) return result;
    }
  }
  if (drawn) return S_OK;
  for (int32_t i = 0; i < count; ++i) {
    const float *shape = shapes + i * 5;
    const int32_t result = wox_renderer_liquid_glass(renderer, shape[0], shape[1], shape[2], shape[3], shape[4], strength, frost_sigma, brightness, saturation, tint_red, tint_green, tint_blue, tint_alpha, rim_red, rim_green, rim_blue, static_cast<uint8_t>(rim_alpha / 2));
    if (FAILED(result)) return result;
  }
  return S_OK;
}

// wox_renderer_liquid_glass_poll runs on the window thread's timer. It folds desktop changes
// into the GPU copy and reports the client rect (physical px) the glass must repaint, if any.
extern "C" int32_t wox_renderer_liquid_glass_poll(WoxRenderer *renderer, int32_t *x, int32_t *y, int32_t *width, int32_t *height) {
  *x = *y = *width = *height = 0;
  if (renderer == nullptr || renderer->glass == nullptr || renderer->glass->duplication == nullptr) return 0;
  LiquidGlass *glass = renderer->glass;
  DXGI_OUTDUPL_FRAME_INFO info = {};
  IDXGIResource *resource = nullptr;
  HRESULT result = glass->duplication->AcquireNextFrame(0, &info, &resource);
  if (result == DXGI_ERROR_WAIT_TIMEOUT) return 0;
  if (FAILED(result)) {
    // Access lost (mode change, secure desktop): reopen on the next draw and repaint everything.
    liquid_glass::release_backdrop(renderer, glass);
    *width = renderer->width;
    *height = renderer->height;
    return 1;
  }
  RECT changed = {};
  bool any = false;
  if (info.LastPresentTime.QuadPart != 0 && info.TotalMetadataBufferSize > 0) {
    std::vector<uint8_t> metadata(info.TotalMetadataBufferSize);
    UINT move_bytes = 0, dirty_bytes = 0;
    auto *moves = reinterpret_cast<DXGI_OUTDUPL_MOVE_RECT *>(metadata.data());
    if (SUCCEEDED(glass->duplication->GetFrameMoveRects(static_cast<UINT>(metadata.size()), moves, &move_bytes))) {
      auto *dirty = reinterpret_cast<RECT *>(metadata.data() + move_bytes);
      if (SUCCEEDED(glass->duplication->GetFrameDirtyRects(static_cast<UINT>(metadata.size() - move_bytes), dirty, &dirty_bytes))) {
        ID3D11Texture2D *frame = nullptr;
        ID3D11DeviceContext *context = nullptr;
        renderer->device->GetImmediateContext(&context);
        if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&frame)))) {
          const auto apply = [&](const RECT &rect) {
            if (rect.right <= rect.left || rect.bottom <= rect.top) return;
            const D3D11_BOX box = {static_cast<UINT>(rect.left), static_cast<UINT>(rect.top), 0, static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom), 1};
            context->CopySubresourceRegion(glass->desktop_copy, 0, rect.left, rect.top, 0, frame, 0, &box);
            RECT overlap = {};
            if (IntersectRect(&overlap, &rect, &glass->watched)) {
              if (any) UnionRect(&changed, &changed, &overlap);
              else changed = overlap;
              any = true;
            }
          };
          // The frame already contains moved content at its destination, so copying each move's
          // destination and every dirty rect brings the copy fully up to date.
          for (UINT i = 0; i < move_bytes / sizeof(DXGI_OUTDUPL_MOVE_RECT); ++i) apply(moves[i].DestinationRect);
          for (UINT i = 0; i < dirty_bytes / sizeof(RECT); ++i) apply(dirty[i]);
        }
        release_com(&frame);
        release_com(&context);
      }
    }
  }
  release_com(&resource);
  glass->duplication->ReleaseFrame();
  if (!any) return 0;
  // Refraction pulls samples from up to the margin away, so widen the repaint by that much.
  const int32_t margin = std::max(glass->field_margin, std::max(glass->template_maps.margin, glass->exact_maps.margin));
  *x = changed.left - glass->client_origin.x - margin;
  *y = changed.top - glass->client_origin.y - margin;
  *width = (changed.right - changed.left) + 2 * margin;
  *height = (changed.bottom - changed.top) + 2 * margin;
  return 1;
}

// wox_renderer_liquid_glass_suspend stops polling and frees the desktop copy while hidden; the
// next draw reopens duplication and starts from a fresh full frame.
extern "C" void wox_renderer_liquid_glass_suspend(WoxRenderer *renderer) {
  if (renderer != nullptr && renderer->glass != nullptr) liquid_glass::release_backdrop(renderer, renderer->glass);
}

// Test hook: render the glass over a supplied backdrop instead of the live desktop.
extern "C" int32_t wox_renderer_test_liquid_glass_backdrop(WoxRenderer *renderer, const uint8_t *bgra, uint32_t width, uint32_t height, int32_t client_x, int32_t client_y) {
  if (renderer == nullptr || renderer->d2d_context == nullptr || bgra == nullptr) return E_INVALIDARG;
  if (renderer->glass == nullptr) renderer->glass = new (std::nothrow) LiquidGlass();
  if (renderer->glass == nullptr) return E_OUTOFMEMORY;
  LiquidGlass *glass = renderer->glass;
  release_com(&glass->desktop_bitmap);
  const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
  const HRESULT result = renderer->d2d_context->CreateBitmap(D2D1::SizeU(width, height), bgra, width * 4, &props, &glass->desktop_bitmap);
  glass->test_mode = true;
  glass->test_client_origin = {client_x, client_y};
  glass->has_frame = SUCCEEDED(result);
  return result;
}

// ---------------------------------------------------------------------------------------------
// Visibility animation (launcher show/hide).
//
// Every property runs as a DirectComposition animation, so DWM evaluates the motion on its own
// clock at the display refresh rate: the app does no per-frame work, and a busy UI thread (the
// first query render, plugin results arriving) cannot make the motion stutter. Each curve is a
// closed-form function sampled into piecewise cubic Hermite segments, which DirectComposition
// evaluates exactly. The effects are attached only while animating and detached by
// wox_renderer_visibility_settle, because an idle zero-sigma blur or a group opacity would
// still cost an extra composition pass on every frame.
// ---------------------------------------------------------------------------------------------

namespace visibility {

constexpr double kEnterDuration = 0.42;    // spring and jiggle settle time; opacity and blur finish earlier
constexpr double kEnterFade = 0.15;
constexpr double kExitDuration = 0.13;
constexpr float kEnterScale = 0.90f;       // spring start
constexpr float kExitScale = 0.93f;
// Peak defocus, in logical px of Gaussian standard deviation. Kept small: the window cannot draw
// past its own bounds, so a wide blur would be clipped into a visible smeared box.
constexpr float kEnterBlur = 12.0f;
constexpr float kExitBlur = 8.0f;
// Underdamped spring: damping 0.55 overshoots ~1% (about 6px on a 560px launcher) and settles
// well inside kEnterDuration, which reads as a soft bounce rather than a wobble.
constexpr double kSpringDamping = 0.55;
constexpr double kSpringFrequency = 25.0;  // rad/s
// Jiggle: a faster, lightly damped secondary spring wobbles width against height (volume
// preserving, like jelly) on top of the main spring. Kept to ~1.2% of width so it reads as
// a living surface, not a wobble: two or three visible rebounds that are gone in ~0.35s.
constexpr double kJiggleAmplitude = 0.012;
constexpr double kJiggleFrequency = 34.0;  // rad/s (~5.4 Hz)
constexpr double kJiggleDamping = 0.30;
constexpr double kJiggleAspect = 1.4;      // the height leg moves a little more than the width

inline double clamp01(double value) { return value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value); }

inline double enter_opacity(double t) {
  const double u = 1.0 - clamp01(t / kEnterFade);
  return 1.0 - u * u * u;  // ease-out cubic
}

inline double enter_scale(double t);

// The blur behaves like a focus pull tied to the spring: defocus is proportional to how far the
// launcher is from its resting size, so it sharpens as it arrives, softens slightly again on the
// overshoot, and settles in focus together with the bounce.
inline double enter_blur(double t, double blur_scale) {
  return kEnterBlur * blur_scale * std::fabs(1.0 - enter_scale(t)) / (1.0 - kEnterScale);
}

inline double enter_scale(double t) {
  if (t <= 0.0) return kEnterScale;
  const double zeta = kSpringDamping, omega = kSpringFrequency;
  const double omega_d = omega * std::sqrt(1.0 - zeta * zeta);
  const double envelope = std::exp(-zeta * omega * t);
  const double offset = envelope * (std::cos(omega_d * t) + zeta * omega / omega_d * std::sin(omega_d * t));
  return 1.0 - (1.0 - kEnterScale) * offset;
}

// jiggle(t) starts at rest (no jump on the first frame), rings briefly and decays.
inline double jiggle(double t) {
  if (t <= 0.0) return 0.0;
  const double omega_d = kJiggleFrequency * std::sqrt(1.0 - kJiggleDamping * kJiggleDamping);
  return kJiggleAmplitude * std::exp(-kJiggleDamping * kJiggleFrequency * t) * std::sin(omega_d * t);
}

inline double enter_scale_x(double t) { return enter_scale(t) * (1.0 - jiggle(t)); }
inline double enter_scale_y(double t) { return enter_scale(t) * (1.0 + kJiggleAspect * jiggle(t)); }

inline double exit_opacity(double t) {
  const double u = clamp01(t / kExitDuration);
  return 1.0 - u * u;  // ease-in: hold briefly, then fall away
}

inline double exit_scale(double t) {
  const double u = clamp01(t / kExitDuration);
  return 1.0 - (1.0 - kExitScale) * u * u;
}

// Exit defocus follows the shrink the same way, so the launcher drifts out of focus as it recedes.
inline double exit_blur(double t, double blur_scale) {
  return kExitBlur * blur_scale * (1.0 - exit_scale(t)) / (1.0 - kExitScale);
}

// build_animation fits f on [start, end] (seconds) with cubic Hermite segments. The animation
// clock starts at the commit, so animation time 0 maps to curve time `start`; that offset is
// how a re-show during the exit animation resumes the entry from the matching visual state.
template <typename F>
HRESULT build_animation(IDCompositionDevice *device, F f, double start, double end, int segments, IDCompositionAnimation **out) {
  *out = nullptr;
  IDCompositionAnimation *animation = nullptr;
  HRESULT result = device->CreateAnimation(&animation);
  if (FAILED(result)) return result;
  const double span = end - start;
  if (span > 1e-4) {
    const double h = span / segments;
    const double eps = std::min(1e-4, h * 0.25);
    const auto derivative = [&](double t) {
      const double lo = std::max(start, t - eps), hi = std::min(end, t + eps);
      return (f(hi) - f(lo)) / (hi - lo);
    };
    for (int i = 0; i < segments && SUCCEEDED(result); ++i) {
      const double t0 = start + h * i, t1 = t0 + h;
      const double v0 = f(t0), v1 = f(t1), d0 = derivative(t0), d1 = derivative(t1);
      const double quadratic = (3.0 * (v1 - v0) / h - 2.0 * d0 - d1) / h;
      const double cubic = (2.0 * (v0 - v1) / h + d0 + d1) / (h * h);
      result = animation->AddCubic(h * i, static_cast<float>(v0), static_cast<float>(d0), static_cast<float>(quadratic), static_cast<float>(cubic));
    }
  }
  if (SUCCEEDED(result)) result = animation->End(std::max(0.0, span), static_cast<float>(f(end)));
  if (FAILED(result)) {
    animation->Release();
    return result;
  }
  *out = animation;
  return S_OK;
}

// ensure_effects lazily creates the effect objects for this composition device. Blur needs
// IDCompositionDevice3 (Windows 10+); without it the animation degrades to fade and scale.
HRESULT ensure_effects(WoxRenderer *renderer) {
  HRESULT result = S_OK;
  if (renderer->visibility_group == nullptr) result = renderer->composition_device->CreateEffectGroup(&renderer->visibility_group);
  if (SUCCEEDED(result) && renderer->visibility_scale == nullptr) result = renderer->composition_device->CreateScaleTransform(&renderer->visibility_scale);
  if (SUCCEEDED(result) && renderer->visibility_blur == nullptr && renderer->composition_device3 != nullptr) {
    if (FAILED(renderer->composition_device3->CreateGaussianBlurEffect(&renderer->visibility_blur))) {
      renderer->visibility_blur = nullptr;
    }
  }
  return result;
}

HRESULT attach(WoxRenderer *renderer, float center_x, float center_y) {
  HRESULT result = renderer->visibility_scale->SetCenterX(center_x);
  if (SUCCEEDED(result)) result = renderer->visibility_scale->SetCenterY(center_y);
  if (SUCCEEDED(result)) result = renderer->composition_root->SetEffect(renderer->visibility_group);
  if (SUCCEEDED(result)) result = renderer->composition_root->SetTransform(renderer->visibility_scale);
  if (SUCCEEDED(result) && renderer->visibility_blur != nullptr) result = renderer->composition_visual->SetEffect(renderer->visibility_blur);
  return result;
}

}  // namespace visibility

// wox_renderer_visibility_prepare sets the static entry pose (no animation yet) so the first
// composed frame after ShowWindow is already transparent, scaled down and blurred.
extern "C" int32_t wox_renderer_visibility_prepare(WoxRenderer *renderer, float center_x, float center_y, float blur_scale, float start_offset) {
  if (renderer == nullptr || renderer->composition_device == nullptr || renderer->composition_root == nullptr) return E_INVALIDARG;
  HRESULT result = visibility::ensure_effects(renderer);
  if (SUCCEEDED(result)) result = visibility::attach(renderer, center_x, center_y);
  const double t = start_offset;
  if (SUCCEEDED(result)) result = renderer->visibility_group->SetOpacity(static_cast<float>(visibility::enter_opacity(t)));
  if (SUCCEEDED(result)) result = renderer->visibility_scale->SetScaleX(static_cast<float>(visibility::enter_scale_x(t)));
  if (SUCCEEDED(result)) result = renderer->visibility_scale->SetScaleY(static_cast<float>(visibility::enter_scale_y(t)));
  if (SUCCEEDED(result) && renderer->visibility_blur != nullptr) result = renderer->visibility_blur->SetStandardDeviation(static_cast<float>(visibility::enter_blur(t, blur_scale)));
  if (SUCCEEDED(result)) result = renderer->composition_device->Commit();
  return result;
}

// wox_renderer_visibility_animate starts the entry (entering != 0) or exit animation and
// reports its duration in seconds, after which the caller settles or hides the window.
extern "C" int32_t wox_renderer_visibility_animate(WoxRenderer *renderer, int32_t entering, float center_x, float center_y, float blur_scale, float start_offset, float *duration) {
  if (renderer == nullptr || renderer->composition_device == nullptr || renderer->composition_root == nullptr || duration == nullptr) return E_INVALIDARG;
  *duration = 0.0f;
  HRESULT result = visibility::ensure_effects(renderer);
  if (SUCCEEDED(result)) result = visibility::attach(renderer, center_x, center_y);
  if (FAILED(result)) return result;
  IDCompositionDevice *device = renderer->composition_device;
  const double scale_blur = blur_scale;
  IDCompositionAnimation *opacity = nullptr, *scale = nullptr, *scale_y = nullptr, *blur = nullptr;
  double end = 0.0;
  if (entering != 0) {
    const double start = std::min(static_cast<double>(start_offset), visibility::kEnterDuration);
    end = visibility::kEnterDuration;
    result = visibility::build_animation(device, visibility::enter_opacity, std::min(start, visibility::kEnterFade), visibility::kEnterFade, 4, &opacity);
    if (SUCCEEDED(result)) result = visibility::build_animation(device, visibility::enter_scale_x, start, end, 20, &scale);
    if (SUCCEEDED(result)) result = visibility::build_animation(device, visibility::enter_scale_y, start, end, 20, &scale_y);
    if (SUCCEEDED(result) && renderer->visibility_blur != nullptr) {
      result = visibility::build_animation(device, [scale_blur](double t) { return visibility::enter_blur(t, scale_blur); }, start, end, 14, &blur);
    }
    end -= start;
  } else {
    end = visibility::kExitDuration;
    result = visibility::build_animation(device, visibility::exit_opacity, 0.0, end, 4, &opacity);
    if (SUCCEEDED(result)) result = visibility::build_animation(device, visibility::exit_scale, 0.0, end, 4, &scale);
    if (SUCCEEDED(result) && renderer->visibility_blur != nullptr) {
      result = visibility::build_animation(device, [scale_blur](double t) { return visibility::exit_blur(t, scale_blur); }, 0.0, end, 4, &blur);
    }
  }
  if (SUCCEEDED(result)) result = renderer->visibility_group->SetOpacity(opacity);
  if (SUCCEEDED(result)) result = renderer->visibility_scale->SetScaleX(scale);
  if (SUCCEEDED(result)) result = renderer->visibility_scale->SetScaleY(scale_y != nullptr ? scale_y : scale);
  if (SUCCEEDED(result) && blur != nullptr) result = renderer->visibility_blur->SetStandardDeviation(blur);
  if (SUCCEEDED(result)) result = device->Commit();
  release_com(&opacity);
  release_com(&scale);
  release_com(&scale_y);
  release_com(&blur);
  if (SUCCEEDED(result)) *duration = static_cast<float>(end);
  return result;
}

// wox_renderer_visibility_settle detaches the animation effects once the motion has finished,
// restoring the plain composition path (no offscreen group, no blur pass) for normal frames.
extern "C" int32_t wox_renderer_visibility_settle(WoxRenderer *renderer) {
  if (renderer == nullptr || renderer->composition_device == nullptr || renderer->composition_root == nullptr) return E_INVALIDARG;
  HRESULT result = renderer->composition_root->SetEffect(nullptr);
  if (SUCCEEDED(result)) result = renderer->composition_root->SetTransform(static_cast<IDCompositionTransform *>(nullptr));
  if (SUCCEEDED(result) && renderer->composition_visual != nullptr) result = renderer->composition_visual->SetEffect(nullptr);
  if (SUCCEEDED(result)) result = renderer->composition_device->Commit();
  return result;
}

// Offscreen targets replay the Go encoder and production frame lifecycle without a HWND or presentation.
extern "C" int32_t wox_renderer_test_create_offscreen(uint32_t width, uint32_t height, WoxRenderer **out) {
  if (out == nullptr || width == 0 || height == 0) return E_INVALIDARG;
  *out = nullptr;
  auto *renderer = new WoxRenderer();
  renderer->test_offscreen = true;
  renderer->uses_warp = true;
  renderer->width = width;
  renderer->height = height;
  IDXGIDevice *dxgi = nullptr;
  HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &renderer->device, nullptr, nullptr);
  if (SUCCEEDED(result)) result = renderer->device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void **>(&dxgi));
  if (SUCCEEDED(result)) result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), reinterpret_cast<void **>(&renderer->d2d_factory));
  if (SUCCEEDED(result)) result = renderer->d2d_factory->CreateDevice(dxgi, &renderer->d2d_device);
  if (SUCCEEDED(result)) result = renderer->d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &renderer->d2d_context);
  if (SUCCEEDED(result)) result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&renderer->dwrite_factory));
  auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
  if (SUCCEEDED(result)) result = renderer->d2d_context->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0, &properties, &renderer->target_bitmap);
  if (SUCCEEDED(result)) {
    renderer->d2d_context->SetDpi(96, 96);
    result = renderer->d2d_context->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &renderer->brush);
  }
  release_com(&dxgi);
  if (FAILED(result)) {
    destroy_renderer(renderer);
    return result;
  }
  *out = renderer;
  return S_OK;
}

// Read back premultiplied RGBA so native and software assertions use identical channel ordering.
extern "C" int32_t wox_renderer_test_read_pixels(WoxRenderer *renderer, uint8_t *pixels, uint32_t length) {
  if (renderer == nullptr || !renderer->test_offscreen || renderer->frame_open || pixels == nullptr || length != static_cast<uint64_t>(renderer->width) * renderer->height * 4) return E_INVALIDARG;
  ID2D1Bitmap1 *readback = nullptr;
  auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
  HRESULT result = renderer->d2d_context->CreateBitmap(D2D1::SizeU(renderer->width, renderer->height), nullptr, 0, &properties, &readback);
  if (SUCCEEDED(result)) result = readback->CopyFromBitmap(nullptr, renderer->target_bitmap, nullptr);
  D2D1_MAPPED_RECT mapped = {};
  if (SUCCEEDED(result)) result = readback->Map(D2D1_MAP_OPTIONS_READ, &mapped);
  if (SUCCEEDED(result)) {
    for (uint32_t y = 0; y < renderer->height; y++) {
      for (uint32_t x = 0; x < renderer->width; x++) {
        const uint8_t *src = mapped.bits + y * mapped.pitch + x * 4;
        uint8_t *dst = pixels + (y * renderer->width + x) * 4;
        dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0]; dst[3] = src[3];
      }
    }
    readback->Unmap();
  }
  release_com(&readback);
  return result;
}

// Exercise production effects on a WARP bitmap without opening a window.
static int32_t test_warp_bitmap(uint8_t *pixels, int32_t size, float scale, float top, float bottom, bool material, float opacity) {
  WoxRenderer renderer;
  IDXGIDevice *dxgi = nullptr;
  ID2D1Bitmap1 *target = nullptr, *readback = nullptr;
  HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &renderer.device, nullptr, nullptr);
  if (SUCCEEDED(result)) result = renderer.device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void **>(&dxgi));
  if (SUCCEEDED(result)) result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), reinterpret_cast<void **>(&renderer.d2d_factory));
  if (SUCCEEDED(result)) result = renderer.d2d_factory->CreateDevice(dxgi, &renderer.d2d_device);
  if (SUCCEEDED(result)) result = renderer.d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &renderer.d2d_context);
  D2D1_BITMAP_PROPERTIES1 properties = {};
  properties.pixelFormat = D2D1::PixelFormat(material ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
  properties.dpiX = properties.dpiY = 96;
  properties.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET;
  if (SUCCEEDED(result)) result = renderer.d2d_context->CreateBitmap(D2D1::SizeU(size, size), nullptr, 0, &properties, &target);
  if (SUCCEEDED(result)) {
    renderer.d2d_context->SetTarget(target);
    renderer.d2d_context->SetDpi(properties.dpiX, properties.dpiY);
    renderer.d2d_context->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
    result = renderer.d2d_context->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &renderer.brush);
  }
  if (SUCCEEDED(result)) {
    renderer.frame_open = true;
    renderer.d2d_context->BeginDraw();
    renderer.uses_warp = true;
    renderer.scale = scale;
    renderer.target_bitmap = target;
    if (material) {
      const auto black = D2D1::ColorF(0, 0, 0, 1);
      renderer.d2d_context->Clear(&black);
      wox_renderer_fill_rounded_rect(&renderer, 48, 0, 48, 96, 0, 255, 255, 255, 255);
      result = wox_renderer_floating_material(&renderer, 16, 16, 64, 64, 6, 4, 12, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0);
    } else if (opacity >= 0) {
      const auto glass = D2D1::ColorF(0, 0, 1, 0.5f);
      renderer.d2d_context->Clear(&glass);
      result = wox_renderer_begin_opacity(&renderer, 0, 8, 96, 80, opacity, 0);
      if (SUCCEEDED(result)) {
        wox_renderer_fill_rounded_rect(&renderer, 0, 8, 64, 40, 0, 255, 0, 0, 255);
        wox_renderer_fill_rounded_rect(&renderer, 32, 8, 64, 40, 0, 0, 255, 0, 255);
        result = wox_renderer_begin_opacity(&renderer, 0, 60, 96, 20, 0.5f, 0);
        if (SUCCEEDED(result)) {
          wox_renderer_fill_rounded_rect(&renderer, 0, 60, 96, 20, 0, 255, 255, 255, 255);
          result = wox_renderer_end_edge_fade(&renderer);
        }
        wox_renderer_end_edge_fade(&renderer);
      }
      wox_renderer_fill_rounded_rect(&renderer, 0, 90, 96, 6, 0, 255, 0, 0, 255);
    } else {
      const auto glass = D2D1::ColorF(0, 0, 1, 0.5f);
      renderer.d2d_context->Clear(&glass);
      result = wox_renderer_begin_edge_fade(&renderer, 0, 8, 96, 80, top, bottom, 0);
      if (SUCCEEDED(result)) {
        wox_renderer_set_clip_rect(&renderer, 0, 8, 96, 80);
        wox_renderer_fill_rounded_rect(&renderer, 0, 8, 96, 80, 0, 255, 255, 255, 255);
        result = wox_renderer_end_edge_fade(&renderer);
      }
      wox_renderer_fill_rounded_rect(&renderer, 0, 90, 96, 6, 0, 255, 0, 0, 255);
    }
    HRESULT draw_result = renderer.d2d_context->EndDraw();
    if (SUCCEEDED(result)) result = draw_result;
    renderer.frame_open = false;
  }
  properties.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
  if (SUCCEEDED(result)) result = renderer.d2d_context->CreateBitmap(D2D1::SizeU(size, size), nullptr, 0, &properties, &readback);
  if (SUCCEEDED(result)) result = readback->CopyFromBitmap(nullptr, target, nullptr);
  D2D1_MAPPED_RECT mapped = {};
  if (SUCCEEDED(result)) result = readback->Map(D2D1_MAP_OPTIONS_READ, &mapped);
  if (SUCCEEDED(result)) {
    for (int row = 0; row < size; row++) memcpy(pixels + row * size * 4, mapped.bits + row * mapped.pitch, size * 4);
    readback->Unmap();
  }
  release_material_resources(&renderer);
  if (readback != nullptr) readback->Release();
  if (target != nullptr) target->Release();
  if (renderer.brush != nullptr) renderer.brush->Release();
  if (renderer.d2d_context != nullptr) renderer.d2d_context->Release();
  if (renderer.d2d_device != nullptr) renderer.d2d_device->Release();
  if (renderer.d2d_factory != nullptr) renderer.d2d_factory->Release();
  if (dxgi != nullptr) dxgi->Release();
  if (renderer.device != nullptr) renderer.device->Release();
  return result;
}

extern "C" int32_t wox_renderer_test_edge_fade(uint8_t *pixels, int32_t size, float scale, float top, float bottom) {
  return test_warp_bitmap(pixels, size, scale, top, bottom, false, -1);
}

extern "C" int32_t wox_renderer_test_floating_material(uint8_t *pixels, int32_t size, float scale) {
  return test_warp_bitmap(pixels, size, scale, 0, 0, true, -1);
}

// Offscreen WARP render of the liquid glass over a supplied backdrop. The target is width x
// height physical pixels at `scale`; the glass rect is logical and sits at (backdrop_x,
// backdrop_y) inside the backdrop, which is also cleared into the target behind it.
// render_glass_test draws `draw` over a BGRA backdrop on an offscreen WARP target and reads the
// pixels back; the window's client origin sits at (backdrop_x, backdrop_y) inside the backdrop.
static HRESULT render_glass_test(const uint8_t *backdrop, int32_t backdrop_width, int32_t backdrop_height, int32_t backdrop_x, int32_t backdrop_y, uint8_t *pixels, int32_t width, int32_t height, float scale, const std::function<HRESULT(WoxRenderer *)> &draw) {
  WoxRenderer renderer;
  renderer.width = static_cast<uint32_t>(width);
  renderer.height = static_cast<uint32_t>(height);
  IDXGIDevice *dxgi = nullptr;
  ID2D1Bitmap1 *target = nullptr, *readback = nullptr, *underlay = nullptr;
  HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &renderer.device, nullptr, nullptr);
  if (SUCCEEDED(result)) result = renderer.device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void **>(&dxgi));
  if (SUCCEEDED(result)) result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), reinterpret_cast<void **>(&renderer.d2d_factory));
  if (SUCCEEDED(result)) result = renderer.d2d_factory->CreateDevice(dxgi, &renderer.d2d_device);
  if (SUCCEEDED(result)) result = renderer.d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &renderer.d2d_context);
  D2D1_BITMAP_PROPERTIES1 properties = {};
  properties.pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
  properties.dpiX = properties.dpiY = 96;
  properties.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET;
  if (SUCCEEDED(result)) result = renderer.d2d_context->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0, &properties, &target);
  if (SUCCEEDED(result)) {
    renderer.d2d_context->SetTarget(target);
    renderer.d2d_context->SetDpi(96, 96);
    result = renderer.d2d_context->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &renderer.brush);
  }
  if (SUCCEEDED(result)) result = wox_renderer_test_liquid_glass_backdrop(&renderer, backdrop, backdrop_width, backdrop_height, backdrop_x, backdrop_y);
  if (SUCCEEDED(result)) {
    D2D1_BITMAP_PROPERTIES1 plain = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    result = renderer.d2d_context->CreateBitmap(D2D1::SizeU(backdrop_width, backdrop_height), backdrop, backdrop_width * 4, &plain, &underlay);
  }
  if (SUCCEEDED(result)) {
    renderer.frame_open = true;
    renderer.uses_warp = true;
    renderer.test_offscreen = true;
    renderer.scale = scale;
    renderer.target_bitmap = target;
    renderer.d2d_context->BeginDraw();
    // Show the desktop around the window, so the output reads like a screenshot.
    const D2D1_POINT_2F offset = D2D1::Point2F(static_cast<float>(-backdrop_x), static_cast<float>(-backdrop_y));
    renderer.d2d_context->DrawImage(underlay, &offset);
    renderer.d2d_context->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
    result = draw(&renderer);
    const HRESULT draw_result = renderer.d2d_context->EndDraw();
    if (SUCCEEDED(result)) result = draw_result;
    renderer.frame_open = false;
  }
  properties.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
  if (SUCCEEDED(result)) result = renderer.d2d_context->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0, &properties, &readback);
  if (SUCCEEDED(result)) result = readback->CopyFromBitmap(nullptr, target, nullptr);
  D2D1_MAPPED_RECT mapped = {};
  if (SUCCEEDED(result)) result = readback->Map(D2D1_MAP_OPTIONS_READ, &mapped);
  if (SUCCEEDED(result)) {
    for (int row = 0; row < height; row++) memcpy(pixels + row * width * 4, mapped.bits + row * mapped.pitch, width * 4);
    readback->Unmap();
  }
  destroy_liquid_glass(&renderer);
  release_com(&underlay);
  release_com(&readback);
  release_com(&target);
  release_com(&renderer.brush);
  release_com(&renderer.d2d_context);
  release_com(&renderer.d2d_device);
  release_com(&renderer.d2d_factory);
  release_com(&dxgi);
  release_com(&renderer.device);
  return result;
}

extern "C" int32_t wox_renderer_test_liquid_glass(const uint8_t *backdrop, int32_t backdrop_width, int32_t backdrop_height, int32_t backdrop_x, int32_t backdrop_y, uint8_t *pixels, int32_t width, int32_t height, float scale, float x, float y, float glass_width, float glass_height, float radius, float strength, float frost_sigma, uint8_t tint_alpha) {
  return render_glass_test(backdrop, backdrop_width, backdrop_height, backdrop_x, backdrop_y, pixels, width, height, scale, [&](WoxRenderer *renderer) -> HRESULT {
    return wox_renderer_liquid_glass(renderer, x, y, glass_width, glass_height, radius, strength, frost_sigma, 1.0f, 1.4f, 18, 18, 22, tint_alpha, 255, 255, 255, 40);
  });
}

// wox_renderer_test_liquid_glass_field renders a fused field (shapes as for the production call)
// over a backdrop; it reports S_FALSE when the shader path was unavailable and bodies fell back.
extern "C" int32_t wox_renderer_test_liquid_glass_field(const uint8_t *backdrop, int32_t backdrop_width, int32_t backdrop_height, int32_t backdrop_x, int32_t backdrop_y, uint8_t *pixels, int32_t width, int32_t height, float scale, const float *shapes, int32_t count, float blend, float strength, float frost_sigma, uint8_t tint_red, uint8_t tint_green, uint8_t tint_blue, uint8_t tint_alpha, float shadow_offset, float shadow_blur, float shadow_opacity, float glow) {
  bool shader = false;
  const HRESULT result = render_glass_test(backdrop, backdrop_width, backdrop_height, backdrop_x, backdrop_y, pixels, width, height, scale, [&](WoxRenderer *renderer) -> HRESULT {
    const HRESULT drawn = wox_renderer_liquid_glass_field(renderer, shapes, count, blend, strength, frost_sigma, 1.0f, 1.3f, tint_red, tint_green, tint_blue, tint_alpha, 255, 255, 255, 85, shadow_offset, shadow_blur, shadow_opacity, glow);
    shader = renderer->glass != nullptr && renderer->glass->field != nullptr && !renderer->glass->field_failed;
    return drawn;
  });
  return SUCCEEDED(result) && !shader ? S_FALSE : result;
}

// Offscreen WARP exercises production group composition without opening a window.
extern "C" int32_t wox_renderer_test_opacity(uint8_t *pixels, int32_t size, float scale, float opacity) {
  return test_warp_bitmap(pixels, size, scale, 0, 0, false, opacity);
}

// Report actual native cache activity, rather than estimating one upload per image draw.
extern "C" void wox_renderer_resource_stats(WoxRenderer *renderer, WoxRendererResourceStats *stats) {
  if (stats == nullptr) return;
  *stats = renderer == nullptr ? WoxRendererResourceStats{} : renderer->resource_stats;
  stats->resident_bytes = wox_renderer_resident_bytes(renderer);
}
