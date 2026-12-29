/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#define NR_NEXUS_CARRIER_HOST 1
#include "../temporal/presentmon_writer.hpp"
#include "../temporal/scene_rule.hpp"
#include "carrier_latency.hpp"
#include "color.hpp"
#include "depth_delivery.hpp"
#include "depth_import.hpp"
#include "display.hpp"
#include "identity.hpp"
#include "output_ready.hpp"
#include "output_request.hpp"
#include "protocol.hpp"
#include "scene_audit_dx12.hpp"
#include "scene_reprojection.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "diagnostics.hpp"
#endif

#pragma comment(lib, "advapi32.lib")

// The add-on publishes only after it has loaded the source game's catalog.
// The executable holds the add-on reference for the lifetime of the session.
extern "C" __declspec(dllexport) void WINAPI NexusBindCarrierSceneRulesV1(
    renodx::addons::dlss5::scene_feed::database::Exchange method) noexcept {
  renodx::addons::dlss5::scene_feed::database::BindHost(method);
}

namespace {
using namespace renodx::addons::dlss5::bridge;
using Microsoft::WRL::ComPtr;
namespace writer = renodx::addons::dlss5::temporal_backend::presentmon_writer;

class DirectWriter {
 public:
  template <typename Present>
  HRESULT Submit(HMODULE addon, IDXGISwapChain3* chain, const SourceIdentity& frame, Present present) noexcept {
    if (!TraceLoggingProviderEnabled(provider_, 5, 0) || !frame.visible || frame.editing || frame.redraw) return present();
    if (!queried_) {
      queried_ = true;
      HMODULE retained = nullptr;
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(addon), &retained)) {
        module_.reset(retained);
        if (retained == addon) {
          query_ = std::bit_cast<QueryCarrierDirect>(GetProcAddress(retained, "NexusQueryCarrierDirectV1"));
        }
      }
    }
    DirectStamp before, after;
    if (!query_ || !query_(sizeof(before), chain, &before) || !before.Matches(frame)) return present();
    writer::PresentReceipt receipt;
    receipt.Begin();
    const auto result = present();
    receipt.End();
    if (receipt && result == S_OK && query_(sizeof(after), chain, &after) && before == after) {
      receipt.Publish(before.physical, result, writer::Role::BASE, before.display_epoch, before.sequence, 0,
                      writer::Backend::CARRIER_DIRECT);
    }
    return result;
  }

 private:
  TraceLoggingHProvider provider_ = writer::Provider();
  std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> module_{nullptr, &FreeLibrary};
  QueryCarrierDirect query_ = nullptr;
  bool queried_ = false;
};

struct SlotRead {
  ComPtr<ID3D12Fence> reader;
  uint64_t point = 0;
  bool armed = false;

  // Only a missing or failed submission receipt needs a separate queue point.
  void Submitted(auto& view) noexcept {
    if (!view.value) return;
    point = view.value;
    reader.Attach(std::exchange(view.completion, nullptr));
  }

  bool Collect(ID3D12Device* device, ID3D12CommandQueue* queue, HANDLE progress) noexcept {
    if (!point) return true;
    if (point == UINT64_MAX) {
      // The verified direct queue executes the video list synchronously
      // inside Present. Retry a failed tail only here, after Present returned,
      // on that same queue. Never release on the earlier color-copy point.
      if ((!reader && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&reader))))
          || FAILED(queue->Signal(reader.Get(), 1))) return false;
      point = 1;
    }
    const auto completed = reader->GetCompletedValue();
    if (completed == UINT64_MAX) return false;
    if (completed < point) {
      // Arm only if the slot would otherwise be reusable now. Most readers
      // are already done by then. Normal collection also polls on every wake.
      if (!armed) armed = SUCCEEDED(reader->SetEventOnCompletion(point, progress));
      return false;
    }
    armed = false;
    point = 0;
    reader.Reset();
    return true;
  }
};

struct DepthImport {
  ComPtr<ID3D12Resource> image, other_image;
  std::array<ComPtr<ID3D12Resource>, MOTION_FORMATS.size()> motion, other_motion;
  ComPtr<ID3D12Resource> decoded, coverage, hudless;
  SlotRead guides, layer;

  bool Open(ID3D12Device* device, const Route& route, const auto& frame, ComPtr<ID3D12Resource>& texture,
            DepthImportPlan& plan, uint32_t index, uint64_t now, const auto& probe, const auto& report) noexcept {
    const auto open = [&]() -> DepthImportResult {
      ComPtr<ID3D12Resource> opened;
      const auto hr = device->OpenSharedHandle(Inherited(frame.texture), IID_PPV_ARGS(&opened));
      if (FAILED(hr)) return {hr, "open"};
      const auto desc = opened->GetDesc();
      constexpr auto forbidden = D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE
          | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
      if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Format != frame.format
          || desc.Width != route.width || desc.Height != route.height || desc.MipLevels != 1
          || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality
          || (desc.Flags & forbidden)) return {E_INVALIDARG, "description"};
      texture = std::move(opened);
      return {};
    };
    return plan.Offer(index, frame, guides.point || layer.point, now, probe, open, report);
  }

  void Offer(ID3D12Device* device, const Route& route, const DepthFrame& frame, SceneDelivery& scene,
             DepthImportPlan& plan, uint32_t index, uint64_t now, const auto& probe, const auto& report) noexcept {
    if (!ValidDepth(route, frame, scene.fields.has_depth)) return;
    auto& view = scene.depth;
    if (!Open(device, route, frame, image, plan, index, now, probe, report)) return;
    view.image = image.Get();
    view.history = {frame.resource_generation, frame.format, frame.reversed, frame.before_clear};
  }

  bool Collect(ID3D12Device* device, ID3D12CommandQueue* queue, HANDLE progress) noexcept {
    return guides.Collect(device, queue, progress) && layer.Collect(device, queue, progress);
  }
};

struct Import {
  ComPtr<ID3D12Resource> texture;
  ComPtr<ID3D12Fence> ready;
  OwnedHandle initial_texture, initial_fence;
  DepthImport depth;
  uint64_t armed = 0;
  uint64_t retired = 0;
  uint64_t last_value = 0;
  MotionFeedback feedback;
  uint64_t direct_motion = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  FenceObservation fence_observation;
#endif
};

struct Copy {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Resource> back_buffer;
  uint64_t submitted = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  Frame frame;
  int64_t acquired_qpc = 0;
  int64_t submitted_qpc = 0;
  int64_t presented_qpc = 0;
  uint64_t display_epoch = 0;
  HRESULT present_result = E_PENDING;
  HRESULT metadata_result = S_FALSE;
  bool metadata_temporal = false;
  CarrierDisplay::Target target;
  bool visible = false;
  bool editing = false;
  bool redraw = false;
  int64_t reusable_qpc = 0;
  AcquisitionTimes timing;
  SceneDiagnostics scene_sample;
#endif
};

