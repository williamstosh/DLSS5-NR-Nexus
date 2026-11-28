/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "../detour_guard.hpp"
#include "../temporal_media.hpp"
#include "media_mf_source_com.hpp"
#include "media_early_dx11.hpp"

namespace renodx::addons::dlss5::temporal_media::mf {

using Microsoft::WRL::ComPtr;
using BodySamplingDemand = bool (*)() noexcept;

struct Status {
  uint64_t samples = 0;
  uint64_t surfaces = 0;
  uint64_t video_blits = 0;
  uint64_t full_copies = 0;
  uint64_t bodies_queued = 0;
  uint64_t bodies_read = 0;
  uint64_t decoded_surfaces = 0;
  uint64_t stream_ticks = 0;
  uint64_t ambiguous_callbacks = 0;
  uint64_t hook_failures = 0;
  bool installed = false;
};

namespace internal {

enum MethodKind : size_t {
  READ_SAMPLE,
  SEEK,
  FLUSH,
  RELEASE,
  READ_CALLBACK,
  VIDEO_BLT,
  DECODER_BEGIN,
  DECODER_END,
  FLUSH_CALLBACK,
  COPY_RESOURCE,
  COPY_REGION,
  CLEAR_TARGET,
  CLEAR_VIEW,
  ENGINE_TICK,
  ENGINE_TRANSFER,
  ENGINE_SOURCE,
  ENGINE_ELEMENTS,
  ENGINE_SEEK,
  ENGINE_LOAD,
  ENGINE_SHUTDOWN,
  ENGINE_BYTE_SOURCE,
  ENGINE_SEEK_EX,
  MEDIA_MAP,
  MEDIA_UPDATE,
  MEDIA_COPY_REGION1,
  MEDIA_UPDATE1,
  MEDIA_DISCARD,
  GRAPHICS_VIEWPORTS,
  GRAPHICS_VERTEX_SHADER,
  SOURCE_CLOCK,
  SOURCE_SESSION_EVENT,
  SOURCE_TRANSFORM_INPUT,
  SOURCE_TRANSFORM_OUTPUT,
  SOURCE_TRANSFORM_MESSAGE,
  SOURCE_SINK_FLUSH,
  METHOD_COUNT,
};
inline constexpr size_t METHOD_SLOTS = 16;

struct Method {
  void* target = nullptr;
  void* real = nullptr;
  void* detour = nullptr;
  detour_guard::Record record;
};
struct ReaderToken {
  uintptr_t address = 0;
  uint64_t lifetime = 0;
  uint64_t revision = 0;
  bool asynchronous = false;
  bool observe_flush = false;
  bool operator==(const ReaderToken&) const = default;
};
struct StreamType {
  DWORD stream = 0;
  bool video = false;
  bool audio = false;
  Metadata geometry;
};
struct Request {
  uint64_t id = 0;
  DWORD stream = 0;
  std::vector<StreamType> types;
};
struct Reader {
  ReaderToken token;
  uintptr_t callback = 0;
  std::vector<Request> pending;
};
struct Engine {
  uintptr_t address = 0;
  uint64_t lifetime = 0;
  uint64_t revision = 0;
  unsigned calls_in_flight = 0;
  std::optional<LONGLONG> last_pts;
  std::optional<LONGLONG> ready_pts;
  Resource last_target;
  source_authority::Authority early;
  unsigned source_change_depth = 0;
  unsigned early_transfers_in_flight = 0;
  uint64_t early_failed_session = 0;
  uint64_t early_failed_graph_revision = 0;
};
struct SourceSession {
  uintptr_t address = 0;
  uint64_t serial = 0;
  uint64_t graph_revision = 0;
};
using ConfirmedEarlySource = void (*)(const source_authority::SourceToken&, Resource, uint64_t registry_sample,
                                     const source_authority::SourceInterpretation&,
                                     const source_authority::ConfirmedGeometry&) noexcept;
struct Decode {
  ID3D11VideoContext* context = nullptr;
  ID3D11VideoDecoder* decoder = nullptr;
  Resource resource;
  guides::Rect region;
};
constexpr UINT BODY_GRID = 8;
constexpr UINT BODY_TILE = 2;
constexpr UINT BODY_EXTENT = BODY_GRID * BODY_TILE;

struct BodySlot {
  uintptr_t device = 0;
  Resource resource;
  BodyEvidence evidence;
  ComPtr<ID3D11Texture2D> staging;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool busy = false;
  bool pending = false;
};

struct GraphicsDispatch {
  void* copy_resource = nullptr;
  void* copy_region = nullptr;
  void* clear_target = nullptr;
  void* clear_view = nullptr;
  void* map = nullptr;
  void* update = nullptr;
  void* copy_region1 = nullptr;
  void* update1 = nullptr;
  void* discard = nullptr;
  void* set_viewports = nullptr;
  void* set_vertex_shader = nullptr;
  bool operator==(const GraphicsDispatch&) const = default;
};

struct GraphicsRegistration {
  GraphicsDispatch dispatch;
  bool installed = false;
};

struct State {
  std::shared_mutex mutex;
  std::shared_mutex hooks_mutex;
  std::vector<Reader> readers;
  std::vector<Engine> engines;
  std::vector<Decode> decoding;
  std::array<BodySlot, 4> body_slots;
  std::atomic<BodySamplingDemand> body_sampling_needed{nullptr};
  std::atomic_uint32_t bodies_pending{0};
  std::atomic_uint64_t bodies_queued{0}, bodies_read{0};
  // Slots refer to distinct function bodies, not the number of live readers.
  std::array<std::array<Method, METHOD_SLOTS>, METHOD_COUNT> methods = {};
  std::array<Method, 3> factories = {};
  std::array<GraphicsRegistration, METHOD_SLOTS> graphics_dispatches = {};
  std::array<std::array<std::atomic<void*>, METHOD_SLOTS>, 2> binding_draw_targets = {};
  size_t next_graphics_dispatch = 0;
  HMODULE module = nullptr;
  HMODULE engine_module = nullptr;
  Method engine_factory;
  HMODULE source_session_module = nullptr;
  Method source_session_factory;
  Method source_co_create;
  std::atomic<BodySamplingDemand> early_demand{nullptr};
  std::atomic<source_authority::EarlySource> early_source{nullptr};
  std::atomic<ConfirmedEarlySource> confirmed_early_source{nullptr};
  std::vector<SourceSession> source_sessions;
  std::vector<HMODULE> source_method_images;
  uint64_t next_source_session = 0;
  uint64_t next_reader = 0;
  uint64_t next_request = 0;
  std::atomic_uint64_t samples{0}, surfaces{0}, video_blits{0}, full_copies{0}, decoded_surfaces{0}, stream_ticks{0}, ambiguous_callbacks{0}, hook_failures{0};
  std::atomic_bool installed{false};
};
static State state;

// Only identity values enter the registry. These handles are never dereferenced
// from OnReadSample, including while another thread releases the source reader.
inline ReaderToken GetReaderToken(const void* reader) {
  const auto address = reinterpret_cast<uintptr_t>(reader);
  std::shared_lock lock(state.mutex);
  for (const auto& entry : state.readers) {
    if (entry.token.address != address) continue;
    return entry.token;
  }
  return {};
}

// Caller holds state.mutex throughout lookup and use.
inline Reader* UnambiguousCallback(uintptr_t callback) {
  Reader* owner = nullptr;
  for (auto& reader : state.readers) {
    if (reader.callback != callback) continue;
    if (owner != nullptr) {
      ++state.ambiguous_callbacks;
      return nullptr;
    }
    owner = &reader;
  }
  return owner;
}

// Caller holds state.mutex while using the result.
inline Engine* FindEngine(uintptr_t address) {
  const auto it = std::ranges::find(state.engines, address, &Engine::address);
  return it == state.engines.end() ? nullptr : &*it;
}

template <size_t Index>
static ULONG STDMETHODCALLTYPE Release(IUnknown* object) {
  using Function = ULONG(STDMETHODCALLTYPE*)(IUnknown*);
  const auto real = reinterpret_cast<Function>(state.methods[RELEASE][Index].real);
  const auto address = reinterpret_cast<uintptr_t>(object);
  const auto token = (state.installed ? GetReaderToken(object) : ReaderToken{});
  uint64_t engine_lifetime = 0, source_session_serial = 0;
  if (state.installed) {
    std::shared_lock lock(state.mutex);
    if (const auto* engine = FindEngine(address)) engine_lifetime = engine->lifetime;
    const auto found = std::ranges::find(state.source_sessions, address, &SourceSession::address);
    if (found != state.source_sessions.end()) source_session_serial = found->serial;
  }
  const auto count = real(object);
  if (state.installed && count == 0) {
    // The cardinality is never used to own the object or change Release's
    // behavior. A reported zero lets us discard observer metadata early.
    std::unique_lock lock(state.mutex);
    if (token.lifetime != 0) {
      std::erase_if(state.readers, [&](const Reader& value) {
        return value.token.address == address && value.token.lifetime == token.lifetime;
      });
    }
    registry.Close(address, token.lifetime);
    if (source_session_serial != 0) {
      std::erase_if(state.source_sessions, [&](const SourceSession& entry) {
        return entry.address == address && entry.serial == source_session_serial;
      });
      for (auto& engine : state.engines) {
        const auto& binding = engine.early.Binding();
        if (binding.session == address && binding.session_serial == source_session_serial) engine.early.Invalidate(true);
      }
    }
    if (engine_lifetime != 0) {
      std::erase_if(state.engines, [&](const Engine& engine) {
        return engine.address == address && engine.lifetime == engine_lifetime;
      });
      registry.Close(address, engine_lifetime);
    }
  }
  return count;
}

inline bool AttachMethod(size_t kind, void* target, std::span<void* const> callbacks) {
  std::unique_lock lock(state.hooks_mutex);
  if (!state.installed || target == nullptr) return false;
  for (auto& method : state.methods[kind]) {
    if (method.target == target && method.real != nullptr) return true;
  }
  for (size_t index = 0; index < state.methods[kind].size(); ++index) {
    auto& method = state.methods[kind][index];
    if (method.target != nullptr) continue;
    method.target = method.real = target;
    method.detour = callbacks[index];
    const detour_guard::Hook hook{.name = "MF source observation", .real = &method.real, .detour = method.detour, .record = &method.record};
    size_t failures = 0;
    if (detour_guard::AttachAll(std::span(&hook, 1), &failures) == 1) return true;
    method = {};
    ++state.hook_failures;
    return false;
  }
  ++state.hook_failures;
  return false;
}

#include "media_mf_source_hooks.hpp"

inline void QueueBody(ID3D11DeviceContext* context, ID3D11Texture2D* texture, Resource resource) {
  if (!state.installed) return;
  const auto body_sampling_needed = state.body_sampling_needed.load(std::memory_order_acquire);
  if (body_sampling_needed == nullptr || !body_sampling_needed()) return;
  const auto image = registry.Inspect(resource);
  if (!image || image->metadata.public_pts || image->metadata.confirmed_body_token != 0 || image->body_evidence) return;
  const auto& region = image->visible;
  D3D11_TEXTURE2D_DESC desc = {};
  texture->GetDesc(&desc);
  if (desc.MipLevels == 0 || desc.SampleDesc.Count != 1) return;
  const auto mip = resource.subresource % desc.MipLevels;
  const UINT width = (std::max)(desc.Width >> mip, 1u);
  const UINT height = (std::max)(desc.Height >> mip, 1u);
  if (region.width < BODY_EXTENT || region.height < BODY_EXTENT || region.x > width || region.y > height
      || region.width > width - region.x || region.height > height - region.y) return;
  switch (desc.Format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      break;
    default:
      return;
  }
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (!device) return;
  const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  BodySlot work{
      .device = reinterpret_cast<uintptr_t>(device.Get()), .resource = resource, .evidence = {.observed_ns = now_ns, .sample = image->metadata.sample}, .format = desc.Format};
  size_t slot_index = state.body_slots.size();
  {
    std::unique_lock lock(state.mutex);
    if (!state.installed) return;
    for (size_t i = 0; i < state.body_slots.size(); ++i) {
      const auto& slot = state.body_slots[i];
      if ((slot.busy || slot.pending) && slot.evidence.sample == work.evidence.sample) return;
      if (slot.busy || slot.pending) continue;
      if (slot_index == state.body_slots.size() || (slot.device == work.device && slot.format == work.format)) {
        slot_index = i;
      }
    }
    if (slot_index == state.body_slots.size()) return;
    auto& slot = state.body_slots[slot_index];
    work.staging = std::move(slot.staging);
    slot.device = work.device;
    slot.format = work.format;
    slot.busy = true;
    slot.evidence = work.evidence;
  }
  if (work.staging) {
    D3D11_TEXTURE2D_DESC staging_desc = {};
    work.staging->GetDesc(&staging_desc);
    ComPtr<ID3D11Device> staging_device;
    work.staging->GetDevice(&staging_device);
    if (staging_device.Get() != device.Get() || staging_desc.Format != desc.Format) {
      work.staging.Reset();
    }
  }
  if (!work.staging) {
    const D3D11_TEXTURE2D_DESC staging_desc{
        .Width = BODY_EXTENT, .Height = BODY_EXTENT, .MipLevels = 1, .ArraySize = 1, .Format = desc.Format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    device->CreateTexture2D(&staging_desc, nullptr, &work.staging);
  }
  if (work.staging) {
    for (UINT y = 0; y < BODY_GRID; ++y) {
      for (UINT x = 0; x < BODY_GRID; ++x) {
        const UINT left = region.x + ((2 * x + 1) * region.width) / (2 * BODY_GRID) - BODY_TILE / 2;
        const UINT top = region.y + ((2 * y + 1) * region.height) / (2 * BODY_GRID) - BODY_TILE / 2;
        const D3D11_BOX box{.left = left, .top = top, .front = 0, .right = left + BODY_TILE, .bottom = top + BODY_TILE, .back = 1};
        context->CopySubresourceRegion(work.staging.Get(), 0, x * BODY_TILE, y * BODY_TILE, 0,
                                       texture, resource.subresource, &box);
      }
    }
    work.pending = true;
  }
  {
    std::unique_lock lock(state.mutex);
    auto& slot = state.body_slots[slot_index];
    if (slot.evidence.sample != work.evidence.sample || !state.installed) return;
    if (work.pending) {
      ++state.bodies_pending;
      ++state.bodies_queued;
    }
    slot = std::move(work);
  }
}

inline bool ObserveCopy(ID3D11DeviceContext* context, ID3D11Resource* destination,
                        ID3D11Resource* source, UINT destination_subresource, UINT source_subresource,
                        const D3D11_BOX* source_box, bool whole_resource) {
  if (!state.installed || destination == nullptr || source == nullptr
      || (destination == source && (whole_resource || source_subresource == destination_subresource))) return false;
  const auto destination_handle = reinterpret_cast<uintptr_t>(destination);
  const auto source_handle = reinterpret_cast<uintptr_t>(source);
  if (!registry.HasBindings()) return false;
  const auto source_binding = registry.Inspect({.handle = source_handle, .subresource = source_subresource}, whole_resource);
  if (!source_binding
      && !registry.Inspect({.handle = destination_handle, .subresource = destination_subresource}, whole_resource)) return false;
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  D3D11_RESOURCE_DIMENSION source_kind = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  D3D11_RESOURCE_DIMENSION destination_kind = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  source->GetType(&source_kind);
  destination->GetType(&destination_kind);
  if (source_kind != D3D11_RESOURCE_DIMENSION_TEXTURE2D || destination_kind != source_kind) return false;
  D3D11_TEXTURE2D_DESC src = {}, dst = {};
  static_cast<ID3D11Texture2D*>(source)->GetDesc(&src);
  static_cast<ID3D11Texture2D*>(destination)->GetDesc(&dst);
  if (src.Format != dst.Format || src.SampleDesc.Count != dst.SampleDesc.Count
      || src.SampleDesc.Quality != dst.SampleDesc.Quality || dst.Usage == D3D11_USAGE_IMMUTABLE
      || dst.Usage == D3D11_USAGE_STAGING || src.MipLevels == 0 || dst.MipLevels == 0) return false;
  ComPtr<ID3D11Predicate> predicate;
  if (source_binding) {
    context->GetPredication(&predicate, nullptr);
  }
  // Submission of a predicated copy alone cannot establish that a known source was copied.
  bool associated = false;
  const auto transfer = [&](UINT destination_index, UINT source_index, UINT width, UINT height) {
    const Resource from{.handle = source_handle, .subresource = source_index};
    const Resource to{.handle = destination_handle, .subresource = destination_index};
    bool transferred = false;
    if (const auto known = predicate ? std::nullopt : registry.Inspect(from)) {
      const auto& region = known->visible;
      if (region.x <= width && region.y <= height
          && region.width <= width - region.x && region.height <= height - region.y) {
        transferred = registry.Transfer(from, to, region, true);
      }
    }
    if (transferred) {
      ++state.full_copies;
      associated = true;
      QueueBody(context, static_cast<ID3D11Texture2D*>(destination), to);
    } else {
      registry.Retire(to);
    }
  };
  if (whole_resource) {
    if (src.Width != dst.Width || src.Height != dst.Height || src.ArraySize != dst.ArraySize
        || src.MipLevels != dst.MipLevels) return false;
    if (!source_binding || predicate) {
      registry.RetireImage(destination_handle);
      return false;
    }
    for (UINT i = 0; i < src.MipLevels * src.ArraySize; ++i) {
      const UINT mip = i % src.MipLevels;
      transfer(i, i, (std::max)(src.Width >> mip, 1u), (std::max)(src.Height >> mip, 1u));
    }
    return associated;
  }
  if (source_subresource >= src.MipLevels * src.ArraySize
      || destination_subresource >= dst.MipLevels * dst.ArraySize) return false;
  const UINT source_mip = source_subresource % src.MipLevels;
  const UINT destination_mip = destination_subresource % dst.MipLevels;
  const UINT width = (std::max)(src.Width >> source_mip, 1u);
  const UINT height = (std::max)(src.Height >> source_mip, 1u);
  if (width != (std::max)(dst.Width >> destination_mip, 1u)
      || height != (std::max)(dst.Height >> destination_mip, 1u)) return false;
  if (source_box != nullptr && (source_box->left != 0 || source_box->top != 0 || source_box->front != 0 || source_box->right != width || source_box->bottom != height || source_box->back != 1)) return false;
  transfer(destination_subresource, source_subresource, width, height);
  return associated;
}

// Registration needs both callback addresses; each callback also refreshes
// the live peer entry because D3D11 can change the immediate dispatch table.
inline bool ObserveCopyContext(ID3D11DeviceContext* context);

struct EditedColorCopy {
  ID3D11DeviceContext* context;
  ID3D11Resource* destination;
  ID3D11Resource* source;
};
static thread_local const EditedColorCopy* edited_color_copy = nullptr;

template <size_t Index>
static void STDMETHODCALLTYPE CopyRegion(ID3D11DeviceContext* context, ID3D11Resource* destination,
                                         UINT destination_subresource, UINT x, UINT y, UINT z, ID3D11Resource* source, UINT source_subresource,
                                         const D3D11_BOX* source_box) {
  const auto* edited = edited_color_copy;
  const bool owned_edit = edited != nullptr && edited->context == context && edited->destination == destination
                          && edited->source == source && destination_subresource == 0 && source_subresource == 0
                          && x == 0 && y == 0 && z == 0 && source_box == nullptr;
  if (owned_edit) {
    edited_color_copy = nullptr;
  }
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT, UINT,
                                            ID3D11Resource*, UINT, const D3D11_BOX*);
  reinterpret_cast<Function>(state.methods[COPY_REGION][Index].real)(context, destination, destination_subresource, x, y, z,
                                                                     source, source_subresource, source_box);
  if (owned_edit) return;
  if (x == 0 && y == 0 && z == 0) {
    if (ObserveCopy(context, destination, source, destination_subresource, source_subresource, source_box, false)) {
      ObserveCopyContext(context);
    }
  }
}

template <size_t Index>
static void STDMETHODCALLTYPE CopyResource(ID3D11DeviceContext* context, ID3D11Resource* destination,
                                           ID3D11Resource* source) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
  reinterpret_cast<Function>(state.methods[COPY_RESOURCE][Index].real)(context, destination, source);
  if (ObserveCopy(context, destination, source, 0, 0, nullptr, true)) {
    ObserveCopyContext(context);
  }
}

inline bool ObserveCopyContext(ID3D11DeviceContext* context) {
  static const auto callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 2>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&CopyResource<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&CopyRegion<Index>)...}};
  }(std::make_index_sequence<METHOD_SLOTS>{});
  constexpr size_t COPY_RESOURCE_SLOT = 47, COPY_REGION_SLOT = 46;
  const auto table = *reinterpret_cast<void***>(context);
  const bool resource = AttachMethod(COPY_RESOURCE, table[COPY_RESOURCE_SLOT], callbacks[0]);
  const bool region = AttachMethod(COPY_REGION, table[COPY_REGION_SLOT], callbacks[1]);
  return resource && region;
}

