/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Native GPU transport only. The sibling x64 dx9_receiver test executable
// must be installed as NR-Nexus-Carrier/nexus-carrier.exe in the test tree.
#include "../../bridge/depth_send_dx12.hpp"
#include "../../bridge/dx9.hpp"
#include "../../bridge/producer.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using namespace renodx::addons::dlss5::bridge;
using Path = Dx9Source::Path;

#define CHECK(condition) do { if (!(condition)) { \
  std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
  return 1; \
} } while (false)

#define HR(call) do { if (const auto hr = (call); FAILED(hr)) { \
  std::fprintf(stderr, "FAIL line %d: %s hr=%08lx\n", __LINE__, #call, static_cast<unsigned long>(hr)); \
  return 1; \
} } while (false)

bool Number(std::string_view text, UINT* out) {
  const auto end = text.data() + text.size();
  const auto value = std::from_chars(text.data(), end, *out);
  return value.ec == std::errc{} && value.ptr == end;
}

struct Sample {
  ProcessMemory process;
  GpuMemory gpu;

  bool Valid() const {
    constexpr auto required = ProcessMemory::COUNTERS | ProcessMemory::ADDRESS_SPACE | ProcessMemory::FRAGMENTATION;
    return (process.valid & required) == required && (gpu.valid & GpuMemory::LOCAL);
  }
};
}  // namespace

