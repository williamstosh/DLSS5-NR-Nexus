/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <semaphore>
#include <string_view>
#include <thread>
#include <vector>

#include "../temporal/xefg_streamline_host.hpp"
#include "../temporal/nvidia_streamline_unlock.hpp"
#include "../adapter_identity.hpp"
#include "../temporal/standalone_vfg_display_vrr.hpp"
#if defined(NEXUS_STREAMLINE_TEST_NGX_FIRST)
#include <nvsdk_ngx_defs_dlssg.h>

#include "../temporal/native_dlaa_session.hpp"
#endif
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
#include "../temporal/nvidia_pre_ada_admission.hpp"
#include "xefg_streamline_provider_hooks.hpp"
#endif

namespace {
using Microsoft::WRL::ComPtr;
using namespace renodx::addons::dlss5::temporal_backend;
namespace host = standalone_xefg::streamline;
namespace nvidia_unlock = renodx::addons::dlss5::temporal_backend::nvidia_unlock;

constexpr UINT WIDTH = 1280;
constexpr UINT HEIGHT = 720;
constexpr UINT BUF_COUNT = 3;
std::atomic_uint32_t sdk_errors{0};

#if defined(NEXUS_STREAMLINE_TEST_NGX_FIRST)
namespace dlaa = renodx::addons::dlss5::native_dlaa;
bool retire_ngx_first = false;

struct NgxOwner {
  std::shared_ptr<dlaa::SessionDx12> session;
  ID3D12Device* device = nullptr;
  HMODULE core = nullptr;
  int vsr = 0, hdr = 0;

  static HMODULE Core() {
    if (auto module = GetModuleHandleW(L"_nvngx.dll")) return module;
    return GetModuleHandleW(L"nvngx.dll");
  }

  bool Open(ID3D12Device* physical, const std::filesystem::path& sl_directory) {
    const auto assets = sl_directory.parent_path();
    const auto addon = assets.parent_path();
    const renodx::addons::dlss5::sr::RuntimePaths paths(addon);
    const auto search = paths.Info();
    if (search.Length != 3 || search.Path[0] != assets || search.Path[1] != sl_directory || search.Path[2] != addon) {
      std::printf("ngx_first invalid_search paths=%u\n", search.Length);
      return false;
    }
    session = dlaa::SessionDx12::ForDevice(physical);
    if (!session || !session->Start({.device = physical, .owns_device_startup = true, .application_data = addon})) {
      return false;
    }
    dlaa::Status status;
    dlaa::RuntimeDx12* runtime = nullptr;
    for (int i = 0; i < 6000; ++i) {
      runtime = session->Read(&status);
      if (runtime || status.result != dlaa::Result::BUSY) break;
      Sleep(5);
    }
    if (!runtime || !runtime->initialized_here) return false;
    std::printf("ngx_first owned=1 paths=%u video=%d hdr=%d\n", search.Length, runtime->video_available, runtime->true_hdr_available);
    device = physical;
    core = Core();
    return Probe("before_sl", sl_directory, true);
  }

  bool Probe(const char* stage, const std::filesystem::path& directory, bool initial = false) {
    const bool same_core = core && core == Core();
    NVSDK_NGX_Parameter* caps = nullptr;
    const auto query = NVSDK_NGX_D3D12_GetCapabilityParameters(&caps);
    std::printf("ngx_first stage=%s same_core=%d query=%08X caps=%d\n",
        stage, same_core, static_cast<unsigned>(query), caps != nullptr);
    if (!caps || NVSDK_NGX_FAILED(query)) return false;
    int sr = 0, fg = 0;
    const auto sr_result = caps->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &sr);
    const auto fg_result = caps->Get(NVSDK_NGX_Parameter_FrameGeneration_Available, &fg);
    int video = 0, true_hdr = 0;
    caps->Get("VSR.Available", &video);
    caps->Get("TrueHDR.Available", &true_hdr);
    if (initial) {
      vsr = video;
      hdr = true_hdr;
    }
    const auto released = NVSDK_NGX_D3D12_DestroyParameters(caps);
    const bool lost_sr = NVSDK_NGX_FAILED(sr_result) || !sr;
    // A mapped image need not be the provider selected by NGX.
    const bool bundled = GetModuleHandleW((directory / L"nvngx_dlssg.dll").c_str()) != nullptr;
    std::printf("ngx_first stage=%s sr=%08X/%d fg=%08X/%d destroy=%08X lost_sr=%d dlssg_mapped=%d bundled_mapped=%d\n",
        stage, static_cast<unsigned>(sr_result), sr, static_cast<unsigned>(fg_result), fg,
        static_cast<unsigned>(released), lost_sr, GetModuleHandleW(L"nvngx_dlssg.dll") != nullptr, bundled);
    std::printf("ngx_first stage=%s video=%d hdr=%d\n", stage, video, true_hdr);
    return same_core && NVSDK_NGX_SUCCEED(released) && !lost_sr && video == vsr && true_hdr == hdr;
  }

  bool Retire() {
    const auto previous = std::weak_ptr(session);
    session.reset();
    for (int i = 0; i < 2000; ++i) {
      if (previous.expired() && dlaa::SessionDx12::ForDevice(device)) return true;
      Sleep(5);
    }
    return false;
  }
};
#endif