inline std::optional<D3D11_TEXTURE2D_DESC> DescribeTexture2D(ID3D11Resource* resource) {
  if (resource == nullptr) return {};
  D3D11_RESOURCE_DIMENSION type{};
  resource->GetType(&type);
  if (type != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return {};
  D3D11_TEXTURE2D_DESC desc{};
  static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
  return desc;
}

inline std::optional<guides::Rect> TextureRegion(const D3D11_TEXTURE2D_DESC& desc, UINT subresource,
                                                 const D3D11_BOX* box = nullptr) {
  if (desc.MipLevels == 0 || subresource / desc.MipLevels >= desc.ArraySize) return {};
  const auto mip = subresource % desc.MipLevels;
  const auto width = (std::max)(1u, desc.Width >> mip);
  const auto height = (std::max)(1u, desc.Height >> mip);
  if (box == nullptr) return guides::Rect{.width = width, .height = height};
  if (box->front != 0 || box->back != 1 || box->left >= box->right || box->top >= box->bottom
      || box->right > width || box->bottom > height) return {};
  return guides::Rect{.x = box->left, .y = box->top, .width = box->right - box->left,
                      .height = box->bottom - box->top};
}

inline bool ObserveImmediateWrite(ID3D11DeviceContext* context) {
  return state.installed && registry.HasBindings() && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
}

inline void RetireCovered(Resource destination, const guides::Rect& written) {
  // A small UI write does not replace the underlying decoded image.
  if (const auto known = registry.Inspect(destination)) {
    const auto& visible = known->visible;
    if (written.x <= visible.x && written.y <= visible.y
        && written.x + written.width >= visible.x + visible.width
        && written.y + written.height >= visible.y + visible.height) {
      registry.Retire(destination);
    }
  }
}

inline bool KnownCopyFlags(UINT flags) {
  return flags == 0 || flags == D3D11_COPY_NO_OVERWRITE || flags == D3D11_COPY_DISCARD;
}

inline D3D11_FEATURE_DATA_D3D11_OPTIONS NativeWriteSupport(ID3D11DeviceContext* context) {
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  D3D11_FEATURE_DATA_D3D11_OPTIONS support{};
  if (device == nullptr
      || FAILED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &support, sizeof(support)))) return {};
  return support;
}

inline void ObserveTextureUpdate(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource,
                                 const D3D11_BOX* box, const void* bytes, UINT flags) {
  if (bytes == nullptr || !KnownCopyFlags(flags) || !ObserveImmediateWrite(context)) return;
  const Resource written{.handle = reinterpret_cast<uintptr_t>(resource), .subresource = subresource};
  if (!registry.Inspect(written, flags == D3D11_COPY_DISCARD)) return;
  const auto desc = DescribeTexture2D(resource);
  if (!desc || desc->Usage != D3D11_USAGE_DEFAULT || desc->SampleDesc.Count != 1
      || (desc->BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0) return;
  if (const auto region = TextureRegion(*desc, subresource, box)) {
    if (flags == D3D11_COPY_DISCARD && NativeWriteSupport(context).FlagsForUpdateAndCopySeenByDriver) {
      registry.RetireImage(written.handle);
    } else {
      RetireCovered(written, *region);
    }
  }
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE MediaMap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource,
                                          D3D11_MAP mode, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT,
                                                D3D11_MAPPED_SUBRESOURCE*);
  const auto result = reinterpret_cast<Function>(state.methods[MEDIA_MAP][Index].real)(
      context, resource, subresource, mode, flags, mapped);
  if (SUCCEEDED(result) && mode == D3D11_MAP_WRITE_DISCARD && ObserveImmediateWrite(context)) {
    const Resource written{.handle = reinterpret_cast<uintptr_t>(resource), .subresource = subresource};
    if (registry.Inspect(written)) {
      registry.Retire(written);
    }
  }
  return result;
}

template <size_t Index>
static void STDMETHODCALLTYPE MediaUpdate(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource,
                                          const D3D11_BOX* box, const void* bytes, UINT pitch, UINT slice_pitch) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*,
                                            const void*, UINT, UINT);
  reinterpret_cast<Function>(state.methods[MEDIA_UPDATE][Index].real)(
      context, resource, subresource, box, bytes, pitch, slice_pitch);
  ObserveTextureUpdate(context, resource, subresource, box, bytes, 0);
}

