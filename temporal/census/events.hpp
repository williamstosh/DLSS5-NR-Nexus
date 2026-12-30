/*
 * Portions adapted from MFG Unlocker v1.8.2, source/native/scene_feed/census_common.h
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 *
 * ReShade supplies events, Nexus supplies the bounded DEV session and writer.
 * See third_party/mfg-unlocker/LICENSE for the original license.
 */
#pragma once

// Included in dlss5::internal, DEV builds only. Events are observers. They never
// publish guide availability, vote on a renderer, or replace a game command.
namespace dev_census {
namespace api = reshade::api;
namespace census_policy = ::scene_feed::census_policy;
using Json = nlohmann::json;
inline constexpr auto schema = "nr-nexus.scene-census.v1";

inline void Append(std::string& out, const char* format, ...)
{
    char line[512];
    va_list arguments;
    va_start(arguments, format);
    const int count = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (count > 0) out.append(line, std::min<size_t>(size_t(count), sizeof(line) - 1));
}

// Only CPU snapshots cross to the existing control pipe worker. It revalidates
// the destination and acknowledges a frame only after the files have closed.
struct Snapshot {
  std::vector<std::pair<std::wstring, std::vector<uint8_t>>> dumps;
  std::string lines;
  uint64_t bytes = 0;
  bool sampled = false;
};

struct Writer {
  Snapshot current;
  std::deque<Snapshot> ready;
  uint64_t session = 0, total = 0, queued = 0;
  uint32_t requested = 0, captured = 0, saved = 0;
  const char* error = "";
  const char* backend = "pending";
  bool armed = false;