void PrintUnlockStatus(const char* stage, uint32_t maximum, bool dynamic_supported, bool dynamic_known) {
  const auto status = nvidia_unlock::Snapshot();
  std::printf("unlock %s platform=%d ada_only=%d pre_ada=%d target_sm=%u reason=%s adapter=%d active_sm=%d.%d matches=%u conflict=%d "
              "notification=%d provider=%u/%u plugin=%u/%u temporal=%u/%u "
              "unrestored=%d host_max=%u dynamic=%d/%d hooks=%d/%u/%u/%u\n",
      stage, status.initialized ? 1 : 0, status.ada_only ? 1 : 0, status.pre_ada ? 1 : 0,
      static_cast<unsigned>(status.target_sm),
      nvidia_unlock::detail::PlatformReasonName(status.reason), status.adapter_observed ? 1 : 0,
      status.active_adapter_major, status.active_adapter_minor, status.active_adapter_matches,
      status.adapter_conflict ? 1 : 0, status.notification_registered ? 1 : 0,
      status.provider_patched, status.provider_rejected, status.plugin_patched, status.plugin_rejected,
      status.midpoint_patched, status.midpoint_failed, status.unrestored ? 1 : 0, maximum,
      dynamic_supported ? 1 : 0, dynamic_known ? 1 : 0,
      status.pre_ada_arch_hook ? 1 : 0, status.pre_ada_support_hooks, status.pre_ada_requirements_hooks,
      status.pre_ada_init_hooks);
}

void PrintUnlockModules() {
  const uint32_t trace_count = nvidia_unlock::ModuleTraceCount();
  for (uint32_t index = 0; index < trace_count; ++index) {
    nvidia_unlock::detail::ModuleTrace trace;
    if (!nvidia_unlock::ModuleTraceAt(index, trace)) continue;
    std::printf("unlock trace[%u] base=%p kind=%s outcome=%s stage=%u path=%ls\n", index,
        reinterpret_cast<const void*>(trace.base), trace.kind == 1 ? "provider" : "plugin",
        trace.outcome == 1 ? "patched" : trace.outcome == 2 ? "rejected" : trace.outcome == 3 ? "unloaded" : "pending",
        static_cast<unsigned>(trace.stage), trace.path_length != 0 ? trace.path : L"-");
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(reinterpret_cast<const void*>(trace.base), &memory, sizeof(memory)) == sizeof(memory)
        && memory.AllocationBase == reinterpret_cast<const void*>(trace.base) && memory.State == MEM_COMMIT
        && memory.Type == MEM_IMAGE) {
      const auto* bytes = reinterpret_cast<const uint8_t*>(trace.base);
      if (trace.kind == 1) {
        std::printf("unlock trace-bytes[%u] arch1_sdk=%02X arch1_ota=%02X gate_sdk=%02X%02X gate_ota=%02X%02X\n",
            index, bytes[0x16952u + 2u], bytes[0x16962u + 2u], bytes[0x626B2u + 2u], bytes[0x626B2u + 3u],
            bytes[0x626D2u + 2u], bytes[0x626D2u + 3u]);
      } else {
        std::printf("unlock trace-bytes[%u] ceiling=%02X\n", index, bytes[0x59602u + 9u]);
      }
    } else {
      std::printf("unlock trace-bytes[%u] unmapped\n", index);
    }
  }
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (snapshot == INVALID_HANDLE_VALUE) return;
  MODULEENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  wchar_t path[1024]{};
  if (Module32FirstW(snapshot, &entry)) {
    do {
      const DWORD length = GetModuleFileNameW(entry.hModule, path, static_cast<DWORD>(std::size(path)));
      if (length == 0 || length >= std::size(path)) continue;
      const std::wstring_view view(path, length);
      if (view.find(L"nvngx") == std::wstring_view::npos && view.find(L"NGX") == std::wstring_view::npos
          && view.find(L"dlss_g") == std::wstring_view::npos && view.find(L"dlssg") == std::wstring_view::npos) continue;
      std::printf("unlock module base=%p size=%u path=%ls\n", static_cast<void*>(entry.modBaseAddr),
                  entry.modBaseSize, path);
      if (view.find(L"\\models\\dlssg\\") != std::wstring_view::npos && entry.modBaseSize == 7618560) {
        const auto* image = reinterpret_cast<const uint8_t*>(entry.modBaseAddr);
        uint64_t fatbin = 0, fatbin_field = 0;
        std::memcpy(&fatbin_field, image + 0x6765F8, sizeof(fatbin_field));
        std::memcpy(&fatbin, image + 0x6A2A20 + 8, sizeof(fatbin));
        std::printf("unlock provider-bytes sdk(arch1=%02X arch2=%02X gate=%02X%02X) "
                    "ota(arch1=%02X arch2=%02X gate=%02X%02X) fatbin_field=%p fatbin=%p\n",
                    image[0x16952 + 2], image[0x36395 + 1], image[0x626B2 + 2], image[0x626B2 + 3],
                    image[0x16962 + 2], image[0x363B5 + 1], image[0x626D2 + 2], image[0x626D2 + 3],
                    reinterpret_cast<const void*>(fatbin_field), reinterpret_cast<const void*>(image + 0x6A2A20));
      }
      if (view.find(L"sl_dlss_g_") != std::wstring_view::npos && entry.modBaseSize == 643072) {
        const auto* image = reinterpret_cast<const uint8_t*>(entry.modBaseAddr);
        std::printf("unlock plugin-bytes ceiling=%02X\n", image[0x59602 + 9]);
      }
    } while (Module32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
}

int Run(const std::filesystem::path& directory, bool visible, bool debug_layer, bool color_only, bool rate_sweep,
        bool unlock) {
  const auto check = [](HRESULT hr, const char* name) {
    if (FAILED(hr)) {
      std::fprintf(stderr, "%s HRESULT=%08X\n", name, static_cast<unsigned>(hr));
      throw hr;
    }
  };
  const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
      CreateWindowExW(visible ? 0 : WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"NR Nexus Streamline fixture",
          WS_POPUP, 0, 0, WIDTH, HEIGHT, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
      DestroyWindow);
  if (window == nullptr) return 2;
  if (visible) {
    ShowWindow(window.get(), SW_SHOWNORMAL);
    ShowWindow(window.get(), SW_SHOW);
    // Background test runners need to activate their own fixture before
    // Streamline will enable interpolation. Always detach before sampling.
    const auto foreground = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const auto current = GetCurrentThreadId();
    const bool attached = foreground && foreground != current && AttachThreadInput(current, foreground, TRUE);
    SetForegroundWindow(window.get());
    if (attached) AttachThreadInput(current, foreground, FALSE);
    if (GetForegroundWindow() != window.get()) return 10;
  }
  if (debug_layer) {
    ComPtr<ID3D12Debug> debug;
    check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)), "D3D12GetDebugInterface");
    debug->EnableDebugLayer();
  }
  ComPtr<IDXGIFactory4> factory;
  check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
  ComPtr<ID3D12Device> device;
  check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");
  ComPtr<ID3D12InfoQueue> info;
  if (debug_layer) check(device.As(&info), "ID3D12InfoQueue");
  ComPtr<IDXGIAdapter1> adapter;
  check(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)), "EnumAdapterByLuid");
  DXGI_ADAPTER_DESC1 adapter_desc{};
  check(adapter->GetDesc1(&adapter_desc), "adapter GetDesc1");
  LARGE_INTEGER driver{};
  const auto driver_result = adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver);
  std::printf("adapter vendor=%04X device=%04X name=%ls driver_result=%08X driver=%lld debug=%d\n",
      adapter_desc.VendorId, adapter_desc.DeviceId, adapter_desc.Description,
      static_cast<unsigned>(driver_result), driver.QuadPart, debug_layer);
  constexpr D3D12_COMMAND_QUEUE_DESC queue_desc{};
  ComPtr<ID3D12CommandQueue> queue;
  check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
  constexpr DXGI_SWAP_CHAIN_DESC1 desc{.Width = WIDTH, .Height = HEIGHT, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = BUF_COUNT,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING};
  std::filesystem::path ngx_directory;