template <size_t Index>
static void STDMETHODCALLTYPE MediaUpdate1(ID3D11DeviceContext1* context, ID3D11Resource* resource, UINT subresource,
                                           const D3D11_BOX* box, const void* bytes, UINT pitch, UINT slice_pitch, UINT flags) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*, UINT, const D3D11_BOX*,
                                            const void*, UINT, UINT, UINT);
  reinterpret_cast<Function>(state.methods[MEDIA_UPDATE1][Index].real)(
      context, resource, subresource, box, bytes, pitch, slice_pitch, flags);
  ObserveTextureUpdate(context, resource, subresource, box, bytes, flags);
}

template <size_t Index>
static void STDMETHODCALLTYPE MediaCopyRegion1(ID3D11DeviceContext1* context, ID3D11Resource* destination,
                                               UINT subresource, UINT x, UINT y, UINT z, ID3D11Resource* source,
                                               UINT source_subresource, const D3D11_BOX* box, UINT flags) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*, UINT, UINT, UINT, UINT,
                                            ID3D11Resource*, UINT, const D3D11_BOX*, UINT);
  reinterpret_cast<Function>(state.methods[MEDIA_COPY_REGION1][Index].real)(
      context, destination, subresource, x, y, z, source, source_subresource, box, flags);
  if (!KnownCopyFlags(flags) || z != 0 || !ObserveImmediateWrite(context)) return;

  const Resource written{.handle = reinterpret_cast<uintptr_t>(destination), .subresource = subresource};
  const Resource read{.handle = reinterpret_cast<uintptr_t>(source), .subresource = source_subresource};
  if (!registry.Inspect(written, flags == D3D11_COPY_DISCARD) && !registry.Inspect(read)) return;
  const auto src = DescribeTexture2D(source);
  const auto dst = DescribeTexture2D(destination);
  if (!src || !dst || src->Format != dst->Format || src->SampleDesc.Count != dst->SampleDesc.Count
      || src->SampleDesc.Quality != dst->SampleDesc.Quality || dst->Usage == D3D11_USAGE_IMMUTABLE
      || dst->Usage == D3D11_USAGE_STAGING) return;
  const auto from = TextureRegion(*src, source_subresource, box);
  const auto to = TextureRegion(*dst, subresource);
  if (!from || !to || x > to->width || y > to->height || from->width > to->width - x || from->height > to->height - y) return;

  const bool same_subresource = (read == written);
  D3D11_FEATURE_DATA_D3D11_OPTIONS support{};
  if (same_subresource || flags == D3D11_COPY_DISCARD) {
    support = NativeWriteSupport(context);
  }
  const bool discard = flags == D3D11_COPY_DISCARD && support.FlagsForUpdateAndCopySeenByDriver;
  // With no CopyWithOverlap support the runtime drops same-subresource copies even with disjoint boxes.
  if (same_subresource && (!support.CopyWithOverlap || (!discard && x == from->x && y == from->y))) return;
  const auto full_source = TextureRegion(*src, source_subresource);
  if (!full_source || (src->SampleDesc.Count > 1 && (box != nullptr || x != 0 || y != 0 || *full_source != *to))) return;

  if (discard) {
    registry.RetireImage(written.handle);
  }
  if (x == 0 && y == 0 && *from == *full_source && *full_source == *to) {
    if (ObserveCopy(context, destination, source, subresource, source_subresource, box, false)) {
      ObserveCopyContext(context);
    }
  } else if (!discard) {
    RetireCovered(written, {.x = x, .y = y, .width = from->width, .height = from->height});
  }
}

template <size_t Index>
static void STDMETHODCALLTYPE MediaDiscard(ID3D11DeviceContext1* context, ID3D11Resource* resource) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*);
  reinterpret_cast<Function>(state.methods[MEDIA_DISCARD][Index].real)(context, resource);
  if (!ObserveImmediateWrite(context)) return;
  const auto handle = reinterpret_cast<uintptr_t>(resource);
  if (!registry.Inspect({.handle = handle}, true)) return;
  if (const auto desc = DescribeTexture2D(resource); desc && (desc->Usage == D3D11_USAGE_DEFAULT || desc->Usage == D3D11_USAGE_DYNAMIC)
      && NativeWriteSupport(context).DiscardAPIsSeenByDriver) {
    registry.RetireImage(handle);
  }
}

inline void ObserveColorClear(ID3D11DeviceContext* context, ID3D11RenderTargetView* view,
                              const D3D11_RECT* rects, UINT rect_count) {
  if (!state.installed || view == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
      || !registry.HasBindings()) return;
  ComPtr<ID3D11Resource> resource;
  ComPtr<ID3D11Texture2D> texture;
  view->GetResource(&resource);
  if (!resource || FAILED(resource.As(&texture))) return;
  const auto handle = reinterpret_cast<uintptr_t>(texture.Get());
  D3D11_RENDER_TARGET_VIEW_DESC target{};
  view->GetDesc(&target);
  UINT mip = 0, first_layer = 0, layers = 1;
  switch (target.ViewDimension) {
    case D3D11_RTV_DIMENSION_TEXTURE2D:
      mip = target.Texture2D.MipSlice;
      break;
    case D3D11_RTV_DIMENSION_TEXTURE2DARRAY:
      mip = target.Texture2DArray.MipSlice;
      first_layer = target.Texture2DArray.FirstArraySlice;
      layers = target.Texture2DArray.ArraySize;
      break;
    case D3D11_RTV_DIMENSION_TEXTURE2DMS:
      break;
    case D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY:
      first_layer = target.Texture2DMSArray.FirstArraySlice;
      layers = target.Texture2DMSArray.ArraySize;
      break;
    default:
      return;
  }
  D3D11_TEXTURE2D_DESC shape{};
  texture->GetDesc(&shape);
  if (mip >= shape.MipLevels || first_layer >= shape.ArraySize) return;
  layers = (std::min)(layers, shape.ArraySize - first_layer);
  if (rects == nullptr && layers > 1) {
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (device && device->GetFeatureLevel() <= D3D_FEATURE_LEVEL_9_3) layers = 1;
  }
  for (UINT layer = 0; layer < layers; ++layer) {
    const Resource output{.handle = handle, .subresource = D3D11CalcSubresource(mip, first_layer + layer, shape.MipLevels)};
    const auto known = registry.Inspect(output);
    if (!known) continue;
    // A full overwrite invalidates the body, while subtitle and menu rectangles
    // leave the still-visible video paired to the original sample.
    if (rects == nullptr || std::ranges::any_of(std::span(rects, rect_count), [&](const D3D11_RECT& rect) {
          const auto region = known->visible;
          return rect.left <= static_cast<int64_t>(region.x) && rect.top <= static_cast<int64_t>(region.y)
                 && rect.right >= (static_cast<int64_t>(region.x) + region.width)
                 && rect.bottom >= (static_cast<int64_t>(region.y) + region.height);
        })) {
      registry.Retire(output);
    }
  }
}

template <size_t Index>
static void STDMETHODCALLTYPE ClearTarget(ID3D11DeviceContext* context, ID3D11RenderTargetView* view, const FLOAT color[4]) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT[4]);
  reinterpret_cast<Function>(state.methods[CLEAR_TARGET][Index].real)(context, view, color);
  if (color != nullptr) {
    ObserveColorClear(context, view, nullptr, 0);
  }
}

template <size_t Index>
static void STDMETHODCALLTYPE ClearView(ID3D11DeviceContext1* context, ID3D11View* view, const FLOAT color[4],
                                        const D3D11_RECT* rects, UINT rect_count) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11View*, const FLOAT[4], const D3D11_RECT*, UINT);
  reinterpret_cast<Function>(state.methods[CLEAR_VIEW][Index].real)(context, view, color, rects, rect_count);
  if (!state.installed || view == nullptr || color == nullptr
      || !registry.HasBindings() || (rects == nullptr && rect_count != 0)) return;
  ComPtr<ID3D11RenderTargetView> target;
  if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&target)))) {
    ObserveColorClear(context, target.Get(), rects, rect_count);
  }
}

// Registration needs the native binding callbacks; they re-enter it only
// when the native call exposes a different dispatch.
inline bool ObserveGraphicsContext(ID3D11DeviceContext* context, bool initialize_device = false);

constexpr size_t VERTEX_SHADER_SLOT = 11, DRAW_INSTANCED_SLOT = 21, VIEWPORTS_SLOT = 44;

inline void RefreshGraphicsAfterBinding(ID3D11DeviceContext* context, std::atomic<void*>* known_draw) noexcept {
  if (!state.installed || !registry.HasBindings()) return;
  const auto native_draw = (*reinterpret_cast<void***>(context))[DRAW_INSTANCED_SLOT];
  if (known_draw->load(std::memory_order_acquire) == native_draw || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  // The first state bind can replace the entries after the protected Present
  // boundary. ReShade binds the vertex pipeline before its viewports.
  try {
    ObserveGraphicsContext(context);
    known_draw->store(native_draw, std::memory_order_release);
  } catch (...) {
    ++state.hook_failures;
  }
}

template <size_t Index>
static void STDMETHODCALLTYPE SetMediaViewports(ID3D11DeviceContext* context, UINT count, const D3D11_VIEWPORT* viewports) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
  reinterpret_cast<Function>(state.methods[GRAPHICS_VIEWPORTS][Index].real)(context, count, viewports);
  RefreshGraphicsAfterBinding(context, &state.binding_draw_targets[0][Index]);
}

template <size_t Index>
static void STDMETHODCALLTYPE SetMediaVertexShader(ID3D11DeviceContext* context, ID3D11VertexShader* shader,
                                                  ID3D11ClassInstance* const* instances, UINT count) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11VertexShader*, ID3D11ClassInstance* const*, UINT);
  reinterpret_cast<Function>(state.methods[GRAPHICS_VERTEX_SHADER][Index].real)(context, shader, instances, count);
  RefreshGraphicsAfterBinding(context, &state.binding_draw_targets[1][Index]);
}