  void Fail(const char* reason) noexcept {
    if (!*error) error = reason;
    armed = false;
  }
  bool Reserve(size_t bytes) noexcept {
    if (*error) return false;
    if (bytes > scene_feed::dx11::internal::QUEUE_LIMIT - queued
        || bytes > scene_feed::dx11::internal::SESSION_LIMIT - total) {
      Fail("census_capture_budget");
      return false;
    }
    queued += bytes;
    total += bytes;
    current.bytes += bytes;
    return true;
  }
  void File(std::wstring name, std::vector<uint8_t> data) {
    if (Reserve(data.size())) current.dumps.emplace_back(std::move(name), std::move(data));
  }
  void Line(std::string line) {
    if (Reserve(line.size() + 1)) {
      current.lines += line;
      current.lines += '\n';
    }
  }
  void Seal(bool sampled) {
    if (*error) return;
    current.sampled = sampled;
    ready.push_back(std::exchange(current, Snapshot{}));
    if (sampled) ++captured;
    if (captured == requested) armed = false;
  }
  Json Status() const {
    return {{"schema", schema}, {"session", session}, {"api", backend}, {"armed", armed},
            {"pending", captured - saved}, {"requested", requested}, {"captured", captured},
            {"saved", saved}, {"total_bytes", total}, {"error", error}};
  }
};

#include "dx11.hpp"
#include "dx12.hpp"

inline Writer writer;
inline std::shared_mutex session_mutex;
inline std::atomic_bool active{false};
inline thread_local bool visiting = false;
inline api::swapchain* selected = nullptr;
inline api::device* device = nullptr;
inline bool warming = false;
inline bool finishing = false;
inline uint64_t frame = 0, generation = 0;
inline std::atomic_uint32_t missing_barrier_hooks{0};

inline bool Available() noexcept {
  return active.load(std::memory_order_acquire) && !visiting && scene_feed::Enabled();
}

// No extra registrations on a retail build. The first test in each DEV
// callback also avoids touching GPU state and resources outside a request.
template <typename Operation>
inline void Observe(Operation&& operation) noexcept {
  if (!Available() || SuppressCommandStateObservation()) return;
  visiting = true;
  try {
    std::shared_lock lock(session_mutex);
    if (writer.armed && selected && device && generation == scene_feed::Generation()) operation();
  } catch (...) {
    std::unique_lock lock(session_mutex);
    writer.Fail("census_event");
  }
  visiting = false;
}

template<class T>
inline T* Object(uint64_t handle) {
  return reinterpret_cast<T*>(static_cast<uintptr_t>(handle));
}

inline ID3D12GraphicsCommandList* List(api::command_list* commands) {
  return Object<ID3D12GraphicsCommandList>(commands->get_native());
}

inline ID3D11DeviceContext* Context(api::command_list* commands) {
  return Object<ID3D11DeviceContext>(commands->get_native());
}

inline bool Uses12(api::command_list* commands) {
  return commands && commands->get_device() == device && device->get_api() == api::device_api::d3d12
      && dx12::gRecording.load(std::memory_order_acquire);
}

inline bool Uses11(api::command_list* commands) {
  return commands && commands->get_device() == device && device->get_api() == api::device_api::d3d11
      && dx11::gSampling.load(std::memory_order_acquire);
}

inline void Reset(api::command_list* commands) {
  Observe([&] {
    if (!Uses12(commands)) return;
    auto* list = List(commands);
    if (list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT && !InstallPresentSourceHooks(list))
      missing_barrier_hooks.fetch_add(1, std::memory_order_relaxed);
    dx12::OnReset(list);
  });
}

inline void Close(api::command_list* commands) {
  Observe([&] { if (Uses12(commands)) dx12::OnClose(List(commands)); });
}

inline void Submit(api::command_queue* queue, api::command_list* commands) {
  Observe([&] {
    if (!queue || !Uses12(commands)) return;
    ID3D12CommandList* list = List(commands);
    dx12::OnSubmit(Object<ID3D12CommandQueue>(queue->get_native()), 1, &list);
  });
}

inline void Secondary(api::command_list* parent, api::command_list* child) {
  Observe([&] {
    if (Uses12(parent)) {
      dx12::OnWork(List(parent), dx12::Work::eBundle, 0, 1, 1);
    } else if (Uses11(parent) && child) {
      if (Context(parent) == dx11::gImmediate.load()) {
        dx11::OnExecuteList(Context(parent), Object<ID3D11CommandList>(child->get_native()));
      } else {
        // ReShade publishes (new list, deferred context) at FinishCommandList.
        dx11::OnFinishList(Context(child), Object<ID3D11CommandList>(parent->get_native()));
      }
    }
  });
}

inline void Work(api::command_list* commands, bool compute, uint32_t count, uint32_t instances,
                 bool indirect = false, uint32_t calls = 1) {
  Observe([&] {
    if (Uses11(commands)) dx11::OnWork(Context(commands), compute, count, instances, indirect);
    if (Uses12(commands)) dx12::OnWork(List(commands), compute ? dx12::Work::eDispatch
        : indirect ? dx12::Work::eIndirect : dx12::Work::eDraw, count, instances, calls);
  });
}

inline bool Draw(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, uint32_t) {
  Work(list, false, count, instances);
  return false;
}
inline bool Indexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, int32_t, uint32_t) {
  Work(list, false, count, instances);
  return false;
}
inline bool Dispatch(api::command_list* list, uint32_t, uint32_t, uint32_t) {
  Work(list, true, 0, 0);
  return false;
}
inline bool Indirect(api::command_list* list, api::indirect_command kind, api::resource, uint64_t, uint32_t count, uint32_t) {
  Work(list, kind == api::indirect_command::dispatch, 0, 1, true, count);
  return false;
}