#if defined(NEXUS_STREAMLINE_TEST_NGX_FIRST)
  constexpr uint32_t peak_interpolations = 1;
  ngx_directory = directory.parent_path();
  NgxOwner ngx;
  if (!ngx.Open(device.Get(), directory)) return 25;
  auto owner = std::make_shared<host::Host>();
  auto& source = *owner;
  source.BindOwner(owner);
#else
  constexpr uint32_t peak_interpolations = 3;
  host::Host source;
#endif
  ComPtr<IDXGISwapChain1> swapchain;
  const bool ngx_loaded = GetModuleHandleW(L"_nvngx.dll") != nullptr;
  if (unlock) {
    nvidia_unlock::SetLogSink(+[](bool warning, const char* message) noexcept {
      std::fprintf(stderr, "unlock %s: %s\n", warning ? "warning" : "info", message != nullptr ? message : "");
    });
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    nvidia_unlock::SetActivationSink(+[](uint8_t target_sm) noexcept {
      nvidia_unlock::pre_ada::Arm(target_sm);
    });
#endif
    const auto observed_adapter = device->GetAdapterLuid();
    nvidia_unlock::ObserveAdapter(observed_adapter);
    nvidia_unlock::Initialize();
    nvidia_unlock::FlushLog();
    PrintUnlockStatus("before_create", 0, false, false);
  }
  const auto created = source.Create(directory, factory.Get(), queue.Get(), window.get(), &desc, nullptr, nullptr,
      &swapchain, +[](sl::LogType type, const char* message) {
        if (type == sl::LogType::eError) ++sdk_errors;
        if (type != sl::LogType::eInfo || std::string_view(message).find("shouldInterpolate") != std::string_view::npos) {
          std::fprintf(stderr, "SL %s\n", message);
        }
      }, {}, nullptr, nullptr, ngx_directory);
  std::printf("host hr=%08X stage=%s sl=%d max=%u thread=%lu\n", static_cast<unsigned>(created),
      source.LastStage(), static_cast<int>(source.LastResult()), source.MaximumInterpolations(), GetCurrentThreadId());
  std::printf("ngx_loaded before_create=%d after_create=%d\n", ngx_loaded, GetModuleHandleW(L"_nvngx.dll") != nullptr);
  if (unlock) {
    const auto kernel_ids = renodx::addons::dlss5::adapter_identity::QueryDeviceIds(device->GetAdapterLuid());
    std::printf("unlock adapter-kmt valid=%d vendor=%04X device=%04X dxgi_vendor=%04X dxgi_device=%04X\n",
        kernel_ids.valid ? 1 : 0, kernel_ids.vendor, kernel_ids.device,
        adapter_desc.VendorId, adapter_desc.DeviceId);
  }
  if (unlock) {
    nvidia_unlock::FlushLog();
    PrintUnlockStatus("after_create", source.MaximumInterpolations(), source.SupportsDynamic(), source.KnowsDynamicSupport());
    PrintUnlockModules();
  }
  if (FAILED(created) || !host::Host::Owned() || source.MaximumInterpolations() < peak_interpolations) return 3;
#if defined(NEXUS_STREAMLINE_TEST_NGX_FIRST)
  const bool same_device = host::Host::UsesNgxDevice(device.Get());
  std::printf("ngx_first same_device=%d\n", same_device);
  if (!ngx.Probe("with_sl", directory) || !same_device) return 26;