inline bool ObserveGraphicsContext(ID3D11DeviceContext* context, bool initialize_device) {
  constexpr size_t COPY_REGION1_SLOT = 115, UPDATE1_SLOT = 116, DISCARD_SLOT = 117, CLEAR_VIEW_SLOT = 132;
  ComPtr<ID3D11DeviceContext1> context1;
  context->QueryInterface(IID_PPV_ARGS(&context1));
  const auto table = *reinterpret_cast<void***>(context);
  const auto table1 = context1 ? *reinterpret_cast<void***>(context1.Get()) : nullptr;
  const GraphicsDispatch dispatch{
      .copy_resource = table[47], .copy_region = table[46], .clear_target = table[50],
      .clear_view = (table1 ? table1[CLEAR_VIEW_SLOT] : nullptr), .map = table[14], .update = table[48],
      .copy_region1 = (table1 ? table1[COPY_REGION1_SLOT] : nullptr),
      .update1 = (table1 ? table1[UPDATE1_SLOT] : nullptr), .discard = (table1 ? table1[DISCARD_SLOT] : nullptr),
      .set_viewports = table[VIEWPORTS_SLOT], .set_vertex_shader = table[VERTEX_SHADER_SLOT]};
  if (!initialize_device) {
    // Native D3D11 changes these entries in place, including when ReShade
    // enters multithread protection for Present. The table address can stay put.
    std::shared_lock lock(state.hooks_mutex);
    const auto known = std::ranges::find(state.graphics_dispatches, dispatch, &GraphicsRegistration::dispatch);
    if (known != state.graphics_dispatches.end()) return known->installed;
  }
  bool success = ObserveCopyContext(context);
  static const auto write_callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 5>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&MediaMap<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&MediaUpdate<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&MediaCopyRegion1<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&MediaUpdate1<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&MediaDiscard<Index>)...}};
  }(std::make_index_sequence<METHOD_SLOTS>{});
  success &= AttachMethod(MEDIA_MAP, dispatch.map, write_callbacks[0]);
  success &= AttachMethod(MEDIA_UPDATE, dispatch.update, write_callbacks[1]);
  if (context1 != nullptr) {
    success &= AttachMethod(MEDIA_COPY_REGION1, dispatch.copy_region1, write_callbacks[2]);
    success &= AttachMethod(MEDIA_UPDATE1, dispatch.update1, write_callbacks[3]);
    success &= AttachMethod(MEDIA_DISCARD, dispatch.discard, write_callbacks[4]);
  }
  static const auto clear_callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 2>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&ClearTarget<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&ClearView<Index>)...}};
  }(std::make_index_sequence<METHOD_SLOTS>{});
  {
    static const auto binding_callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
      return std::array<std::array<void*, sizeof...(Index)>, 2>{
          std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SetMediaViewports<Index>)...},
          std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SetMediaVertexShader<Index>)...}};
    }(std::make_index_sequence<METHOD_SLOTS>{});
    success &= AttachMethod(GRAPHICS_VIEWPORTS, dispatch.set_viewports, binding_callbacks[0]);
    success &= AttachMethod(GRAPHICS_VERTEX_SHADER, dispatch.set_vertex_shader, binding_callbacks[1]);
  }
  success &= AttachMethod(CLEAR_TARGET, dispatch.clear_target, clear_callbacks[0]);
  if (dispatch.clear_view != nullptr) {
    success &= AttachMethod(CLEAR_VIEW, dispatch.clear_view, clear_callbacks[1]);
  }
  {
    std::unique_lock lock(state.hooks_mutex);
    if (!state.installed) return false;
    const auto known = std::ranges::find(state.graphics_dispatches, dispatch, &GraphicsRegistration::dispatch);
    if (known != state.graphics_dispatches.end()) {
      known->installed = success;
    } else {
      // Keep the result even for a refused target; do not retry Detours in
      // every Present. The next explicit device registration may retry.
      state.graphics_dispatches[state.next_graphics_dispatch++ % state.graphics_dispatches.size()] = {dispatch, success};
    }
  }
  return success;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE VideoProcessorBlt(ID3D11VideoContext* context, ID3D11VideoProcessor* processor,
                                                   ID3D11VideoProcessorOutputView* output_view, UINT frame, UINT stream_count,
                                                   const D3D11_VIDEO_PROCESSOR_STREAM* streams) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(ID3D11VideoContext*, ID3D11VideoProcessor*,
                                               ID3D11VideoProcessorOutputView*, UINT, UINT, const D3D11_VIDEO_PROCESSOR_STREAM*);
  const auto hr = reinterpret_cast<Function>(state.methods[VIDEO_BLT][Index].real)(context, processor, output_view,
                                                                                   frame, stream_count, streams);
  if (!state.installed || FAILED(hr) || output_view == nullptr || output_view == early_dx11::private_output) {
    return hr;
  }
  auto* transfer = (hr == S_OK ? source_authority::TransferScope::Current() : nullptr);
  if (transfer != nullptr && std::exchange(transfer->saw_video_blt, true)) {
    // More than one successful video write cannot attest this conversion.
    transfer->video_conversion.reset();
    transfer = nullptr;
  }
  ComPtr<ID3D11Resource> output_resource;
  ComPtr<ID3D11Texture2D> output_texture;
  output_view->GetResource(&output_resource);
  if (FAILED(output_resource.As(&output_texture))) return hr;
  D3D11_TEXTURE2D_DESC output_desc = {};
  output_texture->GetDesc(&output_desc);
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_view_desc = {};
  output_view->GetDesc(&output_view_desc);
  Resource output{.handle = reinterpret_cast<uintptr_t>(output_texture.Get())};
  if (output_view_desc.ViewDimension == D3D11_VPOV_DIMENSION_TEXTURE2D) {
    output.subresource = output_view_desc.Texture2D.MipSlice;
  } else if (output_view_desc.ViewDimension == D3D11_VPOV_DIMENSION_TEXTURE2DARRAY
             && output_view_desc.Texture2DArray.ArraySize == 1) {
    output.subresource = D3D11CalcSubresource(output_view_desc.Texture2DArray.MipSlice,
                                              output_view_desc.Texture2DArray.FirstArraySlice, output_desc.MipLevels);
  } else {
    return hr;
  }
  const D3D11_VIDEO_PROCESSOR_STREAM* body = nullptr;
  UINT body_index = 0;
  for (UINT index = 0; index < stream_count; ++index) {
    if (!streams[index].Enable) continue;
    if (body != nullptr) {
      registry.Retire(output);
      return hr;
    }
    body = &streams[index];
    body_index = index;
  }
  if (body == nullptr || body->pInputSurface == nullptr) {
    registry.Retire(output);
    return hr;
  }
  BOOL alpha_enabled = FALSE;
  FLOAT alpha = 1.f;
  context->VideoProcessorGetStreamAlpha(processor, body_index, &alpha_enabled, &alpha);
  if (alpha_enabled && alpha < 1.f) {
    registry.Retire(output);
    return hr;
  }
  BOOL enabled = FALSE;
  RECT rectangle = {};
  context->VideoProcessorGetStreamDestRect(processor, body_index, &enabled, &rectangle);
  if (!enabled) rectangle = {0, 0, static_cast<LONG>(output_desc.Width), static_cast<LONG>(output_desc.Height)};
  BOOL target_enabled = FALSE;
  RECT target = {};
  context->VideoProcessorGetOutputTargetRect(processor, &target_enabled, &target);
  if (target_enabled) {
    rectangle.left = (std::max)(rectangle.left, target.left);
    rectangle.top = (std::max)(rectangle.top, target.top);
    rectangle.right = (std::min)(rectangle.right, target.right);
    rectangle.bottom = (std::min)(rectangle.bottom, target.bottom);
  }
  rectangle.left = (std::max)(0L, rectangle.left);
  rectangle.top = (std::max)(0L, rectangle.top);
  rectangle.right = (std::min)(static_cast<LONG>(output_desc.Width), rectangle.right);
  rectangle.bottom = (std::min)(static_cast<LONG>(output_desc.Height), rectangle.bottom);
  if (rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top) {
    registry.Retire(output);
    return hr;
  }
  ComPtr<ID3D11Resource> input_resource;
  ComPtr<ID3D11Texture2D> input_texture;
  body->pInputSurface->GetResource(&input_resource);
  if (FAILED(input_resource.As(&input_texture))) {
    registry.Retire(output);
    return hr;
  }
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_view = {};
  D3D11_TEXTURE2D_DESC input_desc = {};
  body->pInputSurface->GetDesc(&input_view);
  input_texture->GetDesc(&input_desc);
  if (input_view.ViewDimension != D3D11_VPIV_DIMENSION_TEXTURE2D) {
    registry.Retire(output);
    return hr;
  }
  const Resource input{.handle = reinterpret_cast<uintptr_t>(input_texture.Get()),
                       .subresource = D3D11CalcSubresource(input_view.Texture2D.MipSlice,
                                                           input_view.Texture2D.ArraySlice, input_desc.MipLevels)};
  if (transfer != nullptr && processor != nullptr && body->PastFrames == 0 && body->FutureFrames == 0
      && body->pInputSurfaceRight == nullptr) {
    ComPtr<ID3D11VideoContext1> video;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&video)))) {
      D3D11_VIDEO_FRAME_FORMAT scan{};
      D3D11_VIDEO_PROCESSOR_ROTATION rotation{};
      BOOL rotated = FALSE, mirrored = FALSE, mirror_h = FALSE, mirror_v = FALSE;
      BOOL source_enabled = FALSE, aspect_enabled = FALSE;
      RECT source_rect{};
      DXGI_RATIONAL source_aspect{}, output_aspect{};
      context->VideoProcessorGetStreamFrameFormat(processor, body_index, &scan);
      context->VideoProcessorGetStreamSourceRect(processor, body_index, &source_enabled, &source_rect);
      context->VideoProcessorGetStreamPixelAspectRatio(processor, body_index, &aspect_enabled, &source_aspect, &output_aspect);
      context->VideoProcessorGetStreamRotation(processor, body_index, &rotated, &rotation);
      video->VideoProcessorGetStreamMirror(processor, body_index, &mirrored, &mirror_h, &mirror_v);
      const auto width = static_cast<LONG>((std::max)(input_desc.Width >> input_view.Texture2D.MipSlice, 1u));
      const auto height = static_cast<LONG>((std::max)(input_desc.Height >> input_view.Texture2D.MipSlice, 1u));
      if (scan == D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE && (!rotated || rotation == D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY)
          && (!mirrored || (!mirror_h && !mirror_v))
          && (!aspect_enabled || (source_aspect.Numerator != 0 && source_aspect.Numerator == source_aspect.Denominator
                                  && output_aspect.Numerator != 0 && output_aspect.Numerator == output_aspect.Denominator))
          && (!source_enabled || (source_rect.left == 0 && source_rect.top == 0
                                  && source_rect.right == width && source_rect.bottom == height))
          && rectangle.left == 0 && rectangle.top == 0 && rectangle.right == width && rectangle.bottom == height) {
        DXGI_COLOR_SPACE_TYPE in_space = DXGI_COLOR_SPACE_CUSTOM, out_space = DXGI_COLOR_SPACE_CUSTOM;
        video->VideoProcessorGetStreamColorSpace1(processor, body_index, &in_space);
        video->VideoProcessorGetOutputColorSpace1(processor, &out_space);
        ComPtr<ID3D11Device> from_device, to_device;
        input_texture->GetDevice(&from_device);
        output_texture->GetDevice(&to_device);
        transfer->video_conversion = source_authority::VideoConversionObservation{
            .input = {.texture = input.handle, .device = reinterpret_cast<uintptr_t>(from_device.Get()),
                      .subresource = input.subresource},
            .output = {.texture = output.handle, .device = reinterpret_cast<uintptr_t>(to_device.Get()),
                       .subresource = output.subresource},
            .format = {.processor = reinterpret_cast<uintptr_t>(processor),
                       .input_space = static_cast<uint32_t>(in_space),
                       .output_space = static_cast<uint32_t>(out_space)}};
      }
    }
  }
  if (registry.Transfer(input, output, {.x = static_cast<uint32_t>(rectangle.left), .y = static_cast<uint32_t>(rectangle.top), .width = static_cast<uint32_t>(rectangle.right - rectangle.left), .height = static_cast<uint32_t>(rectangle.bottom - rectangle.top)}, true)) {
    ++state.video_blits;
    ComPtr<ID3D11DeviceContext> immediate;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&immediate))) && immediate->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      ObserveCopyContext(immediate.Get());
      QueueBody(immediate.Get(), output_texture.Get(), output);
    }
  }
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE DecoderBeginFrame(ID3D11VideoContext* context, ID3D11VideoDecoder* decoder,
                                                   ID3D11VideoDecoderOutputView* output_view, UINT key_size, const void* key) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(ID3D11VideoContext*, ID3D11VideoDecoder*,
                                               ID3D11VideoDecoderOutputView*, UINT, const void*);
  const auto hr = reinterpret_cast<Function>(state.methods[DECODER_BEGIN][Index].real)(context, decoder, output_view, key_size, key);
  if (!state.installed || FAILED(hr) || output_view == nullptr) return hr;
  ComPtr<ID3D11Resource> resource;
  ComPtr<ID3D11Texture2D> texture;
  output_view->GetResource(&resource);
  if (FAILED(resource.As(&texture))) return hr;
  D3D11_TEXTURE2D_DESC desc = {};
  D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC view = {};
  texture->GetDesc(&desc);
  output_view->GetDesc(&view);
  if (view.ViewDimension != D3D11_VDOV_DIMENSION_TEXTURE2D) return hr;
  static const auto callbacks = []<size_t... Slot>(std::index_sequence<Slot...>) {
    return std::array<void*, sizeof...(Slot)>{reinterpret_cast<void*>(&Release<Slot>)...};
  }(std::make_index_sequence<internal::METHOD_SLOTS>{});
  AttachMethod(RELEASE, (*reinterpret_cast<void***>(decoder))[2], callbacks);
  const Resource decoded{.handle = reinterpret_cast<uintptr_t>(texture.Get()),
                         .subresource = D3D11CalcSubresource(0, view.Texture2D.ArraySlice, desc.MipLevels)};
  // The decoder may reuse this same array slice for a new picture. This is a
  // new write, unlike another GPU copy or subtitle composition of an old one.
  registry.Retire(decoded);
  std::unique_lock lock(state.mutex);
  std::erase_if(state.decoding, [&](const Decode& value) { return value.context == context && value.decoder == decoder; });
  state.decoding.push_back({.context = context, .decoder = decoder, .resource = decoded, .region = {.width = desc.Width, .height = desc.Height}});
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE DecoderEndFrame(ID3D11VideoContext* context, ID3D11VideoDecoder* decoder) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(ID3D11VideoContext*, ID3D11VideoDecoder*);
  const auto hr = reinterpret_cast<Function>(state.methods[DECODER_END][Index].real)(context, decoder);
  if (!state.installed) return hr;
  std::optional<Decode> submitted;
  {
    std::unique_lock lock(state.mutex);
    auto found = std::ranges::find_if(state.decoding, [&](const Decode& value) {
      return value.context == context && value.decoder == decoder;
    });
    if (found != state.decoding.end()) {
      submitted = *found;
      state.decoding.erase(found);
    }
  }
  if (SUCCEEDED(hr) && submitted) {
    // A native video-decoder output proves video source identity, but supplies
    // no presentation timestamp. Body evidence is still required at consumption.
    if (registry.Decoded(registry.Open(reinterpret_cast<uintptr_t>(decoder), 0), submitted->resource,
                         {.aperture = submitted->region}, true)) ++state.decoded_surfaces;
  }
  return hr;
}

}  // namespace internal