inline void Targets(api::command_list* commands, uint32_t count, const api::resource_view* rtvs,
                    api::resource_view dsv, bool pass, uint32_t discarded = 0) {
  Observe([&] {
    if (!Uses12(commands)) return;
    auto* state = dx12::StateOf(List(commands));
    if (!state) return;
    const auto view = [](api::resource_view v) -> dx12::ViewInfo {
      if (!v.handle) return {};
      const auto resource = device->get_resource_from_view(v);
      if (!resource.handle) return {};
      auto format = static_cast<DXGI_FORMAT>(device->get_resource_view_desc(v).format);
      auto* image = Object<ID3D12Resource>(resource.handle);
      if (format == DXGI_FORMAT_UNKNOWN) format = image->GetDesc().Format;
      return {image, format};
    };
    dx12::Binding next{};
    for (uint32_t i = 0; rtvs && i < (std::min)(count, 8u); ++i) {
      next.rtvHandle[i] = static_cast<SIZE_T>(rtvs[i].handle);
      next.rtv[i] = view(rtvs[i]);
    }
    next.dsvHandle = static_cast<SIZE_T>(dsv.handle);
    next.dsv = view(dsv);
    dx12::SrwExclusive guard(state->lock);
    if (!state->open) return;
    if (pass) ++state->counts.renderPasses;
    if (discarded && dx12::gCaptureArmed.load()) {
      // Same per-view ending-access rule as census_d3d12::OnRenderPassBegin.
      for (unsigned i = 0; i <= 8; ++i) {
        if (!(discarded & (1u << i))) continue;
        auto* resource = i == 8 ? next.dsv.resource : next.rtv[i].resource;
        dx12::DumpKind kind{};
        DXGI_FORMAT format{};
        if (dx12::CandidateOf(resource, kind, format)) dx12::MarkUnreliable(*state, resource, "render_pass");
      }
    }
    const auto& bound = state->bound;
    bool same = !pass && bound.dsv.resource == next.dsv.resource && bound.dsv.format == next.dsv.format;
    for (size_t i = 0; i < 8 && same; ++i) {
      same = bound.rtv[i].resource == next.rtv[i].resource && bound.rtv[i].format == next.rtv[i].format;
    }
    if (!same) {
      state->bound = next;
      state->bindingCurrent = false;
    }
  });
}
inline void Bind(api::command_list* list, uint32_t count, const api::resource_view* rtvs, api::resource_view dsv) {
  Targets(list, count, rtvs, dsv, false);
}
inline void Begin(api::command_list* list, uint32_t count, const api::render_pass_render_target_desc* colors,
                  const api::render_pass_depth_stencil_desc* depth) {
  if (!Available()) return;
  api::resource_view views[8]{};
  uint32_t discarded = depth && depth->depth_store_op == api::render_pass_store_op::discard ? 1u << 8 : 0u;
  for (uint32_t i = 0; colors && i < (std::min)(count, 8u); ++i) {
    views[i] = colors[i].view;
    if (colors[i].store_op == api::render_pass_store_op::discard) discarded |= 1u << i;
  }
  Targets(list, count, views, depth ? depth->view : api::resource_view{}, true, discarded);
}
inline void End(api::command_list* list) {
  Observe([&] { if (Uses12(list)) dx12::OnRenderPassEnd(List(list)); });
}

inline void Op(api::command_list* list, const char* kind, api::resource destination, api::resource source,
               api::resource_view view = {}) {
  Observe([&] {
    if (!list || list->get_device() != device) return;
    if (view.handle) destination = device->get_resource_from_view(view);
    if (Uses12(list)) dx12::OnOp(List(list), kind, Object<ID3D12Resource>(destination.handle), Object<ID3D12Resource>(source.handle));
    if (Uses11(list)) dx11::OnOp(Context(list), kind, Object<ID3D11Resource>(destination.handle), Object<ID3D11Resource>(source.handle));
  });
}
inline bool Copy(api::command_list* list, api::resource src, api::resource dst) {
  Op(list, "copy", dst, src);
  return false;
}
inline bool Region(api::command_list* list, api::resource src, uint32_t, const api::subresource_box*,
                   api::resource dst, uint32_t, const api::subresource_box*, api::filter_mode) {
  Op(list, "copy_region", dst, src);
  return false;
}
inline bool Resolve(api::command_list* list, api::resource src, uint32_t, const api::subresource_box*, api::resource dst,
                    uint32_t, uint32_t, uint32_t, uint32_t, api::format) {
  Op(list, "resolve", dst, src);
  return false;
}
inline bool ClearDepth(api::command_list* list, api::resource_view target, const float*, const uint8_t*, uint32_t, const api::rect*) {
  Op(list, "clear_dsv", {}, {}, target);
  return false;
}
inline bool ClearColor(api::command_list* list, api::resource_view target, const float[4], uint32_t, const api::rect*) {
  Op(list, "clear_rtv", {}, {}, target);
  return false;
}