// Lives inside the dedicated child. Every path after ExecuteCommandLists must
// keep the imports, back buffers, allocator and query heap alive until the GPU
// is done. The source can retire or close its private job independently.
struct OutputLifetime {
  CarrierDisplay& display;
  ID3D12Device* device;
  ID3D12CommandQueue* queue;
  ID3D12Fence* copied;
  HANDLE progress;
  std::array<Import, SLOT_COUNT>& imports;
  uint64_t submitted = 0;
  bool signaled = false;
  bool closed = false;

  bool ReadersDone() noexcept {
    for (auto& slot : imports) {
      if (!slot.depth.Collect(device, queue, progress)) return false;
    }
    return true;
  }

  HRESULT Close() noexcept {
    if (std::exchange(closed, true)) return S_OK;
    display.Update(false);
    PublishSourceIdentity({});
    if (!submitted) return S_OK;
    bool armed = false;
    for (;;) {
      const auto completed = copied->GetCompletedValue();
      if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
      if (completed >= submitted && ReadersDone()) return S_OK;
      const auto removed = device->GetDeviceRemovedReason();
      if (FAILED(removed)) return removed;
      // A failed Signal has no completion proof. Only retry it on this same
      // private queue. The parent watchdog bounds a nonresponsive child.
      if (!signaled) signaled = SUCCEEDED(queue->Signal(copied, submitted));
      if (signaled && !armed) armed = SUCCEEDED(copied->SetEventOnCompletion(submitted, progress));
      WaitForSingleObject(progress, armed ? 100 : 5);
    }
  }

  ~OutputLifetime() { Close(); }
};