// The Present owner is delivering an edited version of this application's
// current color. Preserve its pending or published identity for this one copy;
// consuming the match before forwarding leaves reentrant writes independent.
inline void CopyEditedColor(ID3D11DeviceContext* context, ID3D11Resource* destination,
                            ID3D11Resource* source) noexcept {
  const internal::EditedColorCopy edit{.context = context, .destination = destination, .source = source};
  const auto* previous = std::exchange(internal::edited_color_copy, &edit);
  context->CopySubresourceRegion(destination, 0, 0, 0, 0, source, 0, nullptr);
  internal::edited_color_copy = previous;
}

// Observe the actual device's public video-context path. NV12 decode commonly
// reaches RGB through VideoProcessorBlt rather than a graphics Draw/Copy event.
inline bool ObserveDevice(ID3D11Device* device) {
  if (device == nullptr) return false;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11VideoContext> video_context;
  device->GetImmediateContext(&context);
  if (context == nullptr) return false;
  bool success = internal::ObserveGraphicsContext(context.Get(), true);
  if (FAILED(context.As(&video_context))) return success;
  static const auto callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&internal::VideoProcessorBlt<Index>)...};
  }(std::make_index_sequence<internal::METHOD_SLOTS>{});
  // ID3D11DeviceChild contributes slots 0-6; SDK ID3D11VideoContext puts
  // VideoProcessorBlt at 53. No private runtime fields are inspected.
  const auto table = *reinterpret_cast<void***>(video_context.Get());
  success &= internal::AttachMethod(internal::VIDEO_BLT, table[53], callbacks);
  static const auto begin_callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&internal::DecoderBeginFrame<Index>)...};
  }(std::make_index_sequence<internal::METHOD_SLOTS>{});
  static const auto end_callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&internal::DecoderEndFrame<Index>)...};
  }(std::make_index_sequence<internal::METHOD_SLOTS>{});
  success &= internal::AttachMethod(internal::DECODER_BEGIN, table[9], begin_callbacks);
  success &= internal::AttachMethod(internal::DECODER_END, table[10], end_callbacks);
  return success;
}

// The caller supplies the real native device. Queued body copies never block
// the game: an unfinished staging resource stays queued until a later poll.
inline uint32_t PollBody(ID3D11Device* device) {
  auto& state = internal::state;
  if (device == nullptr || !state.installed) return 0;
  const bool pending = state.bodies_pending.load(std::memory_order_acquire) != 0;
  if (!pending && !registry.HasBindings()) return 0;
  ComPtr<ID3D11DeviceContext> context;
  device->GetImmediateContext(&context);
  if (!context) return 0;
  // ReShade is already in the native protected dispatch here, before running
  // effects. Register only new entry sets; never change the app's protection.
  internal::ObserveGraphicsContext(context.Get());
  if (!pending) return 0;
  uint32_t published = 0;
  for (size_t i = 0; i < state.body_slots.size(); ++i) {
    internal::BodySlot work;
    {
      std::unique_lock lock(state.mutex);
      auto& slot = state.body_slots[i];
      if (!slot.pending || slot.busy || slot.device != reinterpret_cast<uintptr_t>(device)) continue;
      work = std::move(slot);
      slot.busy = true;
    }
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const auto hr = context->Map(work.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (SUCCEEDED(hr)) {
      const auto half = [](uint16_t bits) {
        const auto fraction = static_cast<float>(bits & 1023u);
        const int exponent = (bits >> 10u) & 31u;
        if (exponent == 31) return 0.f;
        const float magnitude = std::ldexp((exponent == 0 ? fraction : fraction + 1024.f),
                                           (exponent == 0 ? -24 : exponent - 25));
        return ((bits & 32768u) != 0 ? -magnitude : magnitude);
      };
      const bool rgb16 = work.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
      const bool rgb10 = work.format == DXGI_FORMAT_R10G10B10A2_UNORM;
      const bool rgba8 = work.format == DXGI_FORMAT_R8G8B8A8_UNORM
                         || work.format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || work.format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
      work.evidence.valid_mask = UINT64_MAX;
      for (UINT y = 0; y < internal::BODY_GRID; ++y) {
        for (UINT x = 0; x < internal::BODY_GRID; ++x) {
          float luminance = 0.f;
          for (UINT dy = 0; dy < internal::BODY_TILE; ++dy) {
            const auto* row = static_cast<const uint8_t*>(mapped.pData) + (y * internal::BODY_TILE + dy) * mapped.RowPitch;
            for (UINT dx = 0; dx < internal::BODY_TILE; ++dx) {
              const auto* pixel = row + (x * internal::BODY_TILE + dx) * (rgb16 ? 8 : 4);
              float r = 0.f, g = 0.f, b = 0.f;
              if (rgb16) {
                uint16_t rgb[4] = {};
                std::memcpy(rgb, pixel, sizeof(rgb));
                r = half(rgb[0]);
                g = half(rgb[1]);
                b = half(rgb[2]);
              } else if (rgb10) {
                uint32_t rgb = 0;
                std::memcpy(&rgb, pixel, sizeof(rgb));
                r = static_cast<float>(rgb & 1023u) / 1023.f;
                g = static_cast<float>((rgb >> 10u) & 1023u) / 1023.f;
                b = static_cast<float>((rgb >> 20u) & 1023u) / 1023.f;
              } else {
                r = pixel[rgba8 ? 0 : 2] / 255.f;
                g = pixel[1] / 255.f;
                b = pixel[rgba8 ? 2 : 0] / 255.f;
              }
              const float value = (std::max)(.2126f * r + .7152f * g + .0722f * b, 0.f);
              luminance += (rgb16 ? value / (1.f + value) : value);
            }
          }
          work.evidence.luminance[y * internal::BODY_GRID + x] = luminance / (internal::BODY_TILE * internal::BODY_TILE);
        }
      }
      context->Unmap(work.staging.Get(), 0);
    }
    {
      std::unique_lock lock(state.mutex);
      auto& slot = state.body_slots[i];
      if (slot.evidence.sample != work.evidence.sample || !state.installed) continue;
      work.pending = hr == DXGI_ERROR_WAS_STILL_DRAWING;
      if (!work.pending) {
        --state.bodies_pending;
        if (SUCCEEDED(hr) && registry.ObserveBody(work.resource, work.evidence)) {
          ++state.bodies_read;
          ++published;
        }
      }
      slot = std::move(work);
    }
  }
  return published;
}

inline void RetireBodyDevice(ID3D11Device* device) {
  const auto handle = reinterpret_cast<uintptr_t>(device);
  auto& state = internal::state;
  decltype(state.body_slots) retired;
  {
    std::unique_lock lock(state.mutex);
    for (size_t i = 0; i < state.body_slots.size(); ++i) {
      auto& slot = state.body_slots[i];
      if (slot.device != handle) continue;
      if (slot.pending) {
        --state.bodies_pending;
      }
      retired[i] = std::exchange(slot, {});
    }
  }
}

namespace internal {

inline std::optional<StreamType> ReadType(IMFSourceReader* reader, DWORD stream) {
  ComPtr<IMFMediaType> type;
  GUID major = {};
  if (FAILED(reader->GetCurrentMediaType(stream, &type)) || FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &major))) {
    return std::nullopt;
  }
  StreamType result{.stream = stream, .video = major == MFMediaType_Video, .audio = major == MFMediaType_Audio};
  if (!result.video) return result;
  auto& geometry = result.geometry;
  MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &geometry.aperture.width, &geometry.aperture.height);
  MFVideoArea aperture = {};
  UINT32 bytes = 0;
  if (SUCCEEDED(type->GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<UINT8*>(&aperture),
                              sizeof(aperture), &bytes))
      && bytes == sizeof(aperture)
      && aperture.Area.cx > 0 && aperture.Area.cy > 0 && aperture.OffsetX.value >= 0 && aperture.OffsetY.value >= 0) {
    geometry.aperture = {.x = static_cast<uint32_t>(aperture.OffsetX.value),
                         .y = static_cast<uint32_t>(aperture.OffsetY.value),
                         .width = static_cast<uint32_t>(aperture.Area.cx),
                         .height = static_cast<uint32_t>(aperture.Area.cy)};
    geometry.aperture_fraction_x = static_cast<float>(aperture.OffsetX.fract) / 65536.f;
    geometry.aperture_fraction_y = static_cast<float>(aperture.OffsetY.fract) / 65536.f;
  }
  type->GetUINT32(MF_MT_VIDEO_ROTATION, &geometry.rotation);
  return result;
}

inline void ObserveSample(const ReaderToken& token, DWORD stream, DWORD flags, LONGLONG timestamp,
                          IMFSample* sample, const StreamType* type, bool timestamp_valid) {
  if ((flags & MF_SOURCE_READERF_STREAMTICK) != 0) ++state.stream_ticks;
  if (sample == nullptr || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_STREAMTICK)) != 0
      || (type != nullptr && !type->video) || token.lifetime == 0) return;
  Metadata metadata;
  if (type != nullptr) metadata = type->geometry;
  LONGLONG sample_time = 0;
  const bool sample_time_valid = SUCCEEDED(sample->GetSampleTime(&sample_time));
  metadata.public_pts = sample_time_valid || timestamp_valid;
  metadata.time = {.ticks = (sample_time_valid ? sample_time : timestamp),
                   .numerator = 1,
                   .denominator = 10'000'000,
                   .kind = guides::ClockKind::MEDIA_PTS};
  LONGLONG duration = 0;
  if (SUCCEEDED(sample->GetSampleDuration(&duration)) && duration > 0) metadata.duration_100ns = duration;
  UINT32 discontinuity = FALSE;
  sample->GetUINT32(MFSampleExtension_Discontinuity, &discontinuity);
  metadata.discontinuity = discontinuity != FALSE || (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0;
  DWORD buffers = 0;
  if (FAILED(sample->GetBufferCount(&buffers))) return;
  std::vector<Resource> resources;
  resources.reserve(buffers);
  for (DWORD i = 0; i < buffers; ++i) {
    ComPtr<IMFMediaBuffer> buffer;
    ComPtr<IMFDXGIBuffer> dxgi;
    if (FAILED(sample->GetBufferByIndex(i, &buffer)) || FAILED(buffer.As(&dxgi))) continue;
    UINT subresource = 0;
    if (FAILED(dxgi->GetSubresourceIndex(&subresource))) continue;
    ComPtr<ID3D11Texture2D> texture11;
    ComPtr<ID3D12Resource> texture12;
    Resource resource{.subresource = subresource};
    uint32_t width = 0, height = 0;
    if (SUCCEEDED(dxgi->GetResource(IID_PPV_ARGS(&texture11)))) {
      resource.handle = reinterpret_cast<uintptr_t>(texture11.Get());
      ComPtr<ID3D11Device> video_device;
      texture11->GetDevice(&video_device);
      ObserveDevice(video_device.Get());
      D3D11_TEXTURE2D_DESC desc = {};
      texture11->GetDesc(&desc);
      const UINT mip = subresource % (std::max)(desc.MipLevels, 1u);
      width = (std::max)(desc.Width >> mip, 1u);
      height = (std::max)(desc.Height >> mip, 1u);
    } else if (SUCCEEDED(dxgi->GetResource(IID_PPV_ARGS(&texture12)))) {
      const auto desc = texture12->GetDesc();
      if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) continue;
      resource.handle = reinterpret_cast<uintptr_t>(texture12.Get());
      const UINT mip = subresource % (std::max)(static_cast<UINT>(desc.MipLevels), 1u);
      width = (std::max)(static_cast<uint32_t>(desc.Width) >> mip, 1u);
      height = (std::max)(desc.Height >> mip, 1u);
    }
    if (!resource) continue;
    if (metadata.aperture.width == 0 || metadata.aperture.height == 0
        || metadata.aperture.x > width || metadata.aperture.y > height
        || metadata.aperture.width > width - metadata.aperture.x
        || metadata.aperture.height > height - metadata.aperture.y) {
      metadata.aperture = {.width = width, .height = height};
      metadata.aperture_fraction_x = 0.f;
      metadata.aperture_fraction_y = 0.f;
    }
    resources.push_back(resource);
  }
  if (resources.empty()) return;
  UINT64 decode_timestamp = 0;
  if (metadata.public_pts && SUCCEEDED(sample->GetUINT64(MFSampleExtension_DecodeTimestamp, &decode_timestamp))) {
    metadata.decode_timestamp_100ns = decode_timestamp;
  }
  std::shared_lock lock(state.mutex);
  if (!state.installed || !std::ranges::any_of(state.readers, [&](const Reader& reader) { return reader.token == token; })) return;
  // A completed sample can only publish into the exact reader lifetime/revision
  // that requested it. A flush, seek or reused address cannot adopt it later.
  const auto source = registry.Open(token.address, stream, token.lifetime);
  if (registry.Decoded(source, resources, metadata)) {
    ++state.samples;
    state.surfaces += resources.size();
  }
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE ReadSample(IMFSourceReader* reader, DWORD stream, DWORD control,
                                            DWORD* actual_stream, DWORD* flags, LONGLONG* timestamp, IMFSample** sample) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFSourceReader*, DWORD, DWORD, DWORD*, DWORD*, LONGLONG*, IMFSample**);
  const auto real = reinterpret_cast<Function>(state.methods[READ_SAMPLE][Index].real);
  if (!state.installed) return real(reader, stream, control, actual_stream, flags, timestamp, sample);
  const auto token = GetReaderToken(reader);
  if (token.lifetime == 0) return real(reader, stream, control, actual_stream, flags, timestamp, sample);
  uint64_t request_id = 0;
  if (token.asynchronous && actual_stream == nullptr && flags == nullptr && timestamp == nullptr && sample == nullptr) {
    Request request{.stream = stream};
    constexpr auto first_video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    constexpr auto first_audio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    constexpr auto any_stream = static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM);
    if (stream == first_video || stream == first_audio || stream == any_stream) {
      for (DWORD index = 0; index < first_video; ++index) {
        auto type = ReadType(reader, index);
        if (!type.has_value()) break;
        if (stream == any_stream) {
          request.types.push_back(std::move(*type));
        } else if ((stream == first_video ? type->video : type->audio)) {
          request.stream = index;
          request.types.push_back(std::move(*type));
          break;
        }
      }
    } else if (auto type = ReadType(reader, stream)) {
      request.types.push_back(std::move(*type));
    }
    std::unique_lock lock(state.mutex);
    auto entry = std::ranges::find(state.readers, token, &Reader::token);
    if (entry != state.readers.end() && UnambiguousCallback(entry->callback) == &*entry) {
      request_id = ++state.next_request;
      request.id = request_id;
      entry->pending.push_back(std::move(request));
    }
  }
  const auto hr = real(reader, stream, control, actual_stream, flags, timestamp, sample);
  if (FAILED(hr) && request_id != 0) {
    std::unique_lock lock(state.mutex);
    const auto entry = std::ranges::find(state.readers, token, &Reader::token);
    if (entry != state.readers.end()) {
      std::erase_if(entry->pending, [request_id](const Request& request) { return request.id == request_id; });
    }
  } else if (!token.asynchronous && SUCCEEDED(hr) && sample != nullptr && flags != nullptr) {
    const auto delivered_stream = (actual_stream != nullptr ? *actual_stream : stream);
    const auto type = (*sample != nullptr ? ReadType(reader, delivered_stream) : std::nullopt);
    ObserveSample(token, delivered_stream, *flags, (timestamp != nullptr ? *timestamp : 0),
                  *sample, (type ? &*type : nullptr), timestamp != nullptr);
  }
  return hr;
}