int main(int argc, char** argv) {
  constexpr UINT WARMUP = 25;
  if (argc != 2 && argc < 5) {
    std::fprintf(stderr, "usage: dx9-transfer 9|9ex|9on12 [width frames hz [--hold-present] "
                         "[--baseline] [--before-present-us N] [--scene]]\n");
    return 2;
  }
  const std::string_view route = argv[1];
  CHECK(route == "9" || route == "9ex" || route == "9on12");
  const auto expected = (route == "9" ? Path::READBACK : (route == "9ex" ? Path::SHARED : Path::ON12));
  UINT width = 640;
  UINT frames = 16;
  UINT hz = 120;
  UINT before_present_us = 0;
  bool held = false;
  bool baseline = false, scene = false;
  if (argc >= 5) {
    CHECK(Number(argv[2], &width) && width >= 64 && width <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    CHECK(Number(argv[3], &frames) && frames >= 4 && frames <= UINT16_MAX - WARMUP);
    CHECK(Number(argv[4], &hz) && hz && hz <= 1000);
    for (int i = 5; i < argc; ++i) {
      const std::string_view option = argv[i];
      if (option == "--scene" && expected == Path::ON12 && !scene) {
        scene = true;
      } else if (option == "--hold-present" && !held) {
        held = true;
      } else if (option == "--baseline" && expected == Path::SHARED && !baseline) {
        baseline = true;
      } else if (option == "--before-present-us" && expected == Path::SHARED && !before_present_us && i + 1 < argc) {
        CHECK(Number(argv[++i], &before_present_us) && before_present_us && before_present_us <= 1000);
      } else {
        return 2;
      }
    }
  }
  const UINT height = width * 9 / 16;
  const auto hwnd = CreateWindowW(L"STATIC", L"DX9 transfer test", WS_POPUP, 0, 0, width, height,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  CHECK(hwnd);
  LARGE_INTEGER frequency{};
  CHECK(QueryPerformanceFrequency(&frequency));
  const auto to_ms = 1e3 / frequency.QuadPart;
  auto pace = [&](int64_t deadline) {
    const auto remaining = (deadline - Counter()) * to_ms;
    if (remaining > 2) Sleep(static_cast<DWORD>(remaining - 1));
    while (Counter() < deadline) YieldProcessor();
  };
  const auto space = CurrentAddressSpace();
  CHECK(space.flags & AddressSpace::IMAGE_KNOWN);
  ComPtr<IDirect3D9Ex> api;
  if (expected == Path::ON12) {
    D3D9ON12_ARGS args{.Enable9On12 = TRUE};
    HR(Direct3DCreate9On12Ex(D3D_SDK_VERSION, &args, 1, &api));
  } else {
    HR(Direct3DCreate9Ex(D3D_SDK_VERSION, &api));
  }
  D3DPRESENT_PARAMETERS pp{};
  pp.Windowed = TRUE;
  pp.BackBufferWidth = width;
  pp.BackBufferHeight = height;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
  pp.hDeviceWindow = hwnd;
  ComPtr<IDirect3DDevice9> device;
  if (expected == Path::READBACK) {
    // Only use the Ex enumerator for the reference LUID. The rendering
    // device must be classic D3D9, even if 9Ex is available on the host.
    ComPtr<IDirect3D9> classic;
    classic.Attach(Direct3DCreate9(D3D_SDK_VERSION));
    CHECK(classic);
    HR(classic->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device));
  } else {
    ComPtr<IDirect3DDevice9Ex> extended;
    HR(api->CreateDeviceEx(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, nullptr, &extended));
    device = extended;
  }
  ComPtr<IDirect3DSurface9> back;
  HR(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back));
  LUID luid{};
  HR(api->GetAdapterLUID(0, &luid));
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter3> adapter;
  HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
  HR(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)));
  auto sample = [&]() {
    return Sample{SampleProcessMemory(GetCurrentProcess(), space), SampleGpuMemory(adapter.Get())};
  };
  legacy::Frame fields;
  ComPtr<IDirect3DTexture9> vectors;
  ComPtr<IDirect3DSurface9> motion, other_motion, depth, other_depth, layer;
  if (scene) {
    HR(device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_G16R16F,
                             D3DPOOL_DEFAULT, &vectors, nullptr));
    HR(vectors->GetSurfaceLevel(0, &motion));
    HR(device->CreateRenderTarget(width, height, D3DFMT_G32R32F, D3DMULTISAMPLE_NONE, 0, FALSE, &other_motion, nullptr));
    HR(device->CreateDepthStencilSurface(width, height, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &depth, nullptr));
    HR(device->CreateRenderTarget(width, height, D3DFMT_R32F, D3DMULTISAMPLE_NONE, 0, FALSE, &other_depth, nullptr));
    HR(device->CreateRenderTarget(width, height, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &layer, nullptr));
    fields.motion = {.handle = reinterpret_cast<uintptr_t>(vectors.Get()), .key = 101, .width = width - 4,
                     .height = height - 3, .x = 3, .y = 2};
    fields.depth = {.handle = reinterpret_cast<uintptr_t>(depth.Get()), .key = 102, .width = width - 2,
                    .height = height - 1, .reversed_known = true, .x = 1, .y = 1};
    fields.alternate_motion = {.handle = reinterpret_cast<uintptr_t>(other_motion.Get()), .key = 201,
                               .width = width, .height = height};
    fields.alternate_depth = {.handle = reinterpret_cast<uintptr_t>(other_depth.Get()), .key = 202, .width = width,
                              .height = height, .reversed = true, .reversed_known = true};
    fields.before_ui = {.handle = reinterpret_cast<uintptr_t>(layer.Get()), .width = width, .height = height};
    fields.jitter_known = true;
    fields.width = width;
    fields.height = height;
  }
  auto render = [&](UINT sequence) -> HRESULT {
    const D3DRECT stripe{0, 0, static_cast<LONG>(width), static_cast<LONG>(height / 3)};
    const auto upper = 0xff400000u | sequence;
    if (const auto hr = device->BeginScene(); FAILED(hr)) return hr;
    if (scene && sequence) {
      const bool odd = sequence % 2 != 0;
      const DWORD red = 0xffff0000u, green = 0xff00ff00u;
      const auto fill = [&](IDirect3DSurface9* surface, DWORD value) {
        const auto hr = device->SetRenderTarget(0, surface);
        return FAILED(hr) ? hr : device->Clear(0, nullptr, D3DCLEAR_TARGET, value, 1.f, 0);
      };
      const D3DRECT inside{1, 1, static_cast<LONG>(width), static_cast<LONG>(height)};
      HRESULT hr;
      if (FAILED(hr = fill(layer.Get(), 0xff920000u | sequence))
          || FAILED(hr = fill(other_motion.Get(), odd ? green : red))
          || FAILED(hr = fill(other_depth.Get(), odd ? red : green))
          || FAILED(hr = fill(motion.Get(), 0))
          || FAILED(hr = device->Clear(1, &inside, D3DCLEAR_TARGET, odd ? red : green, 1, 0))
          || FAILED(hr = device->SetRenderTarget(0, back.Get()))
          || FAILED(hr = device->SetDepthStencilSurface(depth.Get()))
          || FAILED(hr = device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1, 0))
          || FAILED(hr = device->Clear(1, &inside, D3DCLEAR_ZBUFFER, 0, odd ? .25f : .5f, 0))
          || FAILED(hr = device->SetDepthStencilSurface(nullptr))) return hr;
      fields.camera.world_to_clip[15] = sequence;
      fields.reference = sequence - 1;
      fields.jitter[1] = odd ? .25f / height : 0.f;
    }
    const auto clear = device->Clear(0, nullptr, D3DCLEAR_TARGET, upper ^ 0x00ffffffu, 1, 0);
    if (FAILED(clear)) return clear;
    return device->Clear(1, &stripe, D3DCLEAR_TARGET, upper, 1, 0);
  };

  // Prime the native swap chain before measuring the bridge's memory delta.
  for (UINT i = 0; i < 24; ++i) {
    HR(render(0));
    HR(device->EndScene());
    HR(device->Present(nullptr, nullptr, nullptr, nullptr));
    Sleep(4);
  }
  std::vector<double> times;
  times.reserve(frames);
  std::vector<double> gaps;
  gaps.reserve(frames);
  const auto first = sample();
  Sample warmed{};
  Dx9Source capture;
  Producer producer;
  Dx9Source::Status initial{};
  double startup_peak = 0;
  UINT accepted = 0;
  UINT early = 0;
  UINT delayed_run = 0;
  UINT longest_delayed_run = 0;
  int64_t started = 0;
  OwnedHandle child;
  for (UINT i = 1; i <= frames + WARMUP; ++i) {
    const auto start = Counter();
    if (i == WARMUP + 1) started = start;
    HR(render(i));
    const auto delayed = capture.GetStatus().delayed;
    const auto begin = Counter();
    if (!scene) producer.BeginFrame(hwnd, Api::D3D9, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    const auto begin_scene = [&](Path, int64_t stamp) {
      producer.BeginFrame(hwnd, Api::D3D9, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, {}, true, stamp, true);
    };
    // The control and production path share the device setup, pacing and receiver.
    const auto before = scene ? capture.Present(back.Get(), &producer, begin_scene, nullptr, fields)
        : baseline ? capture.Present<Producer, false>(back.Get(), &producer) : capture.Present(back.Get(), &producer);
    const auto returned = Counter();
    auto ticks = returned - begin;
    // Model host work between the add-on callback and native submission.
    // A post-Present delay alone gives the driver time to finish the copy.
    if (before_present_us) {
      pace(returned + frequency.QuadPart * before_present_us / 1000000);
    }
    HR(device->EndScene());
    HR(device->Present(nullptr, nullptr, nullptr, nullptr));
    // Emulate a limiter inside Present by holding back finish_present, without
    // switching a display mode, setting a driver profile or changing the rate.
    const auto deadline = start + frequency.QuadPart / hz;
    if (held) pace(deadline - frequency.QuadPart / hz / 12);
    const auto finish = Counter();
    const auto after = capture.FinishPresent(&producer);
    ticks += Counter() - finish;
    HR(capture.GetStatus().error);
    HR(producer.Error());
    CHECK(capture.GetStatus().path == expected);
    if (i > WARMUP) {
      times.push_back(ticks * to_ms);
      gaps.push_back((finish - returned) * to_ms);
      early += static_cast<UINT>(before);
      accepted += static_cast<UINT>(before) + static_cast<UINT>(after);
      delayed_run = (capture.GetStatus().delayed != delayed ? delayed_run + 1 : 0);
      longest_delayed_run = (std::max)(longest_delayed_run, delayed_run);
    } else {
      startup_peak = (std::max)(startup_peak, ticks * to_ms);
    }
    if (const auto* session = producer.State(); session && !child) {
      const auto launch_deadline = GetTickCount64() + 10000;
      while (session->status < static_cast<LONG>(Status::RUNNING) && GetTickCount64() < launch_deadline) Sleep(2);
      if (session->status != static_cast<LONG>(Status::RUNNING)) {
        std::fprintf(stderr, "receiver status=%ld error=%08lx\n", session->status, session->error);
        return 1;
      }
      CHECK(session->route.luid.LowPart == luid.LowPart && session->route.luid.HighPart == luid.HighPart);
      CHECK(session->route.source_space.pointer_bits == space.pointer_bits && session->route.source_space.flags == space.flags);
      CHECK(session->route.source_pid == GetCurrentProcessId() && session->processor_pid != 0);
      child.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, session->processor_pid));
      CHECK(child);
    }
    if (i == WARMUP) {
      CHECK(child);
      warmed = sample();
      initial = capture.GetStatus();
    }
    pace(deadline);
  }
  const auto measured = static_cast<double>(frames) * frequency.QuadPart / (Counter() - started);
  const auto* session = producer.State();
  CHECK(session && GetProcessId(child.get()) == static_cast<DWORD>(session->processor_pid) && accepted);
  auto busy = [](const Mailbox& box) { return box.owner != static_cast<LONG>(Owner::FREE); };
  const auto deadline = GetTickCount64() + 5000;
  while (std::any_of(session->slots.begin(), session->slots.end(), busy)) {
    CHECK(session->status == static_cast<LONG>(Status::RUNNING) && GetTickCount64() < deadline);
    Sleep(1);
  }
  const auto last = sample();
  CHECK(first.Valid() && warmed.Valid() && last.Valid());
  const auto attempts = session->attempted;
  const auto sent = session->submitted;
  const auto replaced = session->replaced;
  const auto full = session->busy;
  CHECK(sent > replaced && attempts >= sent && static_cast<UINT>(sent) >= accepted);
  const auto final = capture.GetStatus();
  CHECK(expected != Path::SHARED || final.reused_signals == static_cast<uint64_t>(sent));
  CHECK(final.early_submitted <= final.early_attempts && final.early_submitted <= final.same_frame);
  CHECK(final.next_ready <= final.finish_pending);
  CHECK(final.recovery_eligible <= final.delayed);
  CHECK(final.recovery_flushes == (baseline ? 0 : final.recovery_eligible));
  CHECK(final.recovery_ready <= final.recovery_flushes);
  if (expected == Path::SHARED) {
    CHECK(final.same_frame - initial.same_frame + final.delayed - initial.delayed == accepted);
    CHECK(final.delayed - initial.delayed >= longest_delayed_run);
  }
  CHECK((final.readback_bytes > 0) == (expected == Path::READBACK));
  producer.Reset();
  capture.Reset();
  CHECK(WaitForSingleObject(child.get(), 6000) == WAIT_OBJECT_0);
  DWORD code = 0;
  CHECK(GetExitCodeProcess(child.get(), &code));
  // Let the launch worker finish before static destruction in this test EXE.
  std::shared_lock terminated(Channel::lifetime);
  std::wstring path(32768, L'\0');
  const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  CHECK(length && length < path.size());
  path.resize(length);
  const auto report = std::filesystem::path(path).parent_path() / L"NR-Nexus-Carrier"
                      / (L"receiver-" + std::to_wstring(GetProcessId(child.get())) + L".log");
  std::ifstream input(report);
  std::string result;
  CHECK(std::getline(input, result));
  input.close();
  if (code || !result.starts_with("verified=")) {
    std::fprintf(stderr, "receiver exit=%lu %s\n", code, result.c_str());
    return 1;
  }
  CHECK(std::filesystem::remove(report));
  CHECK(DestroyWindow(hwnd));
  std::sort(times.begin(), times.end());
  std::sort(gaps.begin(), gaps.end());
  std::printf("bits=%u laa=%u route=%s width=%u height=%u hz=%u measured=%.2f input=%u accepted=%u "
              "held=%u before_finish=%u early_attempts=%llu early_submitted=%llu gap_p50=%.4f gap_p95=%.4f "
              "baseline=%u before_present_us=%u same_timed=%llu delayed_timed=%llu delayed_run_max=%u "
              "finish_pending=%llu next_ready=%llu budget_misses=%llu backoff_skips=%llu "
              "recovery_eligible=%llu recovery_flushes=%llu recovery_ready=%llu "
              "attempted=%ld submitted=%ld replaced=%ld full=%ld busy=%llu superseded=%llu reused=%llu "
              "same=%llu delayed=%llu lock=%u startup_peak=%.4f cpu_p50=%.4f cpu_p95=%.4f readback_mean=%.4f "
              "bytes=%llu va0=%llu va1=%llu va2=%llu largest0=%llu largest1=%llu largest2=%llu "
              "commit0=%llu commit1=%llu commit2=%llu vram0=%llu vram1=%llu vram2=%llu budget=%llu %s\n",
              static_cast<UINT>(space.pointer_bits), static_cast<UINT>((space.flags & AddressSpace::LARGE_ADDRESS_AWARE) != 0),
              argv[1], width, height, hz, measured, frames, accepted, static_cast<UINT>(held), early,
              final.early_attempts - initial.early_attempts, final.early_submitted - initial.early_submitted,
              gaps[frames / 2], gaps[frames * 95 / 100], static_cast<UINT>(baseline), before_present_us,
              final.same_frame - initial.same_frame, final.delayed - initial.delayed, longest_delayed_run,
              final.finish_pending - initial.finish_pending, final.next_ready - initial.next_ready,
              final.budget_misses - initial.budget_misses, final.backoff_skips - initial.backoff_skips,
              final.recovery_eligible - initial.recovery_eligible, final.recovery_flushes - initial.recovery_flushes,
              final.recovery_ready - initial.recovery_ready, attempts, sent, replaced, full, final.no_free_slot,
              final.superseded, final.reused_signals, final.same_frame, final.delayed, static_cast<UINT>(final.lockable),
              startup_peak, times[frames / 2], times[frames * 95 / 100], (final.readback_qpc - initial.readback_qpc) * to_ms / frames,
              final.readback_bytes - initial.readback_bytes, first.process.free_bytes, warmed.process.free_bytes,
              last.process.free_bytes, first.process.largest_free_bytes, warmed.process.largest_free_bytes,
              last.process.largest_free_bytes, first.process.private_commit_bytes, warmed.process.private_commit_bytes,
              last.process.private_commit_bytes, first.gpu.local_usage, warmed.gpu.local_usage, last.gpu.local_usage,
              last.gpu.local_budget, result.c_str());
}