inline bool Update(api::device* host, const void* data, api::resource target, uint64_t offset, uint64_t bytes) {
  Observe([&] {
    if (host != device || !dx11::gSampling.load() || !target.handle || !data) return;
    auto* destination = Object<ID3D11Resource>(target.handle);
    UINT limit = 0;
    if (!dx11::IsConstantBuffer(destination, limit) || offset >= limit) return;
    dx11::ScanBuffer(destination, data, static_cast<size_t>((std::min)(uint64_t(limit) - offset, bytes)),
                     static_cast<uint32_t>(offset));
  });
  return false;
}
inline bool UpdateList(api::command_list* list, const void* data, api::resource target, uint64_t offset, uint64_t bytes) {
  if (Available()) Update(list->get_device(), data, target, offset, bytes);
  return false;
}
inline void Cbv(api::command_list* list, api::shader_stage stages, api::pipeline_layout, uint32_t parameter,
                const api::descriptor_table_update& update) {
  if (update.type != api::descriptor_type::constant_buffer || !update.descriptors) return;
  Observe([&] {
    if (!Uses12(list)) return;
    for (const auto& range : std::span(static_cast<const api::buffer_range*>(update.descriptors), update.count)) {
      if (range.buffer.handle) {
        dx12::OnRootCbv(List(list), static_cast<uint32_t>(stages), parameter,
                        Object<ID3D12Resource>(range.buffer.handle), range.offset, range.size);
      }
    }
  });
}

// The actual transition is only available on the native event. ReShade's
// barrier event drops the subresource number and split-transition flags.
inline void Barriers(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers) {
  Observe([&] {
    if (!dx12::gRecording.load()) return;
    const InjectedCommandScope injected;
    dx12::OnBarriers(list, count, barriers);
  });
}
inline void Enhanced(ID3D12GraphicsCommandList* list, UINT count, const D3D12_BARRIER_GROUP* groups) {
  Observe([&] { if (dx12::gRecording.load()) dx12::OnEnhancedBarrier(list, count, groups); });
}
inline void Predicate(ID3D12GraphicsCommandList* list, ID3D12Resource* resource) {
  Observe([&] { if (dx12::gRecording.load()) dx12::OnPredication(list, resource != nullptr); });
}

template<class Gather>
inline void Compute(ID3D12GraphicsCommandList* list, const Gather& pass) {
  Observe([&] {
    if (!dx12::gRecording.load()) return;
    auto* state = dx12::StateOf(list);
    if (!state) return;
    dx12::SrwExclusive guard(state->lock);
    if (!state->open || state->passes.empty() || !state->passes.back().compute) return;
    auto& last = state->passes.back();
    for (size_t i = 0; i < pass.read_count; ++i) {
      if (const auto id = dx12::IdOf(pass.reads[i].resource)) {
        const std::pair entry{static_cast<uint32_t>(i), id};
        if (std::ranges::find(last.csrv, entry) == last.csrv.end()) last.csrv.push_back(entry);
      }
    }
    for (size_t i = 0; i < pass.write_count; ++i) {
      if (const auto id = dx12::IdOf(pass.writes[i].resource); id && std::ranges::find(last.uav, id) == last.uav.end())
        last.uav.push_back(id);
    }
  });
}

inline bool AllowedProcess() noexcept {
  for (const wchar_t* name : census_policy::kAntiCheatModules) {
    if (GetModuleHandleW(name)) return false;
  }
  return true;
}

inline bool Arm(uint32_t frames) {
  if (!frames || frames > 48 || frames % census_policy::kBurstFrames || !scene_feed::Enabled() || !AllowedProcess()) return false;
  std::unique_lock lock(session_mutex);
  if (active.load() || (writer.captured != writer.saved && !*writer.error)) return false;
  LARGE_INTEGER counter{};
  if (!QueryPerformanceCounter(&counter) || !counter.QuadPart) return false;
  writer = {};
  writer.session = static_cast<uint64_t>(counter.QuadPart);
  writer.requested = frames;
  writer.armed = true;
  missing_barrier_hooks.store(0);
  generation = scene_feed::Generation();
  frame = 0;
  warming = true;
  finishing = false;
  active.store(true, std::memory_order_release);
  return true;
}

inline void Cancel() {
  std::unique_lock lock(session_mutex);
  if (writer.armed || writer.captured > writer.saved) {
    writer.Fail("cancelled");
    writer.ready.clear();
    writer.current = {};
  }
  // Only the render owner may retire its context, queue and readbacks.
  if (!selected) active.store(false, std::memory_order_release);
}

inline Json Status() {
  std::shared_lock lock(session_mutex);
  return writer.Status();
}