inline void Discontinue(const ReaderToken& token) {
  std::unique_lock lock(state.mutex);
  const auto reader = std::ranges::find(state.readers, token, &Reader::token);
  if (reader != state.readers.end()) {
    ++reader->token.revision;
    reader->pending.clear();
    registry.Reset(token.address, token.lifetime);
  }
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE Seek(IMFSourceReader* reader, REFGUID format, REFPROPVARIANT position) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFSourceReader*, REFGUID, REFPROPVARIANT);
  const auto token = (state.installed ? GetReaderToken(reader) : ReaderToken{});
  const auto hr = reinterpret_cast<Function>(state.methods[SEEK][Index].real)(reader, format, position);
  if (token.lifetime != 0 && SUCCEEDED(hr)) Discontinue(token);
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE Flush(IMFSourceReader* reader, DWORD stream) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFSourceReader*, DWORD);
  const auto token = (state.installed ? GetReaderToken(reader) : ReaderToken{});
  const auto hr = reinterpret_cast<Function>(state.methods[FLUSH][Index].real)(reader, stream);
  // In asynchronous mode the application resumes on OnFlush, not when the
  // Flush request returns. Invalidate before forwarding that real completion.
  if (token.lifetime != 0 && !token.observe_flush && SUCCEEDED(hr)) Discontinue(token);
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE OnReadSample(IMFSourceReaderCallback* callback, HRESULT status,
                                              DWORD stream, DWORD flags, LONGLONG timestamp, IMFSample* sample) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFSourceReaderCallback*, HRESULT, DWORD, DWORD, LONGLONG, IMFSample*);
  ReaderToken token;
  std::optional<StreamType> type;
  if (state.installed) {
    std::unique_lock lock(state.mutex);
    const auto reader = UnambiguousCallback(reinterpret_cast<uintptr_t>(callback));
    if (reader != nullptr) {
      constexpr auto any_stream = static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM);
      const auto request = std::ranges::find_if(reader->pending, [&](const Request& value) {
        return FAILED(status) || value.stream == stream || value.stream == any_stream;
      });
      if (request != reader->pending.end()) {
        token = reader->token;
        const auto stored = std::ranges::find(request->types, stream, &StreamType::stream);
        if (stored != request->types.end() && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) == 0) {
          type = *stored;
        }
        reader->pending.erase(request);
      }
    }
  }
  if (token.lifetime != 0 && SUCCEEDED(status)) {
    ObserveSample(token, stream, flags, timestamp, sample, (type ? &*type : nullptr), true);
  }
  return reinterpret_cast<Function>(state.methods[READ_CALLBACK][Index].real)(callback, status, stream, flags, timestamp, sample);
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE OnFlush(IMFSourceReaderCallback* callback, DWORD stream) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFSourceReaderCallback*, DWORD);
  ReaderToken token;
  if (state.installed) {
    std::shared_lock lock(state.mutex);
    if (auto* reader = UnambiguousCallback(reinterpret_cast<uintptr_t>(callback))) {
      token = reader->token;
    }
  }
  if (token.lifetime != 0) Discontinue(token);
  return reinterpret_cast<Function>(state.methods[FLUSH_CALLBACK][Index].real)(callback, stream);
}

inline bool Track(IMFSourceReader* reader, IMFAttributes* attributes) {
  if (reader == nullptr) return false;
  ComPtr<IMFSourceReaderCallback> callback;
  if (attributes != nullptr) attributes->GetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, IID_PPV_ARGS(&callback));
  static const auto callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 5>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&ReadSample<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&Seek<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&Flush<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&Release<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&OnReadSample<Index>)...}};
  }(std::make_index_sequence<internal::METHOD_SLOTS>{});
  const auto table = *reinterpret_cast<void***>(reader);
  bool success = AttachMethod(READ_SAMPLE, table[9], callbacks[0]);
  success &= AttachMethod(SEEK, table[8], callbacks[1]);
  success &= AttachMethod(FLUSH, table[10], callbacks[2]);
  success &= AttachMethod(RELEASE, table[2], callbacks[3]);
  bool observe_flush = false;
  if (callback) {
    const auto callback_table = *reinterpret_cast<void***>(callback.Get());
    success &= AttachMethod(READ_CALLBACK, callback_table[3], callbacks[4]);
    static const auto flush_callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
      return std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&OnFlush<Index>)...};
    }(std::make_index_sequence<internal::METHOD_SLOTS>{});
    // Optimized no-op OnFlush/OnEvent can share a function body. In that case
    // the successful Flush call itself cancels old observations.
    if (callback_table[4] != callback_table[3] && callback_table[4] != callback_table[5]) {
      observe_flush = AttachMethod(FLUSH_CALLBACK, callback_table[4], flush_callbacks);
    }
  }
  if (success) {
    const auto address = reinterpret_cast<uintptr_t>(reader);
    const auto callback_address = reinterpret_cast<uintptr_t>(callback.Get());
    std::unique_lock lock(state.mutex);
    if (!state.installed) return false;
    std::erase_if(state.readers, [&](const Reader& entry) {
      if (entry.token.address != address) return false;
      registry.Close(entry.token.address, entry.token.lifetime);
      return true;
    });
    if (callback_address != 0) {
      for (auto& entry : state.readers) {
        if (entry.callback == callback_address) entry.pending.clear();
      }
    }
    state.readers.push_back({.token = {.address = address, .lifetime = ++state.next_reader, .revision = 1, .asynchronous = callback_address != 0, .observe_flush = observe_flush},
                             .callback = callback_address});
  }
  return success;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE EngineTick(IMFMediaEngine* object, LONGLONG* timestamp) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFMediaEngine*, LONGLONG*);
  const auto address = reinterpret_cast<uintptr_t>(object);
  uint64_t lifetime = 0, revision = 0;
  if (state.installed) {
    std::unique_lock lock(state.mutex);
    if (auto* engine = FindEngine(address)) {
      lifetime = engine->lifetime;
      revision = ++engine->revision;
      ++engine->calls_in_flight;
    }
  }
  const auto hr = reinterpret_cast<Function>(state.methods[ENGINE_TICK][Index].real)(object, timestamp);
  if (lifetime != 0) {
    std::unique_lock lock(state.mutex);
    if (auto* engine = FindEngine(address); engine != nullptr && engine->lifetime == lifetime) {
      --engine->calls_in_flight;
      if (engine->revision == revision && engine->calls_in_flight == 0 && hr == S_OK && timestamp != nullptr) {
        if (engine->last_pts && *timestamp < *engine->last_pts) {
          registry.Reset(address, lifetime);
          engine->last_target = {};
          engine->early.Invalidate();
        }
        engine->last_pts = engine->ready_pts = *timestamp;
      } else {
        engine->ready_pts.reset();
      }
    }
  }
  return hr;
}