#endif
  if (color_only) check(source.PrepareColorOnly(), "PrepareColorOnly");
  const auto luid = device->GetAdapterLuid();
  if (host::Host::KnownMaximum(luid) != source.MaximumInterpolations()
      || host::Host::KnownMaximum({luid.LowPart ^ 1u, luid.HighPart})) return 24;
  constexpr auto sdr = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  auto unsupported = desc;
  unsupported.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  if (!source.Supports(desc, sdr, peak_interpolations) || source.Supports(desc, sdr, 0)
      || source.Supports(desc, sdr, source.MaximumInterpolations() + 1)
      || source.Supports(unsupported, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, 1)) return 12;
  ComPtr<IDXGISwapChain4> chain;
  check(swapchain.As(&chain), "IDXGISwapChain4");
  swapchain.Reset();
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
  host::ProviderHooks hooks;
  host::Provider provider;
#if defined(NEXUS_STREAMLINE_TEST_NATIVE_INFERENCE)
  constexpr bool native_inference = true;
#else
  constexpr bool native_inference = false;
#endif
  if (!hooks.Attach() || !provider.Initialize(device.Get(), nullptr, native_inference)) return 4;
#endif

  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> finished;
  check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");
  check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
        "CreateCommandList");
  check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&finished)), "CreateFence");
  const std::unique_ptr<void, decltype(&CloseHandle)> done(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
  if (!done) return 5;
  const auto wait = [&](ID3D12Fence* fence, uint64_t value) {
    if (fence == nullptr || value == 0) return;
    if (fence->GetCompletedValue() < value) {
      check(fence->SetEventOnCompletion(value, done.get()), "SetEventOnCompletion");
      if (WaitForSingleObject(done.get(), 5000) != WAIT_OBJECT_0) throw DXGI_ERROR_WAIT_TIMEOUT;
    }
    check(device->GetDeviceRemovedReason(), "GetDeviceRemovedReason");
  };
  ComPtr<ID3D12DescriptorHeap> heap;
  constexpr D3D12_DESCRIPTOR_HEAP_DESC views{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 8};
  check(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&heap)), "CreateDescriptorHeap");
  const auto clear = [&](ID3D12Resource* image, UINT slot, const std::array<float, 4>& color,
                         D3D12_RESOURCE_STATES after) {
    auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += slot * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    device->CreateRenderTargetView(image, nullptr, rtv);
    D3D12_RESOURCE_BARRIER transition{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {image, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET}};
    list->ResourceBarrier(1, &transition);
    list->ClearRenderTargetView(rtv, color.data(), 0, nullptr);
    transition.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    transition.Transition.StateAfter = after;
    list->ResourceBarrier(1, &transition);
  };
  const auto texture = [&](DXGI_FORMAT format, UINT slot, const std::array<float, 4>& color, D3D12_RESOURCE_STATES state) {
    constexpr D3D12_HEAP_PROPERTIES properties{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC image{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = WIDTH, .Height = HEIGHT, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
        .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    ComPtr<ID3D12Resource> resource;
    check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &image, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&resource)), "CreateCommittedResource");
    clear(resource.Get(), slot, color, state);
    return resource;
  };
  host::Frame frame{.source_epoch = 1, .enabled = true, .color_only = color_only};
  ComPtr<ID3D12Resource> motion, depth;
  if (!color_only) {
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    motion = texture(DXGI_FORMAT_R16G16_FLOAT, 1, {}, read);
    depth = texture(DXGI_FORMAT_R32_FLOAT, 2, {.5f, 0.f, 0.f, 0.f}, read);
    frame.motion = {.texture = motion.Get(), .state = read};
    frame.depth = {.texture = depth.Get(), .state = read};
    frame.camera_valid = true;
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, frame.constants.viewMatrix);
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::Projection(WIDTH, HEIGHT), frame.constants.projectionMatrix);
    frame.constants.motionVectorScaleX = static_cast<float>(WIDTH);
    frame.constants.motionVectorScaleY = static_cast<float>(HEIGHT);
  }
  std::printf("host color_only=%d caller_camera=%d caller_motion=%d caller_depth=%d\n", frame.color_only,
      frame.camera_valid, frame.motion.texture != nullptr, frame.depth.texture != nullptr);
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
  const std::array phases{
      texture(desc.Format, 3, {1.f, 0.f, 0.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE),
      texture(desc.Format, 4, {0.f, 1.f, 0.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE),
      texture(desc.Format, 5, {0.f, 0.f, 1.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE),
      texture(desc.Format, 6, {0.f, 1.f, 1.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE),
      texture(desc.Format, 7, {1.f, 0.f, 1.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE)};
#endif
  frame.constants.frameRenderTime = 16.f;
  host::Receipt receipt;
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
  if (rate_sweep) {
    // Sample exactly the same device and frame at simulation start and after
    // Present. The driver can report the previous multiplier during a switch.
    struct Step {
      uint32_t fixed, target, cap, work_ms;
      bool dynamic;
    };
    constexpr Step steps[]{{2, 0, 90, 3, false}, {4, 0, 116, 3, false}, {3, 240, 0, 17, true},
                           {3, 90, 0, 17, true}, {3, 0, 116, 28, true}, {3, 0, 116, 8, true},
                           {3, 0, 0, 8, false}};
    static uint32_t cap_us;
    source.SetReflexLimitSource(+[]() noexcept { return std::optional(cap_us); });
    standalone_vfg::DisplayVrrProbe driver;
    constexpr uint32_t samples = 100;
    uint32_t completed = 0, declined = 0;
    bool valid = source.SupportsDynamic();
    LARGE_INTEGER hz{};
    QueryPerformanceFrequency(&hz);
    std::printf("host sweep supported=%d hz=%lld\n", valid, hz.QuadPart);
    for (uint32_t i = 1; valid && i <= std::size(steps) * samples; ++i) {
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      if (GetForegroundWindow() != window.get()) return 10;
      const auto stage = (i - 1) / samples;
      const auto& step = steps[stage];
      cap_us = dlss_mfg::FrameLimitUs(step.cap);
      frame.interpolations = step.fixed - 1;
      frame.dynamic = {.enabled = step.dynamic, .target_fps = step.target};
      frame.source_sequence = frame.present_id = i;
      frame.constants.resetHistory = (i == 1);
      if (source.BeginFrame(1, i) != S_OK) return 11;
      const auto start = driver.ReadSleepStatus(device.Get());
      Sleep(step.work_ms);
      if (i > 1) {
        check(allocator->Reset(), "allocator Reset");
        check(list->Reset(allocator.Get(), nullptr), "list Reset");
      }
      ComPtr<ID3D12Resource> base;
      check(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&base)), "GetBuffer");
      clear(base.Get(), 0, {.1f + .001f * i, .25f, .5f, 1.f}, D3D12_RESOURCE_STATE_PRESENT);
      check(list->Close(), "Close");
      if (source.BeginSubmit(1, i) != S_OK) return 11;
      ID3D12CommandList* work[]{list.Get()};
      queue->ExecuteCommandLists(1, work);
      host::ProviderBatch batch{.sequence = i, .interpolations = frame.interpolations, .reset = i == 1};
      if (!native_inference) {
        batch.phases = {.context = const_cast<void*>(static_cast<const void*>(phases.data())),
            .acquire = +[](void* data, const host::PhaseRequest& request) noexcept {
              const auto* images = static_cast<const ComPtr<ID3D12Resource>*>(data);
              return host::PhaseOutput{.image = (request.reset ? nullptr : images[request.index - 1].Get()),
                                       .state = D3D12_RESOURCE_STATE_COPY_SOURCE};
            }};
      }
      if (!provider.Begin(batch)) return 6;
      const auto hr = source.Present(chain.Get(), 0, DXGI_PRESENT_ALLOW_TEARING, frame, &receipt);
      const auto dispatch = provider.End(receipt.state_valid ? receipt.presented : 0);
      const auto end = driver.ReadSleepStatus(device.Get());
      check(hr, "Present");
      check(queue->Signal(finished.Get(), i), "Signal");
      wait(finished.Get(), i);
      wait(receipt.input_fence.Get(), receipt.input_value);
      const auto count = dispatch.requested_phases;
      const bool full = count > 0 && dispatch.recorded_mask == (1u << count) - 1u && !dispatch.disabled;
      completed += full;
      declined += dispatch.disabled != 0;
      valid &= hr == S_OK && receipt.enabled && receipt.tagged && receipt.state_valid && receipt.status == 0
          && receipt.result == sl::Result::eOk && receipt.dynamic == frame.dynamic && receipt.reflex_limit_us == cap_us
          && !dispatch.incomplete && !dispatch.rejected && dispatch.evaluations == count
          && receipt.presented == count + 1 && (!count || full || dispatch.disabled == count);
      std::printf("sweep stage=%u frame=%u qpc=%lld cap=%u dynamic=%u target=%u start_result=%d start=%u dfg=%d "
                  "target_us=%u sleep_us=%u vsync=%d vrr=%d iflip=%d end=%u count=%u mask=%u disabled=%u "
                  "reported=%u rejected=%u incomplete=%d valid=%d\n",
          stage, i, receipt.present_begin_qpc, receipt.reflex_limit_us, receipt.dynamic.enabled, receipt.dynamic.target_fps,
          start.result, start.multiplier, start.dynamic, start.target_us, start.interval_us, start.driver_vsync,
          start.fullscreen_vrr, start.independent_flip, end.multiplier, count, dispatch.recorded_mask, dispatch.disabled,
          receipt.presented, dispatch.rejected, dispatch.incomplete, valid);
    }
    receipt = {};
    check(source.Disable(), "Disable");
    chain.Reset();
    source.DetachOutput();
    check(source.Close(), "Host shutdown");
    provider.Close();
    valid &= hooks.Detach() && !host::Host::Owned() && sdk_errors == 0 && completed != 0;
    std::printf("mode=sweep confirmed=%u declined=%u sdk_errors=%u valid=%d\n", completed, declined, sdk_errors.load(), valid);
    return valid ? 0 : 8;
  }
#endif
  uint32_t generated = 0, observed_phases = 0;
  std::array<uint32_t, 3> complete_groups{};
  uint32_t expected_token = 1;
  bool valid = true;
  valid &= source.BeginSubmit(0, 1) == E_INVALIDARG && source.BeginSubmit(1, 0) == E_INVALIDARG;
  valid &= source.BeginSubmit(1, 1) == S_FALSE;
  // First present uses the local fallback. Subsequent source starts overlap
  // the previous frame's physical Present, using independent frame tokens.
  std::binary_semaphore advance{0}, ready{0};
  HRESULT started = E_FAIL;
  std::jthread game([&](std::stop_token stop) {
    for (uint64_t sequence = 2; sequence <= 90; ++sequence) {
      while (!advance.try_acquire_for(std::chrono::milliseconds(10))) {
        if (stop.stop_requested()) return;
      }
      started = source.BeginFrame(1, sequence);
      ready.release();
    }
  });
  for (UINT i = 1; i <= 90; ++i) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (visible && GetForegroundWindow() != window.get()) return 10;
    if (i != 1) {
      if (!ready.try_acquire_for(std::chrono::seconds(5))) return 11;
      if (i == 62 || i == 63) {
        valid &= started == S_FALSE;
      } else if (i == 65) {
        // The speculative start races the base writer's Disable at 64.
        // Either order is valid, but the old token must not survive.
        valid &= started == S_OK || started == S_FALSE;
      } else {
        valid &= started == S_OK;
      }
      if (started == S_OK) ++expected_token;
      if (i == 10) valid &= source.BeginFrame(1, i) == S_FALSE;
      check(allocator->Reset(), "allocator Reset");
      check(list->Reset(allocator.Get(), nullptr), "list Reset");
    }
    const auto index = chain->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> base;
    check(chain->GetBuffer(index, IID_PPV_ARGS(&base)), "GetBuffer");
    clear(base.Get(), 0, {.1f + .001f * i, .25f, .5f, 1.f}, D3D12_RESOURCE_STATE_PRESENT);
    check(list->Close(), "Close");
    const bool passthrough = i == 61 || i == 62;
    // Reopen with the exact identity that was reserved but never consumed.
    frame.source_sequence = (i == 63 ? 61u : i);
    frame.present_id = i;
    // Replay short B-only intervals without dropping the Reflex clock. A
    // renderer can otherwise get stuck repeatedly rebuilding DLSS-G.
    const bool suspension = i >= 73 && i < 89 && (i - 73) % 4 < 2;
    frame.enabled = (i < 60 || i >= 65) && !suspension;
    const bool triple = color_only && i >= 15 && i < 30;
    frame.interpolations = (triple ? 2u : (i >= 30 && i < 60 ? peak_interpolations : 1u));
    frame.constants.resetHistory = (i == 1 || i == 65 ? 1u : 0u);
    if (i == 63 || i == 65) {
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_OK;
      ++expected_token;
    }
    // The first source and a prepared interval at 7 both fall back to
    // Present. At 61 the writer gives up ownership after submit has started.
    const bool early_submit = i != 1 && i != 7 && i != 62 && i != 64;
    if (early_submit) {
      valid &= source.BeginSubmit(2, frame.source_sequence) == S_FALSE;
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_OK;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto before_work_qpc = static_cast<int64_t>(xefg_stage_timing::Qpc());
#endif
    if (early_submit) {
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
      // Confirmation follows the early game-thread start. It must reuse
      // that source's Sleep even after its submit markers were issued.
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_FALSE;
    }
    ID3D12CommandList* work[]{list.Get()};
    queue->ExecuteCommandLists(1, work);
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    if (frame.enabled && !provider.Begin({.sequence = i, .interpolations = frame.interpolations,
            .images = {phases[0].Get(), phases[1].Get(), phases[2].Get()}, .reset = frame.constants.resetHistory != 0})) {
      return 6;
    }
#endif
    const bool retry = i == 73 || i == 74;
    const bool replace = i == 74;
    frame.color_version = retry ? i : 0;
    host::Receipt busy;
    if (retry) {
      // The base-only path uses just these three Windows x64 COM slots. Keep
      // the real SL session and reject just the nonblocking DXGI call.
      using Entry = void (*)();
      struct Output {
        const Entry* vtable;
        IDXGISwapChain4* chain;
      };
      std::array<Entry, 37> methods{};
      methods[8] = reinterpret_cast<Entry>(+[](Output*, UINT, UINT) -> HRESULT { return DXGI_ERROR_WAS_STILL_DRAWING; });
      methods[18] = reinterpret_cast<Entry>(+[](Output* output, DXGI_SWAP_CHAIN_DESC1* desc) {
        return output->chain->GetDesc1(desc);
      });
      methods[36] = reinterpret_cast<Entry>(+[](Output* output) { return output->chain->GetCurrentBackBufferIndex(); });
      Output output{methods.data(), chain.Get()};
      constexpr UINT flags = DXGI_PRESENT_ALLOW_TEARING | DXGI_PRESENT_DO_NOT_WAIT;
      valid &= !frame.enabled
          && source.Present(reinterpret_cast<IDXGISwapChain4*>(&output), 0, flags, frame, &busy) == DXGI_ERROR_WAS_STILL_DRAWING
          && busy.token == expected_token && busy.early_reflex && busy.result == sl::Result::eOk
          && busy.present_begin_qpc > 0 && busy.present_end_qpc >= busy.present_begin_qpc;
      host::Receipt probe;
      valid &= SUCCEEDED(source.Present(chain.Get(), 0, DXGI_PRESENT_TEST, frame, &probe))
          && probe.token == 0 && probe.present_begin_qpc == 0;
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_FALSE;
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
      if (replace) {
        ++frame.color_version;
        ++expected_token;
      }
    }
    // The replacement reserves a fresh token in Present, before the next source starts.
    const bool start_after_present = i == 1 || passthrough || replace;
    if (!start_after_present && i < 90) {
      advance.release();
    }
    if (i == 64) {
      // A different base-only owner can present directly while the Host is
      // disabled. Its count must not become part of the next Provider batch.
      check(source.Disable(), "release pacing");
      valid &= source.BeginSubmit(1, i) == S_FALSE;
      check(chain->Present(0, DXGI_PRESENT_ALLOW_TEARING), "base writer");
      check(queue->Signal(finished.Get(), i), "Signal");
      wait(finished.Get(), i);
      continue;
    }
    LARGE_INTEGER before_present{}, after_present{};
    QueryPerformanceCounter(&before_present);
    const auto present_begin = std::chrono::steady_clock::now();
    const auto hr = source.Present(chain.Get(), 0, DXGI_PRESENT_ALLOW_TEARING,
        (passthrough ? host::Frame{} : frame), &receipt);
    const auto present_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - present_begin);
    QueryPerformanceCounter(&after_present);
    valid &= receipt.present_begin_qpc >= before_present.QuadPart && receipt.present_begin_qpc > 0
        && receipt.present_end_qpc >= receipt.present_begin_qpc && receipt.present_end_qpc <= after_present.QuadPart;
    if (start_after_present) {
      advance.release();
    }
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    const auto start = std::chrono::steady_clock::now();
    const auto dispatch = (frame.enabled ? provider.End(receipt.state_valid ? receipt.presented : 0) : host::ProviderReceipt{});
    const auto end_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
#endif
    check(hr, "Present");
    check(queue->Signal(finished.Get(), i), "Signal");
    wait(finished.Get(), i);
    wait(receipt.input_fence.Get(), receipt.input_value);
    // SL can count repeated base frames as extra presents on reset or disable.
    bool complete = hr == S_OK && frame.enabled && receipt.enabled && receipt.tagged && !receipt.reset
        && receipt.state_valid && receipt.result == sl::Result::eOk && receipt.status == 0
        && receipt.interpolations == frame.interpolations && receipt.presented == frame.interpolations + 1
        && receipt.input_fence != nullptr && receipt.input_value != 0;
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    std::printf("provider=%u frame=%llu calls=%u mask=%u disabled=%u rejected=%u incomplete=%d end_us=%lld bind=%d ",
        i, dispatch.backbuffer_frame_id, dispatch.evaluations, dispatch.recorded_mask,
        dispatch.disabled, dispatch.rejected, dispatch.incomplete, end_us.count(), dispatch.feature_bound);
    valid &= dispatch.rejected == 0 && !dispatch.incomplete && (!frame.enabled || dispatch.feature_bound);
    complete &= dispatch.sequence == i && dispatch.feature_bound && !dispatch.incomplete && dispatch.rejected == 0
        && dispatch.evaluations == frame.interpolations && dispatch.disabled == 0
        && dispatch.recorded_mask == (1u << frame.interpolations) - 1u;
#endif
    std::printf("frame=%u hr=%08X token=%u stage=%s result=%d enabled=%d reset=%d n=%u presented=%u status=%u fence=%llu early=%d present_us=%lld complete=%d\n",
        i, static_cast<unsigned>(hr), receipt.token, receipt.stage, static_cast<int>(receipt.result), receipt.enabled,
        receipt.reset, receipt.interpolations, receipt.presented, receipt.status, receipt.input_value, receipt.early_reflex,
        present_us.count(), complete);
    if (suspension) valid &= receipt.presented == 1;
    if (i >= 75 && i < 89 && (i - 75) % 4 == 0) valid &= receipt.reset;
    valid &= hr == S_OK && receipt.result == sl::Result::eOk && receipt.status == 0
        && receipt.enabled == frame.enabled && receipt.tagged == frame.enabled;
    valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
    if (passthrough) {
      valid &= receipt.token == 0 && !receipt.early_reflex && !receipt.state_valid && receipt.presented == 0
          && receipt.input_fence == nullptr && std::string_view(receipt.stage) == "base_passthrough";
#if defined(NR_NEXUS_DEV_CONTROL)
      valid &= receipt.sleep_begin_qpc == 0 && receipt.sleep_end_qpc == 0 && receipt.submit_start_qpc == 0;
#endif
    } else {
      valid &= receipt.state_valid && receipt.token == expected_token && receipt.presented <= receipt.interpolations + 1
          && receipt.early_reflex == (i != 1 && i != 63 && i != 65 && !replace);
#if defined(NR_NEXUS_DEV_CONTROL)
      valid &= receipt.sleep_begin_qpc > 0 && receipt.sleep_end_qpc >= receipt.sleep_begin_qpc
          && receipt.submit_start_qpc >= receipt.sleep_end_qpc;
      valid &= (early_submit && !replace ? receipt.submit_start_qpc <= before_work_qpc
                                         : receipt.submit_start_qpc >= before_work_qpc);
      if (retry && !replace) {
        valid &= receipt.sleep_begin_qpc == busy.sleep_begin_qpc && receipt.sleep_end_qpc == busy.sleep_end_qpc
            && receipt.submit_start_qpc == busy.submit_start_qpc;
      }
#endif
    }
    if (complete) {
      ++complete_groups[frame.interpolations - 1];
      observed_phases |= (triple ? 8u : (i < 30 ? 1u : (i < 60 ? 2u : 4u)));
    }
    if (receipt.presented > 1) generated += receipt.presented - 1;
    if (i == 10 || i == 60 || retry) {
      // An accepted generated group or base remains consumed after the
      // writer releases its token. Neither caller can pace it a second time.
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence) == S_FALSE;
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_FALSE;
      auto duplicate = receipt;
      valid &= source.Present(chain.Get(), 0, 0, frame, &duplicate) == S_FALSE && duplicate.token == 0
          && duplicate.present_begin_qpc == 0 && duplicate.present_end_qpc == 0;
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
    }
    Sleep(9);
  }
  game.join();
  receipt = {};
  check(source.Disable(), "Disable");
  chain.Reset();
  source.DetachOutput();
  {
    // The device can retain NGX after the next presenter takes the HWND.
    WindowInput next;
    const auto ping = RegisterWindowMessageW(L"NRNexusTest.RetainedHost.Ping");
    next.Attach(window.get(), ping);
    next.Advance(WindowInput::Stage::SLEEP, 1, 1, true);
    MSG message{};
    valid &= host::Host::Owned() && ping && PostMessageW(window.get(), ping, 0, 0)
          && PeekMessageW(&message, window.get(), ping, ping, PM_REMOVE)
          && next.Advance(WindowInput::Stage::SUBMIT, 1, 1, true);
  }
#if defined(NEXUS_STREAMLINE_TEST_NGX_FIRST)
  if (retire_ngx_first) {
    valid &= ngx.Retire();
    valid &= host::Host::Owned() && ngx.Probe("after_ngx_retired", directory);
    check(source.Close(), "Host shutdown");
  } else {
    check(source.Close(), "Defer host shutdown");
    valid &= host::Host::Owned() && ngx.Probe("after_output_retired", directory);
    const auto reclaimed = host::Host::Reclaim<host::Host>([&](auto* prior) {
      return prior == &source && prior->RecordingDevice() == device.Get();
    });
    if (reclaimed != owner) return 27;
    ComPtr<IDXGISwapChain1> reopened;
    check(reclaimed->Recreate(factory.Get(), queue.Get(), window.get(), &desc, nullptr, nullptr, &reopened),
          "Reopen shared Streamline output");
    valid &= reopened && ngx.Probe("after_reopen", directory);
    check(reclaimed->Disable(), "Disable reopened output");
    reopened.Reset();
    reclaimed->DetachOutput();
    check(reclaimed->Close(), "Retire reopened output");
    valid &= ngx.Retire();
  }
  std::printf("ngx_first released=%d retire_ngx_first=%d\n", !host::Host::Owned(), retire_ngx_first);
#else
  check(source.Close(), "Host shutdown");
#endif
  valid &= source.BeginSubmit(1, 90) == S_FALSE;
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
  if (unlock) {
    const auto before = nvidia_unlock::Snapshot();
    if (before.pre_ada) {
      nvidia_unlock::pre_ada::Uninstall();
      const auto after = nvidia_unlock::Snapshot();
      valid &= !after.pre_ada_arch_hook && after.pre_ada_support_hooks == 0
          && after.pre_ada_requirements_hooks == 0 && after.pre_ada_init_hooks == 0;
      std::printf("unlock after_uninstall hooks=%d/%u/%u/%u\n", after.pre_ada_arch_hook ? 1 : 0,
          after.pre_ada_support_hooks, after.pre_ada_requirements_hooks, after.pre_ada_init_hooks);
    }
  }
  provider.Close();
  if (!hooks.Detach()) return 7;
#endif
  if (info) {
    uint32_t errors = 0;
    const auto count = info->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < count; ++i) {
      SIZE_T size = 0;
      check(info->GetMessage(i, nullptr, &size), "message size");
      std::vector<uint8_t> bytes(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
      check(info->GetMessage(i, message, &size), "debug message");
      if (message->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue;
      if (message->Severity < D3D12_MESSAGE_SEVERITY_WARNING) ++errors;
      std::fprintf(stderr, "D3D12 severity=%u id=%u %s\n", static_cast<uint32_t>(message->Severity),
          static_cast<uint32_t>(message->ID), message->pDescription);
    }
    std::printf("D3D12 messages=%llu errors=%u\n", count, errors);
    valid &= errors == 0;
  }
  valid &= (visible ? observed_phases == (color_only ? 15u : 7u) : generated == 0)
      && sdk_errors == 0 && !host::Host::Owned();
  std::printf("mode=%s reported_extra=%u verified_phases=%u sdk_errors=%u valid=%d owned=%d "
              "complete_2x=%u complete_3x=%u complete_4x=%u\n",
      (visible ? "foreground" : "hidden"), generated, observed_phases, sdk_errors.load(), valid, host::Host::Owned(),
      complete_groups[0], complete_groups[1], complete_groups[2]);
  return valid ? 0 : 8;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) return 1;
  bool visible = false, debug = false, color_only = false, rate_sweep = false, unlock = false;
  for (int i = 2; i < argc; ++i) {
    const std::wstring_view option(argv[i]);
#if defined(NEXUS_STREAMLINE_TEST_NGX_FIRST)
    if (option == L"--retire-ngx-first") {
      retire_ngx_first = true;
      continue;
    }
#endif
    if (option == L"--foreground") {
      visible = true;
    } else if (option == L"--debug") {
      debug = true;
    } else if (option == L"--unlock") {
      unlock = true;
#if defined(XEFG_STREAMLINE_TEST_FORCE_ADA)
    } else if (option == L"--unlock-force-ada-test") {
      // Test-only: exercise the in-memory edit path on a non-Ada development GPU.
      nvidia_unlock::detail::g_platform.store(nvidia_unlock::detail::kPlatformAda, std::memory_order_release);
      nvidia_unlock::detail::g_platform_source.store(nvidia_unlock::detail::kSourceForced, std::memory_order_release);
      nvidia_unlock::detail::g_platform_reason.store(nvidia_unlock::detail::kReasonAdaOnly, std::memory_order_release);
      unlock = true;
#endif
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    } else if (option == L"--unlock-force-ampere-test" || option == L"--unlock-force-turing-test") {
      // Test-only: run the pre-Ada kernel preparation and admission hooks on
      // a newer GPU by selecting the target family explicitly.
      const uint8_t target = option == L"--unlock-force-ampere-test"
          ? nvidia_unlock::detail::kTargetSmAmpere : nvidia_unlock::detail::kTargetSmTuring;
      nvidia_unlock::detail::g_platform_target.store(target, std::memory_order_release);
      nvidia_unlock::detail::g_platform.store(nvidia_unlock::detail::kPlatformPreAda, std::memory_order_release);
      nvidia_unlock::detail::g_platform_source.store(nvidia_unlock::detail::kSourceForced, std::memory_order_release);
      nvidia_unlock::detail::g_platform_reason.store(
          target == nvidia_unlock::detail::kTargetSmAmpere
              ? nvidia_unlock::detail::kReasonAmpereOnly : nvidia_unlock::detail::kReasonTuringOnly,
          std::memory_order_release);
      unlock = true;
#endif
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    } else if (option == L"--rate-sweep") {
      rate_sweep = true;
#endif
#if defined(XEFG_STREAMLINE_TEST_PROVIDER) && !defined(NEXUS_STREAMLINE_TEST_NATIVE_INFERENCE)
    } else if (option == L"--color-only") {
      color_only = true;
#endif
    } else {
      return 1;
    }
  }
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  try {
    return Run(std::filesystem::absolute(argv[1]), visible, debug, color_only, rate_sweep, unlock);
  } catch (HRESULT) {
    return 9;
  }
}