inline bool Save(const std::filesystem::path& directory) {
  // The directory has been resolved on the pipe thread. Create each file
  // once and never follow an existing dump or census.jsonl reparse point.
  const auto write = [&](const std::wstring& name, const void* data, size_t size, bool append) {
    const auto path = directory / name;
    const auto file = CreateFileW(path.c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  append ? OPEN_EXISTING : CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    DWORD written = 0;
    const bool ok = GetFileInformationByHandle(file, &info) && info.nNumberOfLinks == 1
        && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        && size <= UINT32_MAX && WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr) && written == size;
    return CloseHandle(file) && ok;
  };
  for (;;) {
    Snapshot next;
    uint64_t session;
    {
      std::unique_lock lock(session_mutex);
      if (writer.ready.empty() || *writer.error) return true;
      next = std::move(writer.ready.front());
      writer.ready.pop_front();
      session = writer.session;
    }
    bool success = true;
    for (const auto& [name, bytes] : next.dumps) {
      if (!write(name, bytes.data(), bytes.size(), false)) {
        success = false;
        break;
      }
    }
    success = success && write(L"census.jsonl", next.lines.data(), next.lines.size(), next.sampled);
    std::unique_lock lock(session_mutex);
    if (session != writer.session) return false;
    writer.queued -= next.bytes;
    if (!success) writer.Fail("census_write");
    else if (next.sampled) ++writer.saved;
  }
}

inline bool Attach(api::command_queue* queue, api::swapchain* swapchain, IDXGISwapChain* chain) {
  DXGI_SWAP_CHAIN_DESC desc{};
  if (!chain || FAILED(chain->GetDesc(&desc))) return false;
  uint32_t id = 0;
  if (device->get_api() == api::device_api::d3d11) {
    auto* context = Object<ID3D11DeviceContext>(queue->get_native());
    if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
    Microsoft::WRL::ComPtr<ID3D11Device> owner;
    context->GetDevice(&owner);
    if (!owner) return false;
    dx11::gDevice.store(owner.Get());
    dx11::gImmediate.store(context);
    dx11::gImmediateState.ours = true;
    dx11::gWriter = &writer;
    dx11::gDeferredTotal = dx11::gSampledFrames = 0;
    dx11::gBurstNumber = dx11::gBurstIndex = 0;
    id = dx11::IdOf(Object<ID3D11Resource>(swapchain->get_current_back_buffer().handle));
    writer.backend = "d3d11";
  } else {
    auto* native = Object<ID3D12CommandQueue>(queue->get_native());
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    if (!native || FAILED(native->GetDevice(IID_PPV_ARGS(&owner))) || !owner) return false;
    dx12::gQueue.store(native);
    dx12::gDevice.store(owner.Get());
    dx12::gWriter = &writer;
    dx12::gTotals = {};
    dx12::gDiscardedLists = dx12::gPartialLists = dx12::gFenceTimeouts = dx12::gSampledFrames = 0;
    dx12::gBurstNumber = dx12::gBurstIndex = 0;
    if (!dx12::CreateOwnObjects(owner.Get())) return false;
    id = dx12::IdOf(Object<ID3D12Resource>(swapchain->get_current_back_buffer().handle));
    writer.backend = "d3d12";
  }
  writer.Line(Json{{"type", "session"}, {"version", 1}, {"api", writer.backend}, {"schema", schema},
      {"pid", GetCurrentProcessId()}, {"session", writer.session}, {"source", "MFG-Unlocker"},
      {"revision", "1f02ce2b23b32855deae0174b1b5995e3531b483"},
      {"dx12_csrv_order", "gather_index"}, {"requested", writer.requested},
      {"backbuffer", {{"id", id}, {"w", desc.BufferDesc.Width}, {"h", desc.BufferDesc.Height},
                       {"format", static_cast<uint32_t>(desc.BufferDesc.Format)}, {"samples", desc.SampleDesc.Count}}}}.dump());
  return true;
}