template <size_t Kind, size_t Index, typename... Args>
static HRESULT STDMETHODCALLTYPE EngineChange(IMFMediaEngine* object, Args... args) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFMediaEngine*, Args...);
  const auto address = reinterpret_cast<uintptr_t>(object);
  uint64_t lifetime = 0;
  if (state.installed) {
    std::unique_lock lock(state.mutex);
    if (auto* engine = FindEngine(address)) {
      lifetime = engine->lifetime;
      ++engine->revision;
      ++engine->calls_in_flight;
      engine->ready_pts.reset();
      engine->early.Invalidate(Kind != ENGINE_SEEK && Kind != ENGINE_SEEK_EX);
      engine->early_failed_session = 0;
    }
  }
  const auto hr = reinterpret_cast<Function>(state.methods[Kind][Index].real)(object, args...);
  if (lifetime != 0) {
    std::unique_lock lock(state.mutex);
    if (auto* engine = FindEngine(address); engine != nullptr && engine->lifetime == lifetime) {
      --engine->calls_in_flight;
      if (SUCCEEDED(hr)) {
        engine->last_pts.reset();
        engine->last_target = {};
        registry.Reset(address, lifetime);
      }
    }
  }
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE EngineTransfer(IMFMediaEngine* object, IUnknown* target,
                                                const MFVideoNormalizedRect* crop, const RECT* bounds,
                                                const MFARGB* border) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFMediaEngine*, IUnknown*, const MFVideoNormalizedRect*, const RECT*, const MFARGB*);
  const auto address = reinterpret_cast<uintptr_t>(object);
  uint64_t lifetime = 0, revision = 0;
  bool paired = false, discover = false, owns_transfer = false;
  source_authority::TransferObservation early_transfer;
  const bool demanded = state.installed && EarlyDemanded();
  if (state.installed && !demanded) {
    std::shared_lock lock(state.mutex);
    if (const auto* engine = FindEngine(address)) {
      lifetime = engine->lifetime;
      revision = engine->revision;
      paired = engine->calls_in_flight == 0;
    }
  } else if (demanded) {
    std::unique_lock lock(state.mutex);
    if (auto* engine = FindEngine(address)) {
      lifetime = engine->lifetime;
      revision = engine->revision;
      paired = engine->calls_in_flight == 0;
      if (demanded && paired && engine->source_change_depth == 0 && engine->ready_pts) {
        discover = !engine->early.Binding();
        if (!discover && engine->early_transfers_in_flight++ == 0) {
          owns_transfer = true;
          early_transfer.engine_lifetime = lifetime;
          early_transfer.source_epoch = engine->early.Epoch();
          early_transfer.tick_revision = revision;
        } else if (!discover) {
          engine->early.Invalidate();
          --engine->early_transfers_in_flight;
        }
      }
    }
  }
  HRESULT hr = E_FAIL;
  {
    const source_authority::TransferScope scoped(owns_transfer ? &early_transfer : nullptr);
    hr = reinterpret_cast<Function>(state.methods[ENGINE_TRANSFER][Index].real)(object, target, crop, bounds, border);
  }
  if (owns_transfer) {
    std::unique_lock lock(state.mutex);
    if (auto* engine = FindEngine(address); engine && engine->lifetime == lifetime && engine->early_transfers_in_flight) {
      --engine->early_transfers_in_flight;
    }
  }
  if (hr != S_OK || lifetime == 0 || target == nullptr) return hr;

  Resource resource;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<IDXGISurface2> surface;
  if (SUCCEEDED(target->QueryInterface(IID_PPV_ARGS(&surface)))) {
    surface->GetResource(IID_PPV_ARGS(&texture), &resource.subresource);
  }
  if (!texture && FAILED(target->QueryInterface(IID_PPV_ARGS(&texture)))) return hr;
  resource.handle = reinterpret_cast<uintptr_t>(texture.Get());
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (desc.MipLevels == 0) return hr;
  const auto mip = resource.subresource % desc.MipLevels;
  const auto width = (std::max)(desc.Width >> mip, 1u);
  const auto height = (std::max)(desc.Height >> mip, 1u);
  // An embedded preview drawn into part of another scene is not its source.
  if (!paired || bounds == nullptr || bounds->left != 0 || bounds->top != 0
      || bounds->right != static_cast<LONG>(width) || bounds->bottom != static_cast<LONG>(height)) {
    registry.Retire(resource);
    return hr;
  }
  guides::Rect visible{.width = width, .height = height};
  DWORD aspect_width = 0, aspect_height = 0;
  if (SUCCEEDED(object->GetVideoAspectRatio(&aspect_width, &aspect_height)) && aspect_width != 0 && aspect_height != 0) {
    auto ratio = static_cast<double>(aspect_width) / aspect_height;
    if (crop != nullptr && crop->right > crop->left && crop->bottom > crop->top) {
      ratio *= static_cast<double>(crop->right - crop->left) / (crop->bottom - crop->top);
    }
    if (std::isfinite(ratio) && ratio > 0.0) {
      if (width / ratio < height) {
        visible.height = static_cast<uint32_t>(std::clamp(std::round(width / ratio), 1.0, static_cast<double>(height)));
        visible.y = (height - visible.height) / 2;
      } else {
        visible.width = static_cast<uint32_t>(std::clamp(std::round(height * ratio), 1.0, static_cast<double>(width)));
        visible.x = (width - visible.width) / 2;
      }
    }
  }

  const auto rate = object->GetPlaybackRate();
  LARGE_INTEGER before{}, after{}, frequency{};
  double position = 0.0;
  source_authority::SessionObservation exact_session;
  if (std::isfinite(rate) && rate > 0.0 && rate <= std::numeric_limits<float>::max()
      && !object->IsPaused() && !object->IsSeeking() && !object->IsEnded()
      && object->GetReadyState() >= MF_MEDIA_ENGINE_READY_HAVE_CURRENT_DATA
      && QueryPerformanceFrequency(&frequency) && QueryPerformanceCounter(&before)) {
    {
      const source_authority::SessionScope scoped(discover ? &exact_session : nullptr);
      position = object->GetCurrentTime();
    }
    QueryPerformanceCounter(&after);
  }
  const auto position_100ns = static_cast<long double>(position) * 10'000'000.L;
  const bool clock_valid = before.QuadPart > 0 && after.QuadPart >= before.QuadPart
                           && std::isfinite(position_100ns) && position_100ns >= 0.L
                           && position_100ns < static_cast<long double>(std::numeric_limits<int64_t>::max())
                           && !object->IsPaused() && !object->IsSeeking() && !object->IsEnded()
                           && object->GetPlaybackRate() == rate;

  std::optional<source_authority::DecoderGraph> detected;
  bool probe_attempted = false;
  if (exact_session.session && !exact_session.ambiguous) {
    {
      std::shared_lock lock(state.mutex);
      const auto* engine = FindEngine(address);
      probe_attempted = engine && engine->lifetime == lifetime && engine->revision == revision
                        && (engine->early_failed_session != exact_session.serial
                            || engine->early_failed_graph_revision != exact_session.graph_revision);
    }
    if (probe_attempted) {
      detected = source_authority::GetCurrentDecoder(exact_session.session.Get(), exact_session.serial);
      if (detected && !AttachEarlyGraph(*detected)) detected.reset();
    }
  }
  std::optional<source_authority::ConfirmedSource> confirmed_source;
  uint64_t registry_sample = 0;
  source_authority::SourceCrop source_crop;
  bool source_crop_valid = true;
  if (crop != nullptr) {
    source_crop = {.left = crop->left, .top = crop->top, .right = crop->right, .bottom = crop->bottom};
    source_crop_valid = std::isfinite(crop->left) && std::isfinite(crop->top)
                        && std::isfinite(crop->right) && std::isfinite(crop->bottom)
                        && crop->left >= 0.f && crop->top >= 0.f && crop->right <= 1.f && crop->bottom <= 1.f
                        && crop->left < crop->right && crop->top < crop->bottom;
  }
  ComPtr<ID3D11Device> transfer_device;
  if (owns_transfer) texture->GetDevice(&transfer_device);
  bool body_needed = false;
  {
    std::unique_lock lock(state.mutex);
    auto* engine = FindEngine(address);
    // The timestamp describes the frame selected on this exact engine. A
    // competing tick or seek invalidates the association during transfer.
    if (engine == nullptr || engine->lifetime != lifetime || engine->revision != revision || engine->calls_in_flight != 0) {
      registry.Retire(resource);
      return hr;
    }
    // Transfer without a fresh successful Tick is legal, but the API does
    // not give it a PTS. Refreshing an already transferred source timestamp
    // would silently lend that timestamp to a potentially different image.
    const auto pts = std::exchange(engine->ready_pts, std::nullopt);
    if (probe_attempted && engine->source_change_depth == 0) {
      const auto membership = std::ranges::find(state.source_sessions, reinterpret_cast<uintptr_t>(exact_session.session.Get()),
                                                &SourceSession::address);
      if (membership != state.source_sessions.end() && membership->serial == exact_session.serial
          && membership->graph_revision == exact_session.graph_revision) {
        if (detected) {
          engine->early.Bind(detected->binding);
          engine->early_failed_session = 0;
        } else {
          // Ineligible current graphs keep the normal path without another
          // topology walk per transfer. A genuine graph change retries.
          engine->early_failed_session = exact_session.serial;
          engine->early_failed_graph_revision = exact_session.graph_revision;
        }
      }
    }
    if (owns_transfer && transfer_device && source_crop_valid && engine->source_change_depth == 0 && !engine->early_transfers_in_flight
        && state.early_source.load(std::memory_order_acquire) != nullptr) {
      confirmed_source = engine->early.Confirm(lifetime, revision, pts,
          {.texture = resource.handle, .device = reinterpret_cast<uintptr_t>(transfer_device.Get()),
           .subresource = resource.subresource}, early_transfer);
    }
    const auto source = registry.Open(address, 0, lifetime);
    bool reused = false;
    if (pts && engine->last_target) {
      const auto last = registry.Inspect(engine->last_target);
      if (last && last->metadata.source == source && last->metadata.public_pts
          && last->metadata.time.ticks == *pts && last->visible == visible) {
        reused = engine->last_target == resource || registry.Transfer(engine->last_target, resource, visible, true);
      }
    }
    if (!reused && registry.Decoded(source, resource, {.time = {.ticks = pts.value_or(0), .denominator = 10'000'000}, .aperture = visible, .public_pts = pts.has_value()})) {
      ++state.samples;
      ++state.surfaces;
    }
    if (confirmed_source && !reused) {
      const auto binding = registry.Inspect(resource);
      if (binding && binding->metadata.source == source) registry_sample = binding->metadata.sample;
    }
    if (pts) {
      engine->last_target = resource;
    }
    // This is the engine's playback position, not a hardware audio reading.
    if (pts && clock_valid) {
      registry.SetClock(source, {.clock = address,
                                 .media_100ns = std::llround(position_100ns),
                                 .rate = static_cast<float>(rate),
                                 .rate_known = true,
                                 .qpc_ticks = std::midpoint(before.QuadPart, after.QuadPart),
                                 .qpc_frequency = frequency.QuadPart,
                                 .running = true});
    } else if (!clock_valid) {
      registry.SetClock(source, {});
    }
    body_needed = !pts;
  }
  ComPtr<ID3D11Device> device;
  texture->GetDevice(&device);
  ObserveDevice(device.Get());
  if (confirmed_source && registry_sample) {
    if (const auto bind = state.confirmed_early_source.load(std::memory_order_acquire); bind != nullptr) {
      // The sample supplies resource identity; only the matched native Blt
      // supplies the conversion profile when the media type omits it.
      bind(confirmed_source->token, resource, registry_sample, confirmed_source->interpretation,
           {.source_crop = source_crop,
            .visible = {.x = visible.x, .y = visible.y, .width = visible.width, .height = visible.height},
            .rgb = {.dxgi_format = static_cast<uint32_t>(desc.Format), .width = width, .height = height,
                    .mip_levels = desc.MipLevels, .array_size = desc.ArraySize, .subresource = resource.subresource},
            .conversion = confirmed_source->conversion});
    }
  }
  if (body_needed) {
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    QueueBody(context.Get(), texture.Get(), resource);
  }
  return hr;
}

static HRESULT STDMETHODCALLTYPE CreateEngine(IMFMediaEngineClassFactory* factory, DWORD flags, IMFAttributes* attributes,
                                              IMFMediaEngine** created) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFMediaEngineClassFactory*, DWORD, IMFAttributes*, IMFMediaEngine**);
  const auto hr = reinterpret_cast<Function>(state.engine_factory.real)(factory, flags, attributes, created);
  MF_ATTRIBUTE_TYPE attribute_type{};
  UINT32 format = DXGI_FORMAT_UNKNOWN;
  if (!state.installed || hr != S_OK || created == nullptr || *created == nullptr || attributes == nullptr
      || (flags & MF_MEDIA_ENGINE_AUDIOONLY) != 0
      || FAILED(attributes->GetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, &format)) || format == DXGI_FORMAT_UNKNOWN
      || SUCCEEDED(attributes->GetItemType(MF_MEDIA_ENGINE_PLAYBACK_HWND, &attribute_type))
      || SUCCEEDED(attributes->GetItemType(MF_MEDIA_ENGINE_PLAYBACK_VISUAL, &attribute_type))) return hr;

  static const auto callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 10>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineTick<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineTransfer<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&Release<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineChange<ENGINE_SOURCE, Index, BSTR>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineChange<ENGINE_ELEMENTS, Index, IMFMediaEngineSrcElements*>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineChange<ENGINE_SEEK, Index, double>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineChange<ENGINE_LOAD, Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineChange<ENGINE_SHUTDOWN, Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineChange<ENGINE_BYTE_SOURCE, Index, IMFByteStream*, BSTR>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&EngineChange<ENGINE_SEEK_EX, Index, double, MF_MEDIA_ENGINE_SEEK_MODE>)...}};
  }(std::make_index_sequence<METHOD_SLOTS>{});
  const auto table = *reinterpret_cast<void***>(*created);
  // Slot indices are the Windows SDK's IMFMediaEngine[Ex] public C vtables.
  bool attached = AttachMethod(ENGINE_TICK, table[44], callbacks[0]);
  attached &= AttachMethod(ENGINE_TRANSFER, table[43], callbacks[1]);
  attached &= AttachMethod(RELEASE, table[2], callbacks[2]);
  attached &= AttachMethod(ENGINE_SOURCE, table[6], callbacks[3]);
  attached &= AttachMethod(ENGINE_ELEMENTS, table[5], callbacks[4]);
  attached &= AttachMethod(ENGINE_SEEK, table[17], callbacks[5]);
  attached &= AttachMethod(ENGINE_LOAD, table[12], callbacks[6]);
  attached &= AttachMethod(ENGINE_SHUTDOWN, table[42], callbacks[7]);
  if (ComPtr<IMFMediaEngineEx> extended; SUCCEEDED((*created)->QueryInterface(IID_PPV_ARGS(&extended)))
                                         && static_cast<IMFMediaEngine*>(extended.Get()) == *created) {
    const auto extended_table = *reinterpret_cast<void***>(extended.Get());
    attached &= AttachMethod(ENGINE_BYTE_SOURCE, extended_table[45], callbacks[8]);
    attached &= AttachMethod(ENGINE_SEEK_EX, extended_table[80], callbacks[9]);
  }
  if (attached) {
    const auto address = reinterpret_cast<uintptr_t>(*created);
    std::unique_lock lock(state.mutex);
    if (state.installed) {
      std::erase_if(state.engines, [&](const Engine& engine) {
        if (engine.address != address) return false;
        registry.Close(address, engine.lifetime);
        return true;
      });
      state.engines.push_back({.address = address, .lifetime = ++state.next_reader});
    }
  }
  return hr;
}