int Run(Session* session, SceneSlot* extension, SceneLayout* layouts) {
  const auto route = session->route;
  auto fail = [&](Status status, HRESULT hr) {
    session->Report(status, hr);
    return static_cast<int>(status);
  };
  LARGE_INTEGER frequency{};
  QueryPerformanceFrequency(&frequency);
  if (!ValidRoute(route) || frequency.QuadPart != route.frequency
      || route.width != route.output_width || route.height != route.output_height
      || route.source_pid != GetProcessId(Inherited(route.source))) return fail(Status::INVALID_SESSION, E_INVALIDARG);
  OwnedHandle source(Inherited(route.source));
  OwnedHandle stop(Inherited(route.stop));
  OwnedHandle wake(Inherited(route.wake));
  const auto source_window = reinterpret_cast<HWND>(route.source_window);
  DWORD source_pid = 0;
  if (!GetWindowThreadProcessId(source_window, &source_pid) || source_pid != route.source_pid
      || WaitForSingleObject(source.get(), 0) != WAIT_TIMEOUT || WaitForSingleObject(stop.get(), 0) != WAIT_TIMEOUT) {
    return fail(Status::INVALID_SESSION, E_ABORT);
  }
  FullscreenBinding fullscreen(session->fullscreen);
  SourceTuningBinding source_tuning(session->source_tuning);
  session->Report(Status::OPENING);
  CarrierDisplay display;
  if (!display.Open(source_window, route.source_pid)) return fail(Status::OUTPUT_FAILED, E_HANDLE);
  SourceIdentity identity{
      .source_pid = route.source_pid, .source_bits = route.source_space.pointer_bits,
      .source_window = route.source_window, .output_window = reinterpret_cast<uintptr_t>(display.Window()),
      .generation = route.generation,
  };
  PublishSourceIdentity(identity);

  HRESULT hr = S_OK;
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter3> adapter;
  ComPtr<ID3D12Device> device;
  if (FAILED(hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))
      || FAILED(hr = factory->EnumAdapterByLuid(route.luid, IID_PPV_ARGS(&adapter)))
      || FAILED(hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
    return fail(Status::WRONG_ADAPTER, hr);
  }
  const auto actual = device->GetAdapterLuid();
  if (actual.HighPart != route.luid.HighPart || actual.LowPart != route.luid.LowPart) {
    return fail(Status::WRONG_ADAPTER, E_INVALIDARG);
  }
  std::array<Import, SLOT_COUNT> imports;
  for (uint32_t i = 0; i < SLOT_COUNT; ++i) {
    auto& slot = imports[i];
    OwnedHandle texture(Inherited(route.textures[i]));
    OwnedHandle fence(Inherited(route.fences[i]));
    if (FAILED(hr = device->OpenSharedHandle(texture.get(), IID_PPV_ARGS(&slot.texture)))
        || FAILED(hr = device->OpenSharedHandle(fence.get(), IID_PPV_ARGS(&slot.ready)))) return fail(Status::IMPORT_FAILED, hr);
    const auto desc = slot.texture->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width != route.width
        || desc.Height != route.height || desc.Format != route.format || desc.SampleDesc.Count != 1
        || desc.MipLevels != 1 || desc.DepthOrArraySize != 1) return fail(Status::IMPORT_FAILED, E_INVALIDARG);
    if (SceneChannel(route)) {
      // Keep the inherited numbers reserved for every source that can send
      // later duplicates, including DX11 temporal inputs without a DSV opt-in.
      slot.initial_texture = std::move(texture);
      slot.initial_fence = std::move(fence);
    }
  }

  ComPtr<ID3D12CommandQueue> queue;
  const D3D12_COMMAND_QUEUE_DESC commands{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (FAILED(hr = device->CreateCommandQueue(&commands, IID_PPV_ARGS(&queue)))) return fail(Status::OUTPUT_FAILED, hr);
  ComPtr<IDXGIFactory5> tearing_factory;
  BOOL tearing = FALSE;
  if (SUCCEEDED(factory.As(&tearing_factory))) {
    tearing_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));
  }
  DXGI_SWAP_CHAIN_DESC1 desc{
      .Width = route.output_width, .Height = route.output_height, .Format = route.format,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT,
      .BufferCount = SLOT_COUNT, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .AlphaMode = DXGI_ALPHA_MODE_IGNORE,
      .Flags = static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
               | (tearing ? static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) : 0u),
  };
  ComPtr<IDXGISwapChain3> chain;
  OwnedHandle pacing;
  OutputQueueLimit queue_limit;
  CarrierLatencyBinding latency_binding;
  UINT requested_limit = 1;
  bool can_present = false;
  const auto refresh_pacing = [&](bool reset = false) {
    if (!latency_binding.Rebind(ReadCarrierLatencyOwner(chain.Get()), reset)) return false;
    queue_limit = {};
    const auto handle = (latency_binding.UsesWaitable() ? chain->GetFrameLatencyWaitableObject() : nullptr);
    pacing.reset(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
    identity.carrier_queue_limit = pacing ? queue_limit.Apply(chain.Get(), requested_limit) : 0;
    can_present = !pacing;
    return true;
  };
  HdrDelivery hdr_delivery;
  DirectWriter direct_writer;
  auto open_output = [&]() -> HRESULT {
    ComPtr<IDXGISwapChain1> created;
    auto result = factory->CreateSwapChainForHwnd(queue.Get(), display.Window(), &desc, nullptr, nullptr, &created);
    if (FAILED(result) || FAILED(result = created.As(&chain))) return result;
    factory->MakeWindowAssociation(display.Window(), DXGI_MWA_NO_ALT_ENTER);
    if (FAILED(result = SetCarrierColor(chain.Get(), route.color))) return result;
    refresh_pacing(true);
    return S_OK;
  };
  if (FAILED(hr = open_output())) return fail(chain ? Status::COLOR_UNSUPPORTED : Status::OUTPUT_FAILED, hr);

  // Loading the matching add-on is a prerequisite for handing the window to
  // the carrier. It does not assert that any particular provider has run.
  const auto addon = GetModuleHandleW(L"renodx-dlss5.addon64");
  const auto host = GetModuleHandleW(L"dxgi.dll");
  if (!addon || !host || !GetProcAddress(host, "ReShadeRegisterAddon")) return fail(Status::HOST_MISSING, E_NOINTERFACE);
  SceneRequestWindow scene_requests;
  DepthImportPlan depth_plan, other_depth_plan, decoded_plan, coverage_plan, hudless_plan;
  std::array<DepthImportPlan, MOTION_FORMATS.size()> motion_plans, other_motion_plans;
  const auto depth_support = [&](DXGI_FORMAT format) -> HRESULT {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{.Format = format};
    auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD;
    if (format != DXGI_FORMAT_R8_UINT) required |= D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
    const auto checked = device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support));
    if (FAILED(checked)) return checked;
    return (support.Support1 & required) == required ? S_OK : DXGI_ERROR_UNSUPPORTED;
  };
  const auto depth_report = [&](uint32_t index, DXGI_FORMAT format, DepthImportResult failure,
                                DepthDemand next, uint32_t delay) {
    char text[224]{};
    std::snprintf(text, sizeof(text), "NR-BRIDGE %s_import generation=%llu sequence=%llu slot=%d "
        "format=%u stage=%s hr=%08lx demand=%ld retry_ms=%u",
        format == DXGI_FORMAT_R8_UINT ? "coverage" : MotionFormat(format) ? "motion" : format == route.format ? "hudless" : "depth",
        route.generation, identity.sequence,
        index == SLOT_COUNT ? -1 : static_cast<int>(index), static_cast<UINT>(format), failure.stage,
        static_cast<unsigned long>(failure.hr), static_cast<LONG>(next), delay);
    using Log = void (*)(void*, int, const char*);
    const auto log = std::bit_cast<Log>(GetProcAddress(host, "ReShadeLogMessage"));
    if (log) log(nullptr, 2, text);
    else OutputDebugStringA(text);
  };
  std::wstring path(32768, L'\0');
  const DWORD length = GetModuleFileNameW(addon, path.data(), static_cast<DWORD>(path.size()));
  if (!length || length >= path.size()) return fail(Status::HOST_MISSING, E_ACCESSDENIED);
  path.resize(length);
  DWORD ignored = 0;
  std::vector<std::byte> info(GetFileVersionInfoSizeW(path.c_str(), &ignored));
  void* version = nullptr;
  UINT size = 0;
  if (info.empty() || !GetFileVersionInfoW(path.c_str(), 0, static_cast<DWORD>(info.size()), info.data())
      || !VerQueryValueA(info.data(), "\\StringFileInfo\\040904b0\\ProductVersion", &version, &size)
      || size != sizeof(NR_NEXUS_VERSION) || std::memcmp(version, NR_NEXUS_VERSION, sizeof(NR_NEXUS_VERSION))) {
    return fail(Status::HOST_MISSING, HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH));
  }
  HMODULE retained_addon = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(addon), &retained_addon)) {
    return fail(Status::HOST_MISSING, HRESULT_FROM_WIN32(GetLastError()));
  }
  namespace feed = renodx::addons::dlss5::scene_feed;
  const auto release_addon = [](HMODULE module) noexcept {
    NexusBindCarrierSceneRulesV1(nullptr);
    feed::exchange_motion_reading = nullptr;
    FreeLibrary(module);
  };
  std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(release_addon)> addon_hold(retained_addon, release_addon);
  feed::exchange_motion_reading = std::bit_cast<feed::ExchangeMotionReading>(
      GetProcAddress(addon_hold.get(), "NexusCarrierMotionReadingV1"));
  const auto query_output = std::bit_cast<QueryOutput>(GetProcAddress(addon_hold.get(), "NexusQueryCarrierOutputV1"));
  const auto query_limit = std::bit_cast<QueryQueueLimit>(GetProcAddress(addon_hold.get(), "NexusQueryCarrierQueueLimitV1"));
  const auto exchange_menu = std::bit_cast<ExchangeCarrierMenu>(
      GetProcAddress(addon_hold.get(), "NexusExchangeCarrierMenuV1"));
  const auto update_limit = [&]() {
    if (!query_limit) return;
    const auto value = query_limit();
    if (value != 1 && value != 2) return;
    requested_limit = value;
    if (pacing) {
      identity.carrier_queue_limit = queue_limit.Apply(chain.Get(), requested_limit);
    }
  };
  update_limit();
  const auto begin_output = std::bit_cast<BeginOutput>(GetProcAddress(addon_hold.get(), "NexusBeginCarrierOutputV1"));
  const auto end_output = std::bit_cast<EndOutput>(GetProcAddress(addon_hold.get(), "NexusEndCarrierOutputV1"));
  OutputChanges changes;
  OutputRequest request;
  if (query_output && query_output(sizeof(request), route.width, route.height, &request)) changes.Bound(request);
  ULONGLONG next_check = 0;
  OwnedHandle progress(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  ComPtr<ID3D12Fence> copied;
  if (!progress || FAILED(hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copied)))) {
    return fail(Status::OUTPUT_FAILED, progress ? hr : E_HANDLE);
  }
  std::array<Copy, SLOT_COUNT> copies;
  for (auto& copy : copies) {
    if (FAILED(hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&copy.allocator)))
        || FAILED(hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, copy.allocator.Get(), nullptr,
                                                  IID_PPV_ARGS(&copy.list)))
        || FAILED(hr = copy.list->Close())) return fail(Status::OUTPUT_FAILED, hr);
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  Diagnostics diagnostics;
  ComPtr<ID3D12QueryHeap> queries;
  ComPtr<ID3D12Resource> timestamps;
  uint64_t gpu_frequency = 0;
  constexpr UINT query_count = SLOT_COUNT * 2;
  int64_t pacing_ready_qpc = 0;
  const bool observe = diagnostics.Start(session, adapter.Get(), identity.output_window);
  uint32_t pending_flags = 0;
  bool pending_visible = false;
  if (observe) {
    const D3D12_QUERY_HEAP_DESC heap{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = query_count};
    const D3D12_HEAP_PROPERTIES readback{.Type = D3D12_HEAP_TYPE_READBACK, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC buffer{
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = sizeof(uint64_t) * query_count, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    };
    if (FAILED(queue->GetTimestampFrequency(&gpu_frequency)) || !gpu_frequency
        || FAILED(device->CreateQueryHeap(&heap, IID_PPV_ARGS(&queries)))
        || FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                  nullptr, IID_PPV_ARGS(&timestamps)))) queries.Reset();
  }