inline void Detach(bool queue_available) {
  if (dx11::gImmediate.load()) {
    dx11::gSampling.store(false);
    dx11::gBurstThisFrame.store(false);
    dx11::gImmediate.store(nullptr);
    dx11::gDevice.store(nullptr);
    dx11::gImmediateState.ours = false;
    dx11::ResetState(dx11::gImmediateState);
    dx11::ReleaseFrameTargets();
    dx11::gResolve.Reset();
    dx11::gContexts.clear();
    dx11::gPending.clear();
    dx11::gSkipped.clear();
    dx11::gStaging.clear();
    dx11::gLists.clear();
    dx11::gMainDepth = nullptr;
    dx11::gMainDepthId = dx11::gMainDepthDraws = dx11::gBackBufferId = 0;
    dx11::gVelocity.fill(nullptr);
    dx11::gVelocityIds.fill(0);
    dx11::gResourceIds.clear();
    dx11::gTextures.clear();
    dx11::gRefreshed.clear();
    dx11::gShaderIds.clear();
    dx11::gMatrices.clear();
    dx11::gMatrixKeys.clear();
  }
  if (dx12::gDevice.load()) {
    dx12::StopRecording();
    if (!queue_available) dx12::gQueue.store(nullptr);
    dx12::DropCaptureObjects();
    dx12::gQueue.store(nullptr);
    dx12::gDevice.store(nullptr);
    dx12::gOutstanding.store(0);
    auto& core = *dx12::gCore;
    core.lists.clear();
    core.textures.clear();
    core.resourceIds.clear();
    core.refreshed.clear();
    core.backBufferIds.clear();
    core.mainDepthId = core.mainDepthDraws = 0;
    core.velocityIds.fill(0);
    dx12::gMainDepth.store(nullptr);
    for (auto& image : dx12::gVelocity) image.store(nullptr);
  }
  active.store(false, std::memory_order_release);
  selected = nullptr;
  device = nullptr;
}

inline void Stats(bool d12) {
  Json stats{{"type", "stats"}, {"frame", frame}, {"sampled_frames", d12 ? dx12::gSampledFrames : dx11::gSampledFrames},
             {"bursts", (writer.captured + (warming ? 0u : 1u)) / census_policy::kBurstFrames},
             {"main_depth", d12 ? dx12::gCore->mainDepthId : dx11::gMainDepthId},
             {"main_depth_draws", d12 ? dx12::gCore->mainDepthDraws : dx11::gMainDepthDraws},
             {"velocity_candidates", Json::array()}};
  for (const auto id : (d12 ? dx12::gCore->velocityIds : dx11::gVelocityIds)) {
    if (id) stats["velocity_candidates"].push_back(id);
  }
  if (d12) {
    stats.update({{"barriers", dx12::gTotals.barriers}, {"enhanced_barriers", dx12::gTotals.enhancedBarriers},
                  {"render_passes", dx12::gTotals.renderPasses}, {"execute_indirect", dx12::gTotals.indirect},
                  {"execute_bundle", dx12::gTotals.bundles}, {"unmapped_root_cbvs", dx12::gTotals.unmappedRootCbvs},
                  {"partial_lists", dx12::gPartialLists}, {"discarded_lists", dx12::gDiscardedLists},
                  {"barrier_hook_misses", missing_barrier_hooks.load()}, {"fence_timeouts", dx12::gFenceTimeouts}});
  }
  writer.Line(stats.dump());
}