static HRESULT WINAPI FromUrl(LPCWSTR url, IMFAttributes* attributes, IMFSourceReader** reader) {
  using Function = HRESULT(WINAPI*)(LPCWSTR, IMFAttributes*, IMFSourceReader**);
  const auto hr = reinterpret_cast<Function>(state.factories[0].real)(url, attributes, reader);
  if (state.installed && SUCCEEDED(hr) && reader != nullptr) Track(*reader, attributes);
  return hr;
}
static HRESULT WINAPI FromBytes(IMFByteStream* bytes, IMFAttributes* attributes, IMFSourceReader** reader) {
  using Function = HRESULT(WINAPI*)(IMFByteStream*, IMFAttributes*, IMFSourceReader**);
  const auto hr = reinterpret_cast<Function>(state.factories[1].real)(bytes, attributes, reader);
  if (state.installed && SUCCEEDED(hr) && reader != nullptr) Track(*reader, attributes);
  return hr;
}
static HRESULT WINAPI FromSource(IMFMediaSource* source, IMFAttributes* attributes, IMFSourceReader** reader) {
  using Function = HRESULT(WINAPI*)(IMFMediaSource*, IMFAttributes*, IMFSourceReader**);
  const auto hr = reinterpret_cast<Function>(state.factories[2].real)(source, attributes, reader);
  if (state.installed && SUCCEEDED(hr) && reader != nullptr) Track(*reader, attributes);
  return hr;
}

}  // namespace internal

// Call outside DllMain. Public SourceReader exports are loaded from System32;
// no codecs, system layers, process names or host-private fields are changed.
// Only new GPU body samples depend on demand; decoded-frame lineage remains live.
inline bool Install(BodySamplingDemand body_sampling_needed = []() noexcept { return true; }) {
  auto& state = internal::state;
  std::unique_lock lock(state.hooks_mutex);
  if (state.installed) return true;
  if (state.module == nullptr) state.module = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (state.module == nullptr) return false;
  constexpr std::array names{"MFCreateSourceReaderFromURL", "MFCreateSourceReaderFromByteStream", "MFCreateSourceReaderFromMediaSource"};
  const std::array detours{reinterpret_cast<void*>(&internal::FromUrl), reinterpret_cast<void*>(&internal::FromBytes),
                           reinterpret_cast<void*>(&internal::FromSource)};
  std::array<detour_guard::Hook, 3> hooks;
  for (size_t i = 0; i < hooks.size(); ++i) {
    auto& method = state.factories[i];
    method.target = method.real = reinterpret_cast<void*>(GetProcAddress(state.module, names[i]));
    method.detour = detours[i];
    hooks[i] = {.name = names[i], .real = &method.real, .detour = method.detour, .record = &method.record};
  }
  size_t failures = 0;
  const auto attached = detour_guard::AttachAll(hooks, &failures);
  state.hook_failures += failures;
  state.body_sampling_needed.store(body_sampling_needed, std::memory_order_release);
  state.installed = attached == hooks.size();
  if (!state.installed) {
    for (auto& method : state.factories) {
      detour_guard::Detach({.name = "MF partial install", .real = &method.real, .detour = method.detour, .record = &method.record});
      method = {};
    }
  }
  // Acquire only the documented factory, not a playback object. This does
  // not require the player to use any Nexus-specific interface.
  if (state.installed) {
    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE) {
      ComPtr<IMFMediaEngineClassFactory> factory;
      if (SUCCEEDED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&factory)))) {
        auto& method = state.engine_factory;
        method.target = method.real = (*reinterpret_cast<void***>(factory.Get()))[3];
        method.detour = reinterpret_cast<void*>(&internal::CreateEngine);
        // A marshaled COM proxy is not the Media Engine's implementation.
        // Hooking its generic method would also intercept other interfaces.
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(method.target), &state.engine_module)
            && state.engine_module == GetModuleHandleW(L"mfmediaengine.dll")) {
          const detour_guard::Hook hook{.name = "MF Media Engine creation", .real = &method.real, .detour = method.detour, .record = &method.record};
          failures = 0;
          detour_guard::AttachAll(std::span(&hook, 1), &failures);
          state.hook_failures += failures;
        } else {
          if (const auto owned_module = std::exchange(state.engine_module, nullptr)) {
            FreeLibrary(owned_module);
          }
          method = {};
        }
        factory.Reset();
      }
      if (SUCCEEDED(apartment)) CoUninitialize();
    }
  }
  return state.installed;
}

// The existing media installer and common guide owner call this when both are
// available. No playback object or new externally visible interface is needed.
inline bool InstallEarlyMedia(BodySamplingDemand demand, source_authority::EarlySource source,
                              internal::ConfirmedEarlySource confirmed) {
  auto& state = internal::state;
  std::unique_lock lock(state.hooks_mutex);
  if (!state.installed || !demand || !source || !confirmed) return false;
  if (state.early_source.load(std::memory_order_acquire) != nullptr) return true;
  if (state.source_session_module == nullptr) {
    state.source_session_module = LoadLibraryExW(L"mf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  }
  const auto com = GetModuleHandleW(L"ole32.dll");
  if (!state.source_session_module || !com) return false;
  auto& factory = state.source_session_factory;
  auto& create = state.source_co_create;
  factory.target = factory.real = reinterpret_cast<void*>(GetProcAddress(state.source_session_module, "MFCreateMediaSession"));
  create.target = create.real = reinterpret_cast<void*>(GetProcAddress(com, "CoCreateInstance"));
  factory.detour = reinterpret_cast<void*>(&internal::SourceSessionFactory);
  create.detour = reinterpret_cast<void*>(&internal::SourceCoCreate);
  const std::array hooks{
      detour_guard::Hook{.name = "MF original ordinary session", .real = &factory.real, .detour = factory.detour, .record = &factory.record},
      detour_guard::Hook{.name = "MF original stock converter", .real = &create.real, .detour = create.detour, .record = &create.record}};
  size_t failures = 0;
  if (detour_guard::AttachAll(hooks, &failures) != hooks.size()) {
    for (const auto& hook : hooks) detour_guard::Detach(hook);
    factory = {};
    create = {};
    return false;
  }
  state.confirmed_early_source.store(confirmed, std::memory_order_release);
  state.early_source.store(source, std::memory_order_release);
  state.early_demand.store(demand, std::memory_order_release);
  return true;
}

inline void Uninstall() {
  auto& state = internal::state;
  state.installed = false;
  std::unique_lock lock(state.hooks_mutex);
  state.body_sampling_needed.store(nullptr, std::memory_order_release);
  state.early_demand.store(nullptr, std::memory_order_release);
  state.early_source.store(nullptr, std::memory_order_release);
  state.confirmed_early_source.store(nullptr, std::memory_order_release);
  for (auto* method : {&state.source_session_factory, &state.source_co_create}) {
    detour_guard::Detach({.name = "MF early source observer", .real = &method->real, .detour = method->detour, .record = &method->record});
    *method = {};
  }
  state.graphics_dispatches = {};
  state.next_graphics_dispatch = 0;
  for (auto& targets : state.binding_draw_targets) {
    for (auto& target : targets) {
      target.store(nullptr, std::memory_order_release);
    }
  }
  auto& factory = state.engine_factory;
  detour_guard::Detach({.name = "MF Media Engine creation", .real = &factory.real, .detour = factory.detour, .record = &factory.record});
  factory = {};
  for (auto& method : state.factories) {
    detour_guard::Detach({.name = "MF reader creation", .real = &method.real, .detour = method.detour, .record = &method.record});
    method = {};
  }
  for (auto& methods : state.methods) {
    for (auto& method : methods) {
      detour_guard::Detach({.name = "MF source observation", .real = &method.real, .detour = method.detour, .record = &method.record});
      method = {};
    }
  }
  decltype(state.body_slots) retired_bodies;
  {
    std::unique_lock readers_lock(state.mutex);
    state.readers.clear();
    state.engines.clear();
    state.source_sessions.clear();
    state.decoding.clear();
    retired_bodies.swap(state.body_slots);
    state.bodies_pending = 0;
    registry.Clear();
  }
  const auto module = std::exchange(state.module, nullptr);
  const auto engine_module = std::exchange(state.engine_module, nullptr);
  const auto source_session_module = std::exchange(state.source_session_module, nullptr);
  decltype(state.source_method_images) images;
  images.swap(state.source_method_images);
  lock.unlock();
  for (const auto image : images) FreeLibrary(image);
  if (source_session_module != nullptr) FreeLibrary(source_session_module);
  if (engine_module != nullptr) FreeLibrary(engine_module);
  if (module != nullptr) FreeLibrary(module);
}

inline Status GetStatus() {
  const auto& state = internal::state;
  return {.samples = state.samples.load(), .surfaces = state.surfaces.load(), .video_blits = state.video_blits.load(), .full_copies = state.full_copies.load(), .bodies_queued = state.bodies_queued.load(), .bodies_read = state.bodies_read.load(), .decoded_surfaces = state.decoded_surfaces.load(), .stream_ticks = state.stream_ticks.load(), .ambiguous_callbacks = state.ambiguous_callbacks.load(), .hook_failures = state.hook_failures.load(), .installed = state.installed.load()};
}

// Only an actual clock from this source's public media session may be bound.
// SourceReader itself has no audio/presentation clock; decode QPC is not PTS.
inline bool ObserveClock(uint64_t source, IMFClock* clock) {
  const auto invalidate = [source] {
    registry.SetClock(source, {});
    return false;
  };
  if (clock == nullptr) return invalidate();

  LONGLONG media_ticks = 0;
  MFTIME correlated_system_100ns = 0;
  MFCLOCK_STATE state = MFCLOCK_STATE_INVALID;
  if (FAILED(clock->GetCorrelatedTime(0, &media_ticks, &correlated_system_100ns))
      || FAILED(clock->GetState(0, &state))) return invalidate();

  constexpr uint64_t MEDIA_TICKS_PER_SECOND = 10'000'000;
  MFCLOCK_PROPERTIES properties{};
  auto media_frequency = uint64_t{0};
  if (SUCCEEDED(clock->GetProperties(&properties))) {
    media_frequency = properties.qwClockFrequency;
  }
  if (media_frequency == 0) {
    DWORD characteristics = 0;
    if (FAILED(clock->GetClockCharacteristics(&characteristics))
        || (characteristics & MFCLOCK_CHARACTERISTICS_FLAG_FREQUENCY_10MHZ) == 0) return invalidate();
    media_frequency = MEDIA_TICKS_PER_SECOND;
  }

  float rate = 1.f;
  ComPtr<IMFRateControl> rate_control;
  const auto rate_interface = clock->QueryInterface(IID_PPV_ARGS(&rate_control));
  // A clock with no rate-control interface is fixed at 1x. A failed
  // GetRate on a variable-rate clock does not establish a playback rate.
  const bool rate_known = rate_interface == E_NOINTERFACE
                          || (SUCCEEDED(rate_interface) && SUCCEEDED(rate_control->GetRate(nullptr, &rate)));

  // Keep MF optional for processes without it; hold the already loaded
  // module only across the one real system-time query.
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(0, L"mfplat.dll", &module)) return invalidate();
  const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> platform(module, FreeLibrary);
  const auto mf_system_time = std::bit_cast<decltype(&MFGetSystemTime)>(GetProcAddress(platform.get(), "MFGetSystemTime"));
  LARGE_INTEGER frequency{}, qpc_before{}, qpc_after{};
  if (mf_system_time == nullptr || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0
      || !QueryPerformanceCounter(&qpc_before)) return invalidate();
  const auto current_system_100ns = mf_system_time();
  if (!QueryPerformanceCounter(&qpc_after)) return invalidate();

  // GetCorrelatedTime may return an earlier pair. Convert its actual system
  // half using one bracketing sample in the MF and QPC domains.
  const auto current_qpc = std::midpoint(static_cast<long double>(qpc_before.QuadPart),
                                         static_cast<long double>(qpc_after.QuadPart));
  const auto correlated_qpc = current_qpc
                              + (static_cast<long double>(correlated_system_100ns) - current_system_100ns)
                                    * frequency.QuadPart / MEDIA_TICKS_PER_SECOND;
  const auto media_100ns = static_cast<long double>(media_ticks) * MEDIA_TICKS_PER_SECOND / media_frequency;
  constexpr auto MAX_TICK = static_cast<long double>(std::numeric_limits<int64_t>::max());
  if (correlated_qpc <= 0.L || correlated_qpc >= MAX_TICK
      || media_100ns < static_cast<long double>(std::numeric_limits<int64_t>::min()) || media_100ns >= MAX_TICK) return invalidate();

  registry.SetClock(source, {.clock = reinterpret_cast<uintptr_t>(clock),
                             .media_100ns = std::llround(media_100ns),
                             .system_100ns = correlated_system_100ns,
                             .rate = rate,
                             .rate_known = rate_known,
                             .qpc_ticks = std::llround(correlated_qpc),
                             .qpc_frequency = frequency.QuadPart,
                             .running = state == MFCLOCK_STATE_RUNNING});
  return true;
}

}  // namespace renodx::addons::dlss5::temporal_media::mf