#endif
  MotionAudit12 audit;
  CameraHistory audit_cameras;
  OutputLifetime output{display, device.Get(), queue.Get(), copied.Get(), progress.get(), imports};
  auto bound_target = display.CurrentTarget();
  auto pending_target = bound_target;
  ULONGLONG target_changed = 0;
  PresentedImage last_present;
  OutputReveal reveal;
  uint32_t retained = SLOT_COUNT;
  session->Report(Status::RUNNING);

  auto release_import = [&](uint32_t index, uint64_t completed) {
    auto& slot = imports[index];
    if (!slot.retired || slot.retired > completed || !slot.depth.Collect(device.Get(), queue.Get(), progress.get())) return;
    slot.retired = 0;
    auto& box = session->slots[index];
    if (extension) {
      const auto feedback = std::exchange(slot.feedback, MotionFeedback{});
      const auto direct_motion = std::exchange(slot.direct_motion, 0);
      if (feedback.sequence > scene_requests.retired_through && session->RequestedScene()) {
        extension[index].feedback = feedback;
        if (layouts) layouts[index].direct_motion = direct_motion;
      }
    }
    box.Publish(Owner::FREE);
  };

  auto collect = [&](uint64_t completed) {
    for (uint32_t i = 0; i < SLOT_COUNT; ++i) {
      if (i != retained) release_import(i, completed);
      auto& copy = copies[i];
      if (!copy.submitted || copy.submitted > completed) continue;
      copy.back_buffer.Reset();
#if defined(NR_NEXUS_DEV_CONTROL)
      if (observe) copy.reusable_qpc = Counter();
      double microseconds = -1;
      if (queries) {
        const auto offset = sizeof(uint64_t) * 2 * i;
        const D3D12_RANGE read{offset, offset + 2 * sizeof(uint64_t)};
        void* mapped = nullptr;
        if (SUCCEEDED(timestamps->Map(0, &read, &mapped))) {
          const auto* values = static_cast<const uint64_t*>(mapped) + i * 2;
          if (values[1] >= values[0]) {
            microseconds = static_cast<double>(values[1] - values[0]) * 1.0e6 / static_cast<double>(gpu_frequency);
          }
          const D3D12_RANGE none{};
          timestamps->Unmap(0, &none);
        }
      }
      diagnostics.Record(copy.frame, copy.acquired_qpc, copy.submitted_qpc, copy.presented_qpc, copy.visible, copy.editing,
                         copy.redraw, microseconds, copy.display_epoch, copy.present_result, copy.metadata_result,
                         copy.metadata_temporal, copy.target.width, copy.target.height, copy.timing, copy.scene_sample);
#endif
      copy.submitted = 0;
    }
  };

  for (;;) {
    InterlockedIncrement(&session->heartbeat);
    if (WaitForSingleObject(stop.get(), 0) != WAIT_TIMEOUT || WaitForSingleObject(source.get(), 0) != WAIT_TIMEOUT) break;
#if defined(NR_NEXUS_DEV_CONTROL)
    // A completed source signal wakes this loop even if DXGI is still pacing.
    // Observe only previously armed fences, without claiming a mailbox or
    // changing which image production will select.
    if (observe) {
      for (auto& slot : imports) {
        auto& observation = slot.fence_observation;
        if (!observation.value || observation.ready) continue;
        const auto before = Counter();
        const auto completed = slot.ready->GetCompletedValue();
        observation.Observe(completed, before, Counter());
      }
    }
#endif
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    const auto now = GetTickCount64();
    const bool fresh = last_present.Fresh(now);
    // Observe the idle interval before expiry. A new source frame may wake
    // this loop just as the ordinary freshness threshold is crossed.
    const bool hold = identity.visible && last_present.Hold(now, static_cast<uint64_t>(session->source_sequence));
    const bool was_editing = display.Editing();
    if (!display.Update(fresh, hold)) break;
    if (exchange_menu) {
      if (display.TakeLegacyToggle()) {
        exchange_menu(display.Editing() ? CarrierMenuCommand::OPEN_FLOATING : CarrierMenuCommand::CLOSE);
      } else if (was_editing && !display.Editing()) {
        exchange_menu(CarrierMenuCommand::CLOSE);
      }
      const bool requested = exchange_menu(CarrierMenuCommand::QUERY) != CarrierMenuState::CLOSED;
      if (requested != display.Editing() && !display.RequestEditing(requested) && requested) {
        exchange_menu(CarrierMenuCommand::CLOSE);
      }
    }
    bool visible = display.Visible();
    const bool editing = display.Editing();
    if ((identity.visible != 0) != visible || (identity.editing != 0) != editing) {
      identity.visible = visible;
      identity.editing = editing;
      identity.display_epoch = PublishSourceIdentity(identity);
      InterlockedExchange(&session->visible, visible);
      InterlockedExchange(&session->editing, editing);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (pending_visible && visible) {
        diagnostics.Output(Counter(), identity.sequence, identity.display_epoch, pending_flags, "visible");
        pending_visible = false;
      }
#endif
    }
    const auto completed = copied->GetCompletedValue();
    if (completed == UINT64_MAX) return fail(Status::DEVICE_LOST, device->GetDeviceRemovedReason());
    collect(completed);
    // A retained SDK owner can change on the preceding Present without a
    // physical swapchain rebuild. Refresh the application capacity before
    // claiming a new source or consuming any previously cached permit.
    const bool latency_changed = refresh_pacing();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (latency_changed) pacing_ready_qpc = 0;
#else
    (void)latency_changed;
#endif
    // A borderless game can change only its client area or output monitor.
    // Give the temporal owner the original logical input again so it can
    // recompute the physical SR/HDR extent without reallocating the IPC ring.
    const auto target = display.CurrentTarget();
    if (target != pending_target) {
      pending_target = target;
      target_changed = now;
    }
    bool rebuild = false;
    if (visible && now >= next_check) {
      next_check = now + 50;
      update_limit();
      rebuild = !editing && query_output && query_output(sizeof(request), route.width, route.height, &request)
          && changes.Ready(request, now);
    }
    if (rebuild || (visible && target != bound_target && now - target_changed >= 80)) {
      if (completed < output.submitted || !output.ReadersDone()) {
        if (rebuild) next_check = 0;
        const HANDLE wait[] = {stop.get(), source.get(), progress.get()};
        if (MsgWaitForMultipleObjectsEx(3, wait, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
          return fail(Status::OUTPUT_FAILED, HRESULT_FROM_WIN32(GetLastError()));
        }
        continue;
      }
      if (rebuild) {
        // Factory-level attachments cannot be added by ResizeBuffers. Keep
        // the same HWND, queue, shared slots and source generation. Release
        // all private references before assigning the HWND another flip chain.
        // The first provider start can take seconds. Return presentation
        // to the game before releasing the old flip chain. A new carrier
        // frame must actually complete Present before this window is shown.
#if defined(NR_NEXUS_DEV_CONTROL)
        if (observe) {
          pending_flags = request.Flags();
          diagnostics.Output(Counter(), identity.sequence + 1, identity.display_epoch + 1, pending_flags, "source");
        }
#endif
        if (!display.Update(false)) break;
        last_present = {};
        reveal = {};
        visible = false;
        identity.visible = false;
        identity.display_epoch = PublishSourceIdentity(identity);
        InterlockedExchange(&session->visible, FALSE);
        OutputTransfer transfer(begin_output, end_output, request, chain.Get(), queue.Get());
        pacing.reset();
        chain.Reset();
        hr = open_output();
        const bool installed = transfer.Complete(SUCCEEDED(hr) ? chain.Get() : nullptr);
        if (FAILED(hr)) return fail(chain ? Status::COLOR_UNSUPPORTED : Status::OUTPUT_FAILED, hr);
        changes.Completed(request, installed);
        can_present = !pacing || WaitForSingleObject(pacing.get(), 0) == WAIT_OBJECT_0;
      } else {
        if (FAILED(hr = chain->ResizeBuffers(0, route.width, route.height, route.format, desc.Flags))) {
          return fail(Status::OUTPUT_FAILED, hr);
        }
        if (FAILED(hr = SetCarrierColor(chain.Get(), route.color))) return fail(Status::COLOR_UNSUPPORTED, hr);
        if (latency_binding.owner != CARRIER_PHYSICAL_LATENCY
            || ReadCarrierLatencyOwner(chain.Get()) != CARRIER_PHYSICAL_LATENCY) {
          refresh_pacing(true);
        } else {
          identity.carrier_queue_limit = pacing ? queue_limit.Apply(chain.Get(), requested_limit, true) : 0;
        }
        last_present.sequence = 0;
      }
      hdr_delivery = {};
      bound_target = target;
      identity.display_epoch = PublishSourceIdentity(identity, true);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (observe && rebuild) {
        diagnostics.Output(Counter(), identity.sequence + 1, identity.display_epoch, pending_flags, "created");
        pending_visible = true;
      }
#endif
    }
    const auto index = static_cast<uint32_t>(output.submitted % SLOT_COUNT);
    auto& copy = copies[index];
    uint32_t selected = SLOT_COUNT;
    Frame frame{};
    if (!can_present && WaitForSingleObject(pacing.get(), 0) == WAIT_OBJECT_0) {
      can_present = true;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (observe) pacing_ready_qpc = Counter();
#endif
    }
    can_present = queue_limit.CanPresent(can_present, now);
    if (can_present && !copy.submitted) {
      for (uint32_t i = 0; i < SLOT_COUNT; ++i) {
        auto& box = session->slots[i];
        if (!box.Claim(Owner::POSTED, Owner::RECEIVER)) continue;
        auto& slot = imports[i];
        const auto candidate = box.frame;
        if (!candidate.sequence || candidate.ready_value <= slot.last_value || candidate.source_qpc <= 0
            || !ValidFrameMetadata(route, candidate)
            || candidate.submitted_qpc < candidate.source_qpc || candidate.input_qpc > candidate.source_qpc) {
          return fail(Status::INVALID_SESSION, E_INVALIDARG);
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto before = observe ? Counter() : 0;
#endif
        const auto ready = slot.ready->GetCompletedValue();
        if (ready == UINT64_MAX) return fail(Status::DEVICE_LOST, device->GetDeviceRemovedReason());
        if (ready < candidate.ready_value) {
#if defined(NR_NEXUS_DEV_CONTROL)
          if (observe) slot.fence_observation.Pending(candidate.ready_value, before);
#endif
          if (slot.armed != candidate.ready_value) {
            if (FAILED(hr = slot.ready->SetEventOnCompletion(candidate.ready_value, progress.get()))) {
              return fail(Status::IMPORT_FAILED, hr);
            }
            slot.armed = candidate.ready_value;
          }
          box.Publish(Owner::POSTED);
          continue;
        }
        slot.last_value = candidate.ready_value;
        if (candidate.sequence <= (std::max)(identity.sequence, frame.sequence)) {
          box.Publish(Owner::FREE);
          InterlockedIncrement(&session->superseded);
          continue;
        }
        if (selected != SLOT_COUNT) {
          session->slots[selected].Publish(Owner::FREE);
          InterlockedIncrement(&session->superseded);
        }
        frame = candidate;
        selected = i;
      }
    }
    // Keep one immutable image for the menu when the game pauses on focus
    // loss. The next real base frame retires it. No UI repeat counts as input.
    const bool redraw = selected == SLOT_COUNT && can_present && !copy.submitted
        && editing && retained != SLOT_COUNT && now - last_present.time >= 33;
    if (redraw) {
      selected = retained;
      frame = session->slots[selected].frame;
    }
    if (selected == SLOT_COUNT) {
      const HANDLE wait[] = {stop.get(), source.get(), wake.get(), progress.get(), pacing.get()};
      const DWORD count = (can_present ? 4 : 5);
      const auto timeout = queue_limit.WaitTimeout(now, editing ? 16 : 50);
      const auto result = MsgWaitForMultipleObjectsEx(count, wait, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
      if (result == WAIT_FAILED) return fail(Status::OUTPUT_FAILED, HRESULT_FROM_WIN32(GetLastError()));
      if (count == 5 && result == WAIT_OBJECT_0 + 4) {
        can_present = true;
#if defined(NR_NEXUS_DEV_CONTROL)
        if (observe) pacing_ready_qpc = Counter();
#endif
      }
      continue;
    }

#if defined(NR_NEXUS_DEV_CONTROL)
    copy.frame = frame;
    copy.scene_sample = {};
    copy.acquired_qpc = Counter();
    copy.visible = visible;
    copy.editing = editing;
    copy.redraw = redraw;
    auto& observation = imports[selected].fence_observation;
    copy.timing = redraw ? AcquisitionTimes{} : observation.Times(frame.ready_value, pacing_ready_qpc, copy.reusable_qpc);
    observation = {};
    pacing_ready_qpc = 0;
#endif
    auto& input = imports[selected];
    identity.sequence = frame.sequence;
    identity.source_qpc = frame.source_qpc;
    identity.input_qpc = (redraw ? 0 : frame.input_qpc);
    identity.input_ping = (redraw ? 0 : frame.input_ping);
    identity.redraw = redraw;
    identity.display_epoch = PublishSourceIdentity(identity);
#if defined(NR_NEXUS_DEV_CONTROL)
    copy.display_epoch = identity.display_epoch;
#endif
    if (FAILED(hr = chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&copy.back_buffer)))
        || FAILED(hr = copy.allocator->Reset()) || FAILED(hr = copy.list->Reset(copy.allocator.Get(), nullptr))) {
      return fail(Status::OUTPUT_FAILED, hr);
    }
    const auto buffer = copy.back_buffer->GetDesc();
    if (buffer.Width != route.width || buffer.Height != route.height || ShareFormat(buffer.Format) != route.format
        || buffer.SampleDesc.Count != 1) return fail(Status::COLOR_UNSUPPORTED, E_INVALIDARG);

    D3D12_RESOURCE_BARRIER barriers[] = {
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {input.texture.Get(), 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {copy.back_buffer.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST}},
    };
#if defined(NR_NEXUS_DEV_CONTROL)
    if (queries) copy.list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * index);
#endif
    copy.list->ResourceBarrier(2, barriers);
    copy.list->CopyResource(copy.back_buffer.Get(), input.texture.Get());
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    copy.list->ResourceBarrier(2, barriers);

    // Keep the submitted color, input timing and HDR metadata, including
    // during reactivation. Only filter our local copy of the optional fields.
#if defined(NR_NEXUS_DEV_CONTROL)
    SceneRuleDelivery traced{};
    auto& delivery = traced.layers;
#else
    SceneLayerDelivery delivery{};
#endif
    auto& packet = delivery.sample;
    auto& extra = packet.delivery;
    auto& scene = extra.scene;
    auto& view = scene.depth;
    const bool transfer = SceneChannel(route);
    const bool source_scene = transfer && !redraw && !editing && session->RequestedScene();
    const auto other = source_scene && extension && frame.sequence > scene_requests.retired_through
        ? extension[selected].other : SceneSample{};
    const auto layout = (source_scene && layouts && frame.sequence > scene_requests.retired_through
        ? layouts[selected] : SceneLayout{});
    auto& facts = packet.facts;
    facts = other.facts;
    facts.depth_flipped = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    copy.scene_sample.source_game_reset = facts.reset;
    copy.scene_sample.source_jitter_known = facts.jitter_known;
    copy.scene_sample.source_other_motion = other.motion.texture != 0;
    copy.scene_sample.source_other_depth = other.depth.texture != 0;
    copy.scene_sample.source_coverage = other.coverage != 0;
#endif
    scene_requests.Filter(frame);
    view = {.key = {identity.generation, identity.sequence, identity.display_epoch},
            .application = chain.Get(), .application_color = copy.back_buffer.Get(),
            .queue = queue.Get(), .device = device.Get(), .width = route.width, .height = route.height};
    if (source_scene) scene.Source(route, frame);
    if (facts.reset) {
      audit.Discontinuity();
      audit_cameras = {};
    }
    MotionAlternates12 choices;
    if (source_scene && session->RequestedDepth() != DepthDemand::NONE) {
      if (frame.depth.texture && (!frame.scene.has_depth || scene.fields.has_depth)) {
        input.depth.Offer(device.Get(), route, frame.depth, scene, depth_plan, selected, now, depth_support, depth_report);
      }
      if (ValidDepth(route, other.depth)
          && input.depth.Open(device.Get(), route, other.depth, input.depth.other_image, other_depth_plan, selected,
                              now, depth_support, depth_report)) {
        const auto width = facts.other_depth_width ? facts.other_depth_width : route.width;
        const auto height = facts.other_depth_height ? facts.other_depth_height : route.height;
        choices.other_depth = {.resource = input.depth.other_image.Get(), .key = facts.other_depth_key,
                               .format = other.depth.format, .width = width, .height = height, .reversed = true};
#if defined(NR_NEXUS_DEV_CONTROL)
        copy.scene_sample.other_depth_loaded = true;
#endif
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      copy.scene_sample.depth_loaded = view.image != nullptr;
#endif
      if (view.image) {
        choices.depth = {.resource = view.image, .key = facts.depth_key ? facts.depth_key : frame.depth.resource_generation,
                         .format = frame.depth.format, .width = scene.fields.has_depth ? scene.fields.width : route.width,
                         .height = scene.fields.has_depth ? scene.fields.height : route.height, .reversed = true};
      } else if (choices.other_depth.Readable()) {
        choices.depth = std::exchange(choices.other_depth, {});
        view.image = choices.depth.resource;
        view.history = {other.depth.resource_generation, other.depth.format, other.depth.reversed, other.depth.before_clear};
        facts.depth_key = choices.depth.key;
        facts.reversed_known = facts.other_reversed_known;
        facts.bottom_up = facts.other_bottom_up;
        if (other.depth.camera) scene.camera = other.depth.camera;
        scene.fields.has_depth = SceneFrame::SEPARATE_DEPTH;
        scene.fields.depth_width = static_cast<uint16_t>(choices.depth.width);
        scene.fields.depth_height = static_cast<uint16_t>(choices.depth.height);
      }
    }
    // Compare the actual source color, before any output processing. The
    // audit, color copy and decoded plane share this slot's GPU timeline.
    ID3D12Resource* decoded = nullptr;
    renodx::addons::dlss5::temporal_backend::SparseMotionDx12 sparse;
    const bool wants_motion = source_scene && session->RequestedMotion();
    struct MotionPlane {
      uint64_t texture;
      DXGI_FORMAT format = DXGI_FORMAT_R16G16_FLOAT;
    };
    const auto imported = [&]() -> ID3D12Resource* {
      if (!wants_motion || !ValidMotion(route, frame.scene)) return nullptr;
      return input.depth.Open(device.Get(), route, MotionPlane{frame.scene.motion}, input.depth.decoded,
                              decoded_plan, selected, now, depth_support, depth_report)
          ? input.depth.decoded.Get() : nullptr;
    }();
    auto raw = frame.candidate;
    if (SceneCandidates(route) && source_scene) {
      const bool need_raw = wants_motion && (!imported || frame.scene.kind != MotionKind::DISCOVERED);
      const auto open_motion = [&](const MotionCandidate& candidate, auto& planes, auto& plans) -> ID3D12Resource* {
        if (!need_raw || !ValidCandidate(route, candidate)) return nullptr;
        const auto plane = MotionFormatIndex(candidate.format);
        return input.depth.Open(device.Get(), route, candidate, planes[plane], plans[plane],
                                selected, now, depth_support, depth_report) ? planes[plane].Get() : nullptr;
      };
      auto* vectors = open_motion(raw, input.depth.motion, motion_plans);
      auto* alternate = open_motion(other.motion, input.depth.other_motion, other_motion_plans);
      auto motion_layout = layout.motion_layout;
#if defined(NR_NEXUS_DEV_CONTROL)
      copy.scene_sample.motion_loaded = vectors != nullptr;
      copy.scene_sample.other_motion_loaded = alternate != nullptr;
#endif
      if (!vectors && alternate) {
        raw = other.motion;
        vectors = alternate;
        motion_layout = layout.other_motion_layout;
      } else if (alternate) {
        if (motion_layout == layout.other_motion_layout) {
          motion_layout = 0;
        }
        choices.motion = {.resource = alternate, .key = other.motion.key, .format = other.motion.format,
                          .width = other.motion.width, .height = other.motion.height};
      }
      const auto reference = vectors ? raw.reference : facts.reference;
      renodx::addons::dlss5::temporal_backend::SceneMotionDx12 camera{};
      const bool near_one = facts.camera_direction_known ? facts.camera_reversed : view.history.reversed != 0;
      const bool absolute = audit_cameras.Advance(scene.camera, near_one,
                                                  frame.sequence, reference, camera.camera);
      if (absolute || (scene.fields.camera_known && scene.fields.reference == reference
                       && ::scene_feed::live_policy::UnrealCamera(scene.fields.clip_to_previous.data(), camera.camera))) {
        choices.camera = &camera;
      }
      // A depth comparison can finish after the producer stops sampling its
      // secondary texture. Collect that result even on a base without motion.
      audit.SetReadingLayout({.route = renodx::addons::dlss5::scene_feed::ReadingLayout::Route::CARRIER,
                              .depth = choices.depth.format,
                              .same_grid = choices.depth.resource && choices.depth.width == raw.width
                                        && choices.depth.height == raw.height,
                              .source_layout = motion_layout});
      decoded = audit.Record(device.Get(), copy.list.Get(), input.texture.Get(), vectors, vectors ? raw.key : 0,
                             frame.sequence, reference, selected, completed, output.submitted + 1,
                             vectors ? raw.width : route.width, vectors ? raw.height : route.height,
                             D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON, raw.format,
                             static_cast<::scene_feed::engine_motion::Family>(frame.motion_family), &sparse, &choices);
      facts.depth_flipped = choices.depth.resource && audit.DepthRows(choices.depth.key).flipped;
      // Only a phase measured on the depth camera follows D. Explicit
      // SDK phases and our screen-space viewport shift already follow C.
      if (facts.depth_flipped && scene.fields.jitter_known == 1 && !facts.jitter_declared) {
        scene.fields.jitter_v = -scene.fields.jitter_v;
      }
      if (extension) audit.TakeFeedback(input.feedback, &input.direct_motion);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (queries) {
      copy.list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * index + 1);
      copy.list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * index, 2, timestamps.Get(),
                                  2 * index * sizeof(uint64_t));
    }
#endif
    // Wait is only a queue visibility barrier for a value already observed
    // complete. Loss of either process cannot orphan a future GPU wait.
    if (FAILED(hr = copy.list->Close()) || FAILED(hr = queue->Wait(input.ready.Get(), frame.ready_value))) {
      return fail(Status::DEVICE_LOST, hr);
    }
    ID3D12CommandList* lists[] = {copy.list.Get()};
    ++output.submitted;
    output.signaled = false;
    queue->ExecuteCommandLists(1, lists);
    if (FAILED(hr = queue->Signal(copied.Get(), output.submitted))) return fail(Status::DEVICE_LOST, hr);
    output.signaled = true;
    if (FAILED(hr = copied->SetEventOnCompletion(output.submitted, progress.get()))) return fail(Status::DEVICE_LOST, hr);
    copy.submitted = output.submitted;
    input.retired = output.submitted;
    // Once a newer image is retained, the editor cannot request the old
    // image. Return its completed slot before the potentially paced Present.
    if (retained != SLOT_COUNT && retained != selected) release_import(retained, completed);
    retained = selected;
    // Metadata travels with the selected image. A skipped or superseded image
    // cannot change the signal on behalf of a different frame.
    [[maybe_unused]] const auto metadata_result = hdr_delivery.Apply(chain.Get(), route, frame);
#if defined(NR_NEXUS_DEV_CONTROL)
    copy.metadata_result = metadata_result;
    copy.metadata_temporal = metadata_result == S_OK && hdr_delivery.TemporalOwner();
    copy.target = bound_target;
#endif
    const auto present = [&] {
#if defined(NR_NEXUS_DEV_CONTROL)
      copy.submitted_qpc = Counter();
#endif
      const auto result = chain->Present(0, tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
#if defined(NR_NEXUS_DEV_CONTROL)
      copy.presented_qpc = Counter();
      copy.present_result = result;
#endif
      return result;
    };
    if (!redraw) {
      // A color-only source may still control its own resolution. Share
      // the same frame-local request without asking it for GPU handles.
      const auto lens = scene_requests.Lens(*session, selected);
      extra.projection = lens.kind;
      extra.vertical_focal = lens.vertical_focal;
      if (decoded) {
        extra.sparse = sparse;
        scene.Decoded(decoded, raw);
#if defined(NR_NEXUS_DEV_CONTROL)
        traced.decoder = audit.Decoder();
#endif
        facts.reference = raw.reference;
      } else {
        scene.motion = imported;
        if (imported && ValidSceneHandle(route, other.coverage)
            && input.depth.Open(device.Get(), route, MotionPlane{other.coverage, DXGI_FORMAT_R8_UINT},
                                input.depth.coverage, coverage_plan, selected, now, depth_support, depth_report)) {
          packet.coverage = input.depth.coverage.Get();
        }
      }
      if (!editing && SceneLayers(route)) {
        if (scene_requests.NothingOver(*session, selected)) extra.layer = SceneDeliveryEx::NOTHING_OVER;
        const auto handle = scene_requests.Hudless(*session, selected);
        struct ColorPlane {
          uint64_t texture;
          DXGI_FORMAT format;
        };
        if (ValidSceneHandle(route, handle)
            && input.depth.Open(device.Get(), route, ColorPlane{handle, route.format}, input.depth.hudless,
                                hudless_plan, selected, now, depth_support, depth_report)) {
          extra.hudless = input.depth.hudless.Get();
          delivery.layer = layout.layer;
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      copy.scene_sample.imported = !decoded && imported;
      copy.scene_sample.coverage_loaded = packet.coverage != nullptr;
      copy.scene_sample.decoded = decoded != nullptr;
      copy.scene_sample.depth = view.image != nullptr;
      copy.scene_sample.depth_reversed = view.history.reversed != 0;
      copy.scene_sample.depth_reversed_known = facts.reversed_known;
      copy.scene_sample.depth_bottom_up = facts.bottom_up;
      copy.scene_sample.depth_flipped = facts.depth_flipped;
      copy.scene_sample.source_jitter_declared = facts.jitter_declared;
      copy.scene_sample.source_jitter_mixed = facts.jitter_mixed;
      copy.scene_sample.hudless = extra.hudless != nullptr;
#endif
      hr = direct_writer.Submit(addon, chain.Get(), identity, [&] {
#if defined(NR_NEXUS_DEV_CONTROL)
        const DepthScope scope(traced);
#else
        const DepthScope scope(delivery);
#endif
        return present();
      });
      input.depth.guides.Submitted(view);
      input.depth.layer.Submitted(extra);
      const bool can_depth = route.depth_enabled || route.api == Api::D3D11;
      const auto demand = depth_plan.Demand(can_depth && view.requested && scene.need_depth, now, depth_support, depth_report);
      const bool shared_planes = route.api != Api::D3D9 || route.depth_enabled;
      const bool motion = transfer && shared_planes && scene.motion_requested && (route.api == Api::D3D11
          ? decoded_plan.PlaneDemand(now, depth_support, depth_report)
          : SceneCandidates(route) && std::ranges::any_of(MOTION_FORMATS, [&](DXGI_FORMAT format) {
              return motion_plans[MotionFormatIndex(format)].PlaneDemand(now, depth_support, depth_report, format);
            }));
      const bool camera = transfer && scene.camera_requested;
      // The source reads the common request before its field requests. Stop
      // publishing first on exit, and expose a new request only when complete.
      const bool screen = scene.screen.Ratio() != 0;
      const bool hudless = shared_planes && extra.hudless_requested && SceneLayers(route)
          && hudless_plan.PlaneDemand(now, depth_support, depth_report, route.format);
      const bool redraw_layer = hudless && route.api == Api::D3D12 && extra.layer == SceneDeliveryEx::REDRAW;
      const bool discover = motion || demand != DepthDemand::NONE || camera || screen || hudless;
      if (!discover && session->RequestedScene() && scene_requests.Withdraw(*session)) {
        audit.Discontinuity();
        audit_cameras = {};
      }
      if (transfer) {
        InterlockedExchange(&session->motion_requested, motion);
        InterlockedExchange(&session->camera_requested, camera);
        InterlockedExchange(&session->depth_requested, static_cast<LONG>(demand));
      }
      if (discover) {
        const bool move = route.api == Api::VULKAN && demand != DepthDemand::NONE && scene.raster_requested;
        if (screen) InterlockedExchange64(&session->screen_request, scene.screen.Pack());
        InterlockedExchange(&session->discover_requested, TRUE | (move ? Session::MOVE_VIEWPORT : 0)
                            | (screen ? Session::SCREEN : 0) | (hudless ? Session::HUDLESS : 0)
                            | (redraw_layer ? Session::HUDLESS_REDRAW : 0));
      }
    } else {
      hr = direct_writer.Submit(addon, chain.Get(), identity, present);
    }
    if (FAILED(hr)) return fail(Status::OUTPUT_FAILED, hr);
    if (hr == S_OK) {
      const auto finished = GetTickCount64();
      if (redraw || reveal.Ready(chain.Get(), now, finished)) {
        last_present = {.time = finished, .sequence = redraw ? 0 : frame.sequence};
      }
      if (!redraw) InterlockedIncrement(&session->presented);
    }
    can_present = !pacing;
  }
  session->Report(Status::STOPPING);
  if (FAILED(hr = output.Close())) return fail(Status::DEVICE_LOST, hr);
  collect(output.submitted);
  session->Report(Status::STOPPED);
  return 0;
}
}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command, int) {
  constexpr wchar_t prefix[] = L"--session ";
  if (!command || std::wcsncmp(command, prefix, std::size(prefix) - 1) != 0) return ERROR_BAD_ARGUMENTS;
  wchar_t* end = nullptr;
  const auto value = std::wcstoull(command + std::size(prefix) - 1, &end, 10);
  if (!value || value > UINT32_MAX || !end || *end) return ERROR_BAD_ARGUMENTS;
  OwnedHandle mapping(Inherited(value));
  constexpr DWORD access = FILE_MAP_READ | FILE_MAP_WRITE;
  auto* extended = static_cast<LayoutSession*>(MapViewOfFile(mapping.get(), access, 0, 0, sizeof(LayoutSession)));
  auto* mapped = (extended ? &extended->shared
      : static_cast<SharedSession*>(MapViewOfFile(mapping.get(), access, 0, 0, sizeof(SharedSession))));
  MappedSession session(mapped ? &mapped->base
      : static_cast<Session*>(MapViewOfFile(mapping.get(), access, 0, 0, sizeof(Session))));
  if (!session) return ERROR_INVALID_HANDLE;
  try {
    return Run(session.get(), mapped && mapped->Extended() ? mapped->extra.data() : nullptr,
               extended && extended->Extended() ? extended->layouts.data() : nullptr);
  } catch (...) {
    session->Report(Status::OUTPUT_FAILED, E_FAIL);
    return ERROR_UNHANDLED_EXCEPTION;
  }
}