// A timeline to learn targets, then consecutive triplets. A sparse scene
// or missing D does not suppress an RG burst. Stats report coverage, not
// proof that any texture is motion. The offline analyzer owns that question.
inline void BeforePresent(api::command_queue* queue, api::swapchain* swapchain) noexcept {
  if (!active.load(std::memory_order_acquire) || visiting || !queue || !swapchain) return;
  const auto api_type = queue->get_device()->get_api();
  if (api_type != api::device_api::d3d11 && api_type != api::device_api::d3d12) return;
  visiting = true;
  {
    std::unique_lock lock(session_mutex);
    const InjectedCommandScope injected;
    const bool d12 = api_type == api::device_api::d3d12;
    const auto same_queue = [&] { return !d12 || dx12::gQueue.load() == Object<ID3D12CommandQueue>(queue->get_native()); };
    if (!selected || selected == swapchain) {
      try {
        auto* chain = Object<IDXGISwapChain>(swapchain->get_native());
        if (!scene_feed::Enabled() || generation != scene_feed::Generation()) writer.Fail("scene_feed_disabled");
        if (writer.armed && !selected) {
          selected = swapchain;
          device = queue->get_device();
          if (!Attach(queue, swapchain, chain)) writer.Fail("census_device");
        } else if (writer.armed && (!same_queue() || queue->get_device() != device)) {
          writer.Fail("census_output_changed");
        } else if (writer.armed && !finishing) {
          ++frame;
          bool sampled = false;
          if (d12 && dx12::gPhase == dx12::Phase::eWindow) {
            dx12::gWindow.store(false);
            std::vector<dx12::Pass> passes;
            dx12::FinishSample(chain, frame, passes);
            if (--dx12::gRunFramesLeft == 0) {
              dx12::StopRecording();
              dx12::UpdateCandidates(chain, passes);
            } else {
              dx12::gPhase = dx12::Phase::eLeadIn;
            }
            sampled = true;
          } else if (!d12 && dx11::gSampling.exchange(false)) {
            dx11::FinishSample(chain, frame);
            sampled = true;
          }
          if (sampled) {
            if (warming || (writer.captured + 1) % census_policy::kBurstFrames == 0) Stats(d12);
            writer.Seal(!warming);
            warming = false;
          }
        }
        finishing = writer.armed;
      } catch (...) {
        writer.Fail("census_present");
      }
      if (!writer.armed) Detach(same_queue());
    }
  }
  visiting = false;
}
inline void AfterPresent(api::swapchain* swapchain) noexcept {
  if (!active.load(std::memory_order_acquire) || visiting) return;
  visiting = true;
  try {
    std::unique_lock lock(session_mutex);
    if (selected == swapchain && finishing && writer.armed && device) {
      finishing = false;
      if (device->get_api() == api::device_api::d3d11) {
        dx11::gBurstNumber = 1 + writer.captured / census_policy::kBurstFrames;
        dx11::gBurstIndex = writer.captured % census_policy::kBurstFrames;
        dx11::BeginSample(!warming);
      } else if (dx12::gPhase == dx12::Phase::eLeadIn) {
        dx12::OpenWindow();
      } else {
        dx12::gBurstNumber = 1 + writer.captured / census_policy::kBurstFrames;
        dx12::gBurstIndex = 0;
        dx12::BeginRun(!warming, warming ? 1u : census_policy::kBurstFrames);
      }
    }
  } catch (...) {
    std::unique_lock lock(session_mutex);
    writer.Fail("census_start");
  }
  visiting = false;
}
inline void Destroy(api::swapchain* swapchain, bool) {
  if (!active.load(std::memory_order_acquire) || visiting) return;
  visiting = true;
  {
    std::unique_lock lock(session_mutex);
    if (selected && selected == swapchain) {
      writer.Fail("census_output_destroyed");
      Detach(false);
    }
  }
  visiting = false;
}

inline void Install() {
#define NR_NEXUS_CENSUS_EVENT(name, method) reshade::register_event<reshade::addon_event::name>(&method)
  NR_NEXUS_CENSUS_EVENT(init_command_list, Reset);
  NR_NEXUS_CENSUS_EVENT(reset_command_list, Reset);
  NR_NEXUS_CENSUS_EVENT(close_command_list, Close);
  NR_NEXUS_CENSUS_EVENT(execute_command_list, Submit);
  NR_NEXUS_CENSUS_EVENT(execute_secondary_command_list, Secondary);
  NR_NEXUS_CENSUS_EVENT(bind_render_targets_and_depth_stencil, Bind);
  NR_NEXUS_CENSUS_EVENT(begin_render_pass, Begin);
  NR_NEXUS_CENSUS_EVENT(end_render_pass, End);
  NR_NEXUS_CENSUS_EVENT(draw, Draw);
  NR_NEXUS_CENSUS_EVENT(draw_indexed, Indexed);
  NR_NEXUS_CENSUS_EVENT(dispatch, Dispatch);
  NR_NEXUS_CENSUS_EVENT(draw_or_dispatch_indirect, Indirect);
  NR_NEXUS_CENSUS_EVENT(copy_resource, Copy);
  NR_NEXUS_CENSUS_EVENT(copy_texture_region, Region);
  NR_NEXUS_CENSUS_EVENT(resolve_texture_region, Resolve);
  NR_NEXUS_CENSUS_EVENT(clear_depth_stencil_view, ClearDepth);
  NR_NEXUS_CENSUS_EVENT(clear_render_target_view, ClearColor);
  NR_NEXUS_CENSUS_EVENT(update_buffer_region, Update);
  NR_NEXUS_CENSUS_EVENT(update_buffer_region_command, UpdateList);
  NR_NEXUS_CENSUS_EVENT(push_descriptors, Cbv);
  NR_NEXUS_CENSUS_EVENT(destroy_swapchain, Destroy);
#undef NR_NEXUS_CENSUS_EVENT
}

}  // namespace dev_census
