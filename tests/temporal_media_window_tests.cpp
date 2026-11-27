/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
// Opt-in window fixture: uses an independent DXGI desktop sample of our own
// tiny window and a quiet WASAPI clap, without touching the game or OS settings.
#include <audioclient.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <ksmedia.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <temporal/media_mf.hpp>
#include <temporal_fg_api.hpp>

#include "d3d12_test_gpu.hpp"

namespace {

namespace backend = renodx::addons::dlss5::temporal_backend;
namespace media = renodx::addons::dlss5::temporal_media;
namespace guides = renodx::addons::dlss5::temporal_guides;
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

constexpr UINT WIDTH = 128;
constexpr UINT HEIGHT = 96;
constexpr unsigned FRAMES = 6;
constexpr unsigned FG_FRAMES = 8;
constexpr unsigned GENERATED_STAMP = 64;
constexpr unsigned STAMP_COUNT = 2 * GENERATED_STAMP;
constexpr uint64_t STAMP_ROW_BYTES = 512;  // 72 pixels including the independent sentinel.
constexpr UINT STAMP_WIDTH = 72;
constexpr UINT STAMP_HEIGHT = 8;
constexpr double VIDEO_START_MS = 80.;
constexpr double FRAME_MS = 40.;
constexpr double CLAP_MS = VIDEO_START_MS + 3 * FRAME_MS;
constexpr float DARK[4]{0.015f, 0.015f, 0.015f, 1.f};
constexpr float BRIGHT[4]{.95f, .95f, .95f, 1.f};

int64_t Counter() {
  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  return now.QuadPart;
}

void Check(bool okay, const char* message) {
  if (!okay) throw std::runtime_error(message);
}

void CheckHr(HRESULT hr, const char* message) {
  if (FAILED(hr)) throw std::runtime_error(std::string(message) + " HRESULT=" + std::to_string(static_cast<uint32_t>(hr)));
}

struct Audio {
  ComPtr<IAudioClient> client;
  ComPtr<IAudioRenderClient> render;
  ComPtr<IAudioClock> clock;
  std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> format{nullptr, CoTaskMemFree};
  UINT frames = 0;
  UINT64 frequency = 0;
  unsigned sample_bytes = 0;
  bool float_audio = false;
  bool running = false;

  HRESULT Open() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) return hr;
    HRESULT last = AUDCLNT_E_DEVICE_INVALIDATED;
    for (const auto role : {eConsole, eMultimedia, eCommunications}) {
      ComPtr<IMMDevice> device;
      if (FAILED(last = enumerator->GetDefaultAudioEndpoint(eRender, role, &device))) continue;
      for (const auto options : {AUDCLNT_STREAMOPTIONS_NONE, AUDCLNT_STREAMOPTIONS_RAW}) {
        last = OpenDevice(device.Get(), options);
        std::cout << "audio_endpoint_open role=" << static_cast<int>(role) << " options=" << static_cast<unsigned>(options)
                  << " result=" << static_cast<uint32_t>(last) << '\n';
        if (SUCCEEDED(last)) return last;
      }
    }
    return last;
  }

  HRESULT OpenDevice(IMMDevice* device, AUDCLNT_STREAMOPTIONS options) {
    clock.Reset();
    render.Reset();
    client.Reset();
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
    if (FAILED(hr)) return hr;
    if (options != AUDCLNT_STREAMOPTIONS_NONE) {
      ComPtr<IAudioClient2> configured;
      const AudioClientProperties props{.cbSize = sizeof(AudioClientProperties), .eCategory = AudioCategory_Movie, .Options = options};
      if (FAILED(hr = client.As(&configured)) || FAILED(hr = configured->SetClientProperties(&props))) return hr;
    }
    WAVEFORMATEX* mix = nullptr;
    if (FAILED(hr = client->GetMixFormat(&mix))) return hr;
    format.reset(mix);
    const bool extensible = mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE
                            && mix->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    const auto encoding = (extensible ? reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix)->SubFormat
                                      : GUID{.Data1 = mix->wFormatTag});
    float_audio = (encoding == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT || (!extensible && mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT))
                  && (mix->wBitsPerSample == 32 || mix->wBitsPerSample == 64);
    const bool pcm = (encoding == KSDATAFORMAT_SUBTYPE_PCM || (!extensible && mix->wFormatTag == WAVE_FORMAT_PCM))
                     && (mix->wBitsPerSample == 16 || mix->wBitsPerSample == 24 || mix->wBitsPerSample == 32);
    sample_bytes = mix->wBitsPerSample / 8;
    std::cout << "audio_mix tag=" << mix->wFormatTag << " subtype=" << encoding.Data1
              << " rate=" << mix->nSamplesPerSec << " channels=" << mix->nChannels << " bits=" << mix->wBitsPerSample
              << " block_align=" << mix->nBlockAlign << '\n';
    const bool native_linear = (float_audio || pcm) && sample_bytes * mix->nChannels == mix->nBlockAlign;
    if (!native_linear) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    WAVEFORMATEX* closest = nullptr;
    hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, mix, &closest);
    CoTaskMemFree(closest);
    std::cout << "audio_mix_support=" << static_cast<uint32_t>(hr) << '\n';
    if (FAILED(hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_NOPERSIST, 7'000'000, 0, mix, nullptr))
        || FAILED(hr = client->GetBufferSize(&frames))
        || FAILED(hr = client->GetService(IID_PPV_ARGS(&render)))
        || FAILED(hr = client->GetService(IID_PPV_ARGS(&clock)))
        || FAILED(hr = clock->GetFrequency(&frequency))) return hr;
    if (frames * 1000ull / format->nSamplesPerSec < CLAP_MS + 75.) return AUDCLNT_E_BUFFER_SIZE_ERROR;
    return S_OK;
  }

  HRESULT Start() {
    if (!clock) return E_NOINTERFACE;
    if (running) {
      running = false;
      HRESULT hr = client->Stop();
      if (FAILED(hr)) return hr;
      if (FAILED(hr = client->Reset())) return hr;
    }
    BYTE* bytes = nullptr;
    HRESULT hr = render->GetBuffer(frames, &bytes);
    if (FAILED(hr)) return hr;
    std::memset(bytes, 0, static_cast<size_t>(frames) * format->nBlockAlign);
    for (UINT sample = 0; sample < frames; ++sample) {
      const auto t = static_cast<double>(sample) / format->nSamplesPerSec - CLAP_MS / 1000.;
      if (t < 0. || t >= .028) continue;
      const auto pulse = static_cast<float>(.09 * std::sin(t * 6.283185307179586 * 980.) * std::sin(t / .028 * 3.14159265));
      auto* frame = bytes + static_cast<size_t>(sample) * format->nBlockAlign;
      for (UINT channel = 0; channel < format->nChannels; ++channel) {
        auto* component = frame + channel * sample_bytes;
        if (float_audio && sample_bytes == sizeof(float)) {
          std::memcpy(component, &pulse, sample_bytes);
        } else if (float_audio) {
          const double value = pulse;
          std::memcpy(component, &value, sample_bytes);
        } else {
          const auto value = static_cast<int32_t>(static_cast<double>(pulse) * 2147483647.);
          // PCM extensible valid bits are left-aligned in the stored sample.
          std::memcpy(component, reinterpret_cast<const BYTE*>(&value) + sizeof(value) - sample_bytes, sample_bytes);
        }
      }
    }
    if (FAILED(hr = render->ReleaseBuffer(frames, 0))) return hr;
    hr = client->Start();
    running = SUCCEEDED(hr);
    return hr;
  }

  // Audio hardware gives position/frequency alongside QPC converted to
  // 100-nanosecond units. The result is the stream's QPC zero in seconds.
  std::optional<double> Origin() const {
    UINT64 device_pos = 0, system_100ns = 0;
    if (!running || clock->GetPosition(&device_pos, &system_100ns) != S_OK || system_100ns == 0 || device_pos == 0) {
      return std::nullopt;
    }
    return static_cast<double>(system_100ns) / 10'000'000. - static_cast<double>(device_pos) / frequency;
  }

  ~Audio() {
    if (running) client->Stop();
  }
};

struct FgPaths {
  const wchar_t* companion = nullptr;
  const wchar_t* sdk = nullptr;
  bool early = false;
};

struct Generated {
  explicit Generated(UINT width, UINT height) : gpu(true, width, height) {}
  ~Generated() {
    if (module != nullptr) FreeLibrary(module);
  }

  d3d12_test::Gpu gpu;
  HMODULE module = nullptr;
  void* owner = nullptr;
  ComPtr<ID3D12Resource> motion, depth, stamps;
  std::array<ComPtr<ID3D12Resource>, 3> caption_layers;
  const ID3D11Texture2D* source_color = nullptr;
  uint64_t epoch = 0, sequence = 0, stamp = 0;
  int64_t ticks_100ns = 0, base_due_qpc = 0;
  bool reset = false, passthrough = false;
  unsigned subtitle = 0;
  unsigned prepared = 0, scheduled = 0, failed = 0, base_only = 0;
  std::array<std::atomic<bool>, GENERATED_STAMP> generation_callback{};

  void PrepareGuides() {
    const auto width = gpu.swapchain_width, height = gpu.swapchain_height;
    const auto size = static_cast<size_t>(width) * height;
    motion = gpu.Texture(width, height, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
    depth = gpu.Texture(width, height, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto transfer_motion = gpu.CreateTextureTransfer(motion.Get());
    auto transfer_depth = gpu.CreateTextureTransfer(depth.Get());
    // Fixed test guides isolate submission, output ownership and timing. They
    // do not measure the quality of the production vision estimator.
    const std::vector<float> zero_motion(size * 2, 0.f), flat_depth(size, .5f);
    gpu.UploadTexture(motion.Get(), transfer_motion, reinterpret_cast<const uint8_t*>(zero_motion.data()), size * 8, width * 8);
    gpu.UploadTexture(depth.Get(), transfer_depth, reinterpret_cast<const uint8_t*>(flat_depth.data()), size * 4, width * 4);
    gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (unsigned caption = 1; caption <= caption_layers.size(); ++caption) {
      auto& layer = caption_layers[caption - 1];
      layer = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST);
      auto transfer = gpu.CreateTextureTransfer(layer.Get());
      std::vector<uint8_t> pixels(size * 4, 0);
      for (unsigned glyph = 0; glyph < 2; ++glyph) {
        if ((caption & (1u << glyph)) == 0) continue;
        const unsigned left = 60 + 16 * glyph;
        for (unsigned y = 82; y < 92; ++y) {
          for (unsigned x = left; x < left + 10; ++x) {
            std::fill_n(pixels.begin() + 4 * (y * width + x), 4, uint8_t{128});
          }
        }
      }
      gpu.UploadTexture(layer.Get(), transfer, pixels.data(), pixels.size(), width * 4);
      gpu.Transition(layer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    gpu.Submit();
    stamps = gpu.Buffer(STAMP_COUNT * STAMP_ROW_BYTES * STAMP_HEIGHT, D3D12_HEAP_TYPE_UPLOAD);
    const D3D12_RANGE no_read{};
    uint8_t* bytes = nullptr;
    CheckHr(stamps->Map(0, &no_read, reinterpret_cast<void**>(&bytes)), "actual compositor stamp staging");
    for (unsigned id = 0; id < STAMP_COUNT; ++id) {
      uint8_t* cell = bytes + id * STAMP_ROW_BYTES * STAMP_HEIGHT;
      for (unsigned y = 0; y < STAMP_HEIGHT; ++y) {
        for (unsigned x = 0; x < STAMP_WIDTH; ++x) {
          const auto bit = x / 8;
          const uint8_t v = (bit == 7 || (bit < 7 && ((id >> bit) & 1u)) ? 242 : 4);
          const std::array<uint8_t, 4> pixel{v, v, v, 255};
          std::memcpy(cell + y * STAMP_ROW_BYTES + 4 * x, pixel.data(), pixel.size());
        }
      }
    }
    const D3D12_RANGE written{0, STAMP_COUNT * STAMP_ROW_BYTES * STAMP_HEIGHT};
    stamps->Unmap(0, &written);
  }

  static bool Prepare(const backend::Dx11SourceFrame* input, backend::WindowFrameDx12* frame, void* context) noexcept {
    auto* self = static_cast<Generated*>(context);
    if (self->passthrough) return false;
    ++self->prepared;
    if (input->application_color != self->source_color || input->application_attempt != self->stamp) {
      ++self->failed;
      return false;
    }
    frame->motion = self->motion.Get();
    frame->depth = self->depth.Get();
    frame->source_epoch = self->epoch;
    frame->source_sequence = self->sequence;
    frame->color_version = self->stamp;
    frame->source_time_ns = self->ticks_100ns * 100;
    frame->frame_time_ms = static_cast<float>(FRAME_MS);
    frame->motion_scale_x = static_cast<float>(self->gpu.swapchain_width);
    frame->motion_scale_y = static_cast<float>(self->gpu.swapchain_height);
    frame->enabled = true;
    frame->discontinuity = self->reset;
    frame->ui = (self->subtitle != 0 ? self->caption_layers[self->subtitle - 1].Get() : nullptr);
    frame->media = {.identified = true, .base_due_qpc = self->base_due_qpc, .interpolation_ui_known = true, .interpolation_ui = self->caption_layers[2].Get()};
    return true;
  }

  static void Submitted(const backend::Dx11SourceFrame*, const backend::WindowReceiptDx12* receipt, HRESULT hr, void* context) noexcept {
    auto* self = static_cast<Generated*>(context);
    if (self->passthrough) {
      self->failed += (hr != S_OK || receipt->result != backend::WindowResult::DISABLED);
      return;
    }
    self->scheduled += receipt->generation_scheduled;
    self->base_only += receipt->result == backend::WindowResult::MEDIA_BASE_ONLY;
    self->failed += FAILED(hr)
                    || (receipt->result != backend::WindowResult::READY && receipt->result != backend::WindowResult::WARMING
                        && receipt->result != backend::WindowResult::REPEATED
                        && receipt->result != backend::WindowResult::MEDIA_BASE_ONLY);
  }

  static void Observe(const backend::WindowObservationDx12* displayed, void* context) noexcept {
    auto* self = static_cast<Generated*>(context);
    const auto source_id = displayed->color_version;
    if (source_id == 0 || source_id >= GENERATED_STAMP || !displayed->generated) return;
    const auto desc = displayed->color->GetDesc();
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return;
    auto* commands = displayed->commands;
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                   .Transition = {.pResource = displayed->color,
                                                  .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                  .StateBefore = displayed->color_state,
                                                  .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
    if (barrier.Transition.StateBefore != barrier.Transition.StateAfter) commands->ResourceBarrier(1, &barrier);
    // Mark only the post-SDK I image, outside the body and subtitle scoring
    // regions. The independent observer still has to see real different pixels.
    const D3D12_TEXTURE_COPY_LOCATION source{
        .pResource = self->stamps.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = {.Offset = (source_id + GENERATED_STAMP) * STAMP_ROW_BYTES * STAMP_HEIGHT,
                            .Footprint = {.Format = desc.Format, .Width = STAMP_WIDTH, .Height = STAMP_HEIGHT, .Depth = 1, .RowPitch = static_cast<UINT>(STAMP_ROW_BYTES)}}};
    const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = displayed->color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    if (barrier.Transition.StateBefore != barrier.Transition.StateAfter) commands->ResourceBarrier(1, &barrier);
    self->generation_callback[source_id].store(true, std::memory_order_release);
  }
};

struct Window {
  HWND hwnd = nullptr;
  UINT width = WIDTH, height = HEIGHT;
  ComPtr<IDXGIFactory6> factory;
  ComPtr<IDXGIAdapter1> adapter;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> commands;
  ComPtr<ID3D11DeviceContext1> overlay;
  ComPtr<IDXGISwapChain3> chain;
  std::unique_ptr<Generated> fg;
  double frequency = 0.;

  void Open(const FgPaths* paths) {
    if (paths != nullptr) {
      width = 4 * WIDTH;
      height = 4 * HEIGHT;
    }
    LARGE_INTEGER qpc_frequency = {};
    QueryPerformanceFrequency(&qpc_frequency);
    frequency = static_cast<double>(qpc_frequency.QuadPart);
    CheckHr(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "DXGI factory");
    CheckHr(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)), "hardware GPU choice");
    DXGI_ADAPTER_DESC1 gpu = {};
    CheckHr(adapter->GetDesc1(&gpu), "hardware adapter identity");
    std::wcout << L"Adapter=" << gpu.Description << L'\n';
    CheckHr(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                              nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &commands),
            "real D3D11 video device");
    ComPtr<ID3D11Multithread> multithread;
    CheckHr(commands.As(&multithread), "D3D11 multithread protection");
    multithread->SetMultithreadProtected(TRUE);
    CheckHr(commands.As(&overlay), "separate D3D11 subtitle overlay");
    Check(media::mf::Install() && media::mf::ObserveDevice(device.Get()), "production MF media observer");
    const auto module = GetModuleHandleW(nullptr);
    const WNDCLASSW cls{.lpfnWndProc = DefWindowProcW, .hInstance = module, .lpszClassName = L"NexusOwnedMediaClockWindow"};
    RegisterClassW(&cls);
    hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST, cls.lpszClassName, L"Temporal media clock fixture",
                           WS_POPUP, 48, 80, static_cast<int>(width), static_cast<int>(height), nullptr, nullptr, module, nullptr);
    Check(hwnd != nullptr, "owned window created");
    const DXGI_SWAP_CHAIN_DESC1 desc{.Width = width, .Height = height, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = paths != nullptr ? DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL : DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
    if (paths == nullptr) {
      ComPtr<IDXGISwapChain1> created;
      CheckHr(factory->CreateSwapChainForHwnd(device.Get(), hwnd, &desc, nullptr, nullptr, &created), "native flip model swapchain");
      CheckHr(created.As(&chain), "real DXGI flip owner");
    } else {
      fg = std::make_unique<Generated>(width, height);
      const auto bridge_luid = fg->gpu.device->GetAdapterLuid();
      Check(bridge_luid.LowPart == gpu.AdapterLuid.LowPart && bridge_luid.HighPart == gpu.AdapterLuid.HighPart, "same actual DX11/12 bridge adapter");
      fg->module = LoadLibraryExW(paths->companion, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
      Check(fg->module != nullptr, "frozen companion module");
      const auto proc = GetProcAddress(fg->module, "NexusTemporalCreateFrontendDx11");
      Check(proc != nullptr, "native D3D11 frontend ABI1");
      const auto create = std::bit_cast<backend::CreateFrontendDx11Fn>(proc);
      fg->PrepareGuides();
      const backend::CreateFrontendDx11 request{
          .application_device = device.Get(), .application_context = commands.Get(), .bridge_device = fg->gpu.device.Get(), .window = {.queue = fg->gpu.queue.Get(), .factory = factory.Get(), .window = hwnd, .description = &desc, .library_path = paths->sdk, .observer = Generated::Observe, .observer_context = fg.get()}, .callbacks = {.prepare = Generated::Prepare, .submitted = Generated::Submitted, .context = fg.get()}};
      ComPtr<IDXGISwapChain4> hooked;
      Check(create(&request, &fg->owner, &hooked) == backend::WindowResult::READY && hooked && fg->owner != nullptr,
            "native SDK frontend owns the same primary window");
      CheckHr(hooked.As(&chain), "typed application-side native SDK frontend");
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  }

  ~Window() {
    media::mf::RetireBodyDevice(device.Get());
    chain.Reset();
    if (hwnd) DestroyWindow(hwnd);
    media::mf::Uninstall();
  }
};

struct PixelEvent {
  int64_t qpc = 0;
  uint64_t body_hash = 0;
  bool slate = false;
  unsigned caption = 0;
  std::array<int, 2> glyph_levels{}, reference_levels{};
};
struct DesktopEvents {
  ComPtr<IDXGIOutputDuplication> duplication;
  ComPtr<ID3D11DeviceContext> commands;
  ComPtr<ID3D11Texture2D> staging;
  std::array<PixelEvent, STAMP_COUNT> pixels{};
  std::vector<DXGI_FRAME_STATISTICS> statistics;
  HRESULT failure = S_OK;
  // Destroying the worker first keeps its input resources and samples alive.
  std::jthread worker;

  void Open(Window* window) {
    ComPtr<IDXGIOutput> monitor;
    CheckHr(window->chain->GetContainingOutput(&monitor), "window's actual output");
    ComPtr<IDXGIOutput1> monitor1;
    CheckHr(monitor.As(&monitor1), "desktop duplication interface");
    DXGI_OUTPUT_DESC output = {};
    CheckHr(monitor->GetDesc(&output), "actual desktop geometry");
    POINT origin{};
    Check(ClientToScreen(window->hwnd, &origin), "owned window crop origin");
    const auto left = origin.x - output.DesktopCoordinates.left;
    const auto top = origin.y - output.DesktopCoordinates.top;
    Check(left >= 0 && top >= 0, "whole fixture visible on output");
    ComPtr<ID3D11Device> capture_device;
    CheckHr(D3D11CreateDevice(window->adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                              nullptr, 0, D3D11_SDK_VERSION, &capture_device, nullptr, &commands),
            "independent desktop GPU observer");
    CheckHr(monitor1->DuplicateOutput(capture_device.Get(), &duplication), "independent actual desktop duplication");
    const auto width = window->width, height = window->height;
    Check(static_cast<UINT>(left) + width <= static_cast<UINT>(output.DesktopCoordinates.right - output.DesktopCoordinates.left)
              && static_cast<UINT>(top) + height <= static_cast<UINT>(output.DesktopCoordinates.bottom - output.DesktopCoordinates.top),
          "entire independent viewport lies inside one monitor");
    const D3D11_TEXTURE2D_DESC desc{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    CheckHr(capture_device->CreateTexture2D(&desc, nullptr, &staging), "private fixture crop staging");
    const D3D11_BOX crop{static_cast<UINT>(left), static_cast<UINT>(top), 0,
                         static_cast<UINT>(left) + width, static_cast<UINT>(top) + height, 1};
    worker = std::jthread([this, crop, width, height, chain = window->chain](std::stop_token stop) {
      UINT previous = 0;
      while (!stop.stop_requested()) {
        DXGI_FRAME_STATISTICS display = {};
        if (SUCCEEDED(chain->GetFrameStatistics(&display)) && display.PresentCount != previous) {
          previous = display.PresentCount;
          statistics.push_back(display);
        }
        DXGI_OUTDUPL_FRAME_INFO update = {};
        ComPtr<IDXGIResource> snapshot;
        const auto acquire = duplication->AcquireNextFrame(6, &update, &snapshot);
        if (acquire == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(acquire)) {
          failure = acquire;
          return;
        }
        if (update.LastPresentTime.QuadPart > 0) {
          ComPtr<ID3D11Texture2D> texture;
          if (SUCCEEDED(snapshot.As(&texture))) {
            commands->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &crop);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            if (SUCCEEDED(commands->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
              const auto rgb = [&](UINT x, UINT y) { return static_cast<const uint8_t*>(mapped.pData) + mapped.RowPitch * y + 4 * x; };
              const auto white = [&](UINT x, UINT y) { const auto* p = rgb(x, y); return p[0] > 150 && p[1] > 150 && p[2] > 150; };
              unsigned marker = 0;
              for (UINT bit = 0; bit < 7; ++bit) {
                marker |= static_cast<unsigned>(white(4 + 8 * bit, 4)) << bit;
              }
              // A distinctive slate and timestamp appear in our own crop only;
              // pixels of other windows are neither retained nor logged.
              if (marker > 0 && white(60, 4) && !white(68, 4) && pixels[marker].qpc == 0) {
                auto& out = pixels[marker];
                out.qpc = update.LastPresentTime.QuadPart;
                out.slate = white(114, 7);
                out.glyph_levels = {rgb(64, 86)[0], rgb(80, 86)[0]};
                out.reference_levels = {rgb(104, 86)[0], rgb(118, 86)[0]};
                out.caption = static_cast<unsigned>(out.glyph_levels[0] > 80) + 2 * static_cast<unsigned>(out.glyph_levels[1] > 80);
                out.body_hash = 1469598103934665603ull;
                const UINT bound = (height == HEIGHT ? 70u : height - 20);
                const UINT step = (height == HEIGHT ? 2u : 4u);
                for (UINT y = 20; y < bound; y += step) {
                  if (y >= 78 && y < 95) continue;
                  for (UINT x = 4; x < width - 4; x += step) {
                    const auto* p = rgb(x, y);
                    for (unsigned component = 0; component < 3; ++component) {
                      out.body_hash = (out.body_hash ^ p[component]) * 1099511628211ull;
                    }
                  }
                }
              }
              commands->Unmap(staging.Get(), 0);
            }
          }
        }
        duplication->ReleaseFrame();
      }
    });
  }
};

struct Submitted {
  unsigned stamp = 0;
  UINT present_count = 0;
  unsigned epoch = 0;
  bool repeat = false;
  bool slate = false;
  unsigned caption = 0;
  uint64_t source_generation = 0;
  uint64_t source_sequence = 0;
  int64_t pts = 0;
  double expected_qpc = 0.;
  double submitted_qpc = 0.;
};

void Run(const wchar_t* clip, const char* label, const FgPaths* paths = nullptr) {
  Window window;
  window.Open(paths);
  const auto frame_count = (window.fg ? FG_FRAMES : FRAMES);
  const bool early = paths != nullptr && paths->early;
  const bool include_repeat = !early;
  DesktopEvents display;
  display.Open(&window);
  Audio audio;
  const auto audio_result = audio.Open();
  bool measured_audio = SUCCEEDED(audio_result);
  std::cout << "clip=" << label << " audio_endpoint=" << (measured_audio ? "public_WASAPI" : "relative_only")
            << " audio_result=" << static_cast<uint32_t>(audio_result) << '\n';

  ComPtr<IMFDXGIDeviceManager> manager;
  UINT reset = 0;
  CheckHr(MFCreateDXGIDeviceManager(&reset, &manager), "real MF device manager");
  CheckHr(manager->ResetDevice(window.device.Get(), reset), "media decode GPU");
  ComPtr<IMFAttributes> options;
  CheckHr(MFCreateAttributes(&options, 3), "MF decode options");
  CheckHr(options->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.Get()), "public DXGI samples");
  options->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
  ComPtr<IMFSourceReader> reader;
  CheckHr(MFCreateSourceReaderFromURL(clip, options.Get(), &reader), "existing actual encoded video");
  ComPtr<IMFMediaType> decoded;
  CheckHr(MFCreateMediaType(&decoded), "decode media type");
  decoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  decoded->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  CheckHr(reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, decoded.Get()), "decode NV12");
  ComPtr<ID3D11VideoDevice> video_device;
  ComPtr<ID3D11VideoContext> video_context;
  CheckHr(window.device.As(&video_device), "D3D11 video device");
  CheckHr(window.commands.As(&video_context), "D3D11 video context");
  const D3D11_VIDEO_PROCESSOR_CONTENT_DESC processor_desc{.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
                                                          .InputFrameRate = {25, 1},
                                                          .InputWidth = WIDTH,
                                                          .InputHeight = HEIGHT,
                                                          .OutputFrameRate = {25, 1},
                                                          .OutputWidth = window.width,
                                                          .OutputHeight = window.height,
                                                          .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
  ComPtr<ID3D11VideoProcessorEnumerator> formats;
  ComPtr<ID3D11VideoProcessor> processor;
  CheckHr(video_device->CreateVideoProcessorEnumerator(&processor_desc, &formats), "native color conversion format");
  CheckHr(video_device->CreateVideoProcessor(formats.Get(), 0, &processor), "native color conversion processor");
  const RECT source_visible{0, 0, WIDTH, HEIGHT};
  const RECT output_visible{0, 0, static_cast<LONG>(window.width), static_cast<LONG>(window.height)};
  video_context->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &source_visible);
  video_context->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &output_visible);
  video_context->VideoProcessorSetOutputTargetRect(processor.Get(), TRUE, &output_visible);

  struct Frame {
    ComPtr<ID3D11Texture2D> scene;
    int64_t pts = 0;
  };
  std::vector<Submitted> submitted;
  guides::Sequence sequence;
  uint64_t previous_generation = 0;
  int64_t first_pts = 0;
  unsigned stamp = 0;
  for (unsigned epoch = 0; epoch < 2; ++epoch) {
    std::vector<Frame> frames(frame_count);
    if (epoch != 0) {
      PROPVARIANT beginning = {};
      beginning.vt = VT_I8;
      CheckHr(reader->SetCurrentPosition(GUID_NULL, beginning), "real MF seek");
    }
    for (unsigned index = 0; index < frames.size(); ++index) {
      DWORD actual = 0, flags = 0;
      ComPtr<IMFSample> sample;
      CheckHr(reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &actual, &flags, &frames[index].pts, &sample),
              "real MF compressed input decode");
      Check(sample != nullptr, "sample, not a stream tick");
      if (epoch == 0 && index == 0) first_pts = frames[0].pts;
      Check(frames[index].pts == first_pts + index * 400'000ll, "actual chronological media delivery");
      ComPtr<IMFMediaBuffer> buffer;
      ComPtr<IMFDXGIBuffer> dxgi;
      ComPtr<ID3D11Texture2D> nv12;
      UINT subresource = 0;
      CheckHr(sample->GetBufferByIndex(0, &buffer), "actual sample buffer");
      CheckHr(buffer.As(&dxgi), "hardware decoded surface");
      CheckHr(dxgi->GetResource(IID_PPV_ARGS(&nv12)), "native underlying scene");
      CheckHr(dxgi->GetSubresourceIndex(&subresource), "actual decode subresource");
      const D3D11_TEXTURE2D_DESC scene_desc{.Width = window.width, .Height = window.height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET};
      CheckHr(window.device->CreateTexture2D(&scene_desc, nullptr, &frames[index].scene), "kept real converted frame");
      D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_desc{.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D};
      input_desc.Texture2D.ArraySlice = subresource;
      ComPtr<ID3D11VideoProcessorInputView> source_view;
      ComPtr<ID3D11VideoProcessorOutputView> scene_view;
      CheckHr(video_device->CreateVideoProcessorInputView(nv12.Get(), formats.Get(), &input_desc, &source_view), "native decode read");
      const D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC target_desc{.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
      CheckHr(video_device->CreateVideoProcessorOutputView(frames[index].scene.Get(), formats.Get(), &target_desc, &scene_view), "real base color");
      const D3D11_VIDEO_PROCESSOR_STREAM stream{.Enable = TRUE, .pInputSurface = source_view.Get()};
      CheckHr(video_context->VideoProcessorBlt(processor.Get(), scene_view.Get(), index, 1, &stream), "actual MF sample color conversion");
    }

    double start = Counter() / window.frequency;
    if (measured_audio) {
      measured_audio = SUCCEEDED(audio.Start());
      std::optional<double> zero;
      if (measured_audio) {
        const auto limit = std::chrono::steady_clock::now() + 250ms;
        do {
          zero = audio.Origin();
          if (zero) break;
          std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < limit);
      }
      measured_audio = zero.has_value();
      start = zero.value_or(Counter() / window.frequency);
    }

    for (unsigned slot = 0; slot < frame_count + include_repeat; ++slot) {
      const bool repeat = include_repeat && slot == 1;
      const auto frame_index = (include_repeat ? (slot <= 1 ? 0u : slot - 1) : slot);
      const auto& decoded_frame = frames[frame_index];
      const double at = VIDEO_START_MS + (decoded_frame.pts - first_pts) * .0001 + (repeat ? FRAME_MS / 2. : 0.);
      const auto qpc_due = start + at / 1000.;
      const double producer_lead = (early ? .032 : .003);
      while (Counter() / window.frequency < qpc_due - producer_lead) {
        MSG message{};
        while (PeekMessageW(&message, window.hwnd, 0, 0, PM_REMOVE)) {
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
        std::this_thread::sleep_for(1ms);
      }

      ComPtr<ID3D11Texture2D> backbuffer;
      CheckHr(window.chain->GetBuffer(0, IID_PPV_ARGS(&backbuffer)), "actual window color");
      window.commands->CopyResource(backbuffer.Get(), decoded_frame.scene.Get());
      ComPtr<ID3D11RenderTargetView> target;
      CheckHr(window.device->CreateRenderTargetView(backbuffer.Get(), nullptr, &target), "subtitle layer target");

      const unsigned caption = (early && frame_index >= 5                                    ? (frame_index % 2 == 0 ? 2u : 1u)
                                : slot == 0                                                  ? 1u
                                : slot <= 2 || (window.fg && frame_index + 1 == frame_count) ? 2u
                                                                                             : 0u);
      const bool slate = frame_index == 3;
      const RECT strips[]{{0, 0, STAMP_WIDTH, STAMP_HEIGHT}, {106, 0, WIDTH, 14}, {0, 78, WIDTH, 94}};
      window.overlay->ClearView(target.Get(), DARK, strips, std::size(strips));
      ++stamp;
      for (unsigned bit = 0; bit < 7; ++bit) {
        if ((stamp & (1u << bit)) != 0) {
          const RECT cell{static_cast<LONG>(bit * 8), 0, static_cast<LONG>((bit + 1) * 8), 8};
          window.overlay->ClearView(target.Get(), BRIGHT, &cell, 1);
        }
      }
      const RECT sentinel{56, 0, 64, 8};
      window.overlay->ClearView(target.Get(), BRIGHT, &sentinel, 1);
      if (window.fg) {
        // Full-opacity equivalent colors calibrate the independent capture.
        // The subtitle texture itself is transparent outside the glyphs.
        constexpr float single[]{.51f, .51f, .51f, 1.f};
        constexpr float double_composite[]{.755f, .755f, .755f, 1.f};
        const RECT single_tile{98, 82, 110, 92}, double_tile{114, 82, 124, 92};
        window.overlay->ClearView(target.Get(), single, &single_tile, 1);
        window.overlay->ClearView(target.Get(), double_composite, &double_tile, 1);
      } else if (caption != 0) {
        const RECT glyph = (caption == 1 ? RECT{60, 82, 70, 92} : RECT{76, 82, 86, 92});
        window.overlay->ClearView(target.Get(), BRIGHT, &glyph, 1);
      }
      if (slate) {
        const RECT clap{106, 0, WIDTH, 14};
        window.overlay->ClearView(target.Get(), BRIGHT, &clap, 1);
      }

      const auto chain = reinterpret_cast<uintptr_t>(window.chain.Get());
      const guides::Frame application{
          .output = {.swapchain = chain, .device = reinterpret_cast<uintptr_t>(window.device.Get()), .generation = 1},
          .source = {.kind = guides::frame_policy::SourceKind::APPLICATION, .source = chain, .generation = 1, .sequence = stamp},
          .time = {.ticks = static_cast<int64_t>(Counter() / window.frequency * 1'000'000'000.)},
          .region = {.width = window.width, .height = window.height}};
      const auto source = media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(backbuffer.Get())}, application);
      Check(source.associated && source.metadata.public_pts && source.frame.time.ticks == decoded_frame.pts
                && source.metadata.duration_100ns == 400'000,
            "displayed swapchain input is the actual same MF sample");
      const auto observed = sequence.Observe(source.frame);
      Check(observed == (repeat ? guides::Observation::REPEATED : guides::Observation::NEW_FRAME), "subtitle-only repeat does not advance decoded body");
      if (slot == 0) {
        Check(source.frame.source.generation != previous_generation && !sequence.pair.continuous, "seek and first body start new generation");
        previous_generation = source.frame.source.generation;
      } else if (!repeat) {
        Check(sequence.pair.continuous, "real presentation-order adjacent continuation");
      }
      if (window.fg) {
        window.fg->source_color = backbuffer.Get();
        window.fg->epoch = source.frame.source.generation;
        window.fg->sequence = source.frame.source.sequence;
        window.fg->stamp = stamp;
        window.fg->ticks_100ns = source.frame.time.ticks;
        window.fg->base_due_qpc = static_cast<int64_t>(qpc_due * window.frequency);
        window.fg->subtitle = caption;
        window.fg->reset = slot == 0;
      }
      const auto submitted_at = Counter() / window.frequency;
      CheckHr(window.chain->Present(window.fg ? 0 : 1, 0), "native desktop presentation");
      UINT count = 0;
      CheckHr(window.chain->GetLastPresentCount(&count), "native physical Present id");
      submitted.push_back({.stamp = stamp, .present_count = count, .epoch = epoch, .repeat = repeat, .slate = slate, .caption = caption, .source_generation = source.frame.source.generation, .source_sequence = source.frame.source.sequence, .pts = source.frame.time.ticks, .expected_qpc = qpc_due, .submitted_qpc = submitted_at});
    }
    std::this_thread::sleep_for(36ms);
    if (measured_audio) {
      const auto endpoint_zero = audio.Origin();
      Check(endpoint_zero.has_value() && std::abs((*endpoint_zero - start) * 1000.) < 20., "live WASAPI clock stays correlated beyond audible slate");
    }
  }
  constexpr unsigned RETIRED_UI_STAMP = STAMP_COUNT - 1;
  if (window.fg && !early) {
    // The last media base has a real active late subtitle. The same native
    // frontend then publishes an ordinary base after the media path stops.
    window.fg->passthrough = true;
    ComPtr<ID3D11Texture2D> backbuffer;
    ComPtr<ID3D11RenderTargetView> target;
    CheckHr(window.chain->GetBuffer(0, IID_PPV_ARGS(&backbuffer)), "same window's ordinary buffer after media");
    CheckHr(window.device->CreateRenderTargetView(backbuffer.Get(), nullptr, &target), "ordinary base after media");
    window.commands->ClearRenderTargetView(target.Get(), DARK);
    const RECT next_base_marker{0, 0, 64, 8};
    window.overlay->ClearView(target.Get(), BRIGHT, &next_base_marker, 1);
    CheckHr(window.chain->Present(0, 0), "real ordinary base after media deactivation");
    std::this_thread::sleep_for(64ms);
  }
  display.worker.request_stop();
  display.worker.join();
  CheckHr(display.failure, "actual desktop duplication maintained");
  if (window.fg && !early) {
    const auto& retired = display.pixels[RETIRED_UI_STAMP];
    Check(retired.qpc != 0 && retired.caption == 0, "same owner's next ordinary base preserves no retired media subtitle");
    std::cout << "native_media_ui_retirement=1 ordinary_base_caption=" << retired.caption << '\n';
  }
  if (window.fg) {
    unsigned observed_i = 0, distinct_i = 0, in_order = 0, base_seen = 0, base_overlay_mismatch = 0, interpolation_overlay_mismatch = 0;
    const auto has_exact_layer = [](const PixelEvent& pixels, unsigned expected) {
      if (pixels.caption != expected) return false;
      for (unsigned i = 0; i < pixels.glyph_levels.size(); ++i) {
        if ((expected & (1u << i)) == 0) continue;
        if (std::abs(pixels.glyph_levels[i] - pixels.reference_levels[0]) > 10
            || std::abs(pixels.glyph_levels[i] - pixels.reference_levels[1]) < 25) return false;
      }
      return true;
    };
    double worst_late_i = -1., earliest_producer_i = 1.e9, worst_late_b = -1.;
    for (unsigned index = 0; index < submitted.size(); ++index) {
      const auto& item = submitted[index];
      const auto& base = display.pixels[item.stamp];
      const auto& interpolation = display.pixels[item.stamp + GENERATED_STAMP];
      base_seen += base.qpc != 0;
      base_overlay_mismatch += base.qpc != 0 && (!has_exact_layer(base, item.caption) || base.slate != item.slate);
      if (base.qpc != 0 && item.caption != 0) {
        std::cout << "native_b_subtitle source=" << item.source_sequence << " expected=" << item.caption
                  << " observed=" << base.caption << " glyph=" << base.glyph_levels[0] << ',' << base.glyph_levels[1]
                  << " reference=" << base.reference_levels[0] << ',' << base.reference_levels[1] << '\n';
      }
      if (base.qpc != 0) {
        worst_late_b = (std::max)(worst_late_b, (base.qpc / window.frequency - item.expected_qpc) * 1000.);
      }
      if (!window.fg->generation_callback[item.stamp].load(std::memory_order_acquire)) continue;
      Check(index > 0 && submitted[index - 1].source_generation == item.source_generation && !item.repeat,
            "native generation never crosses seek/reset and only follows genuinely adjacent bodies");
      const auto& previous = submitted[index - 1];
      const auto& prev_base = display.pixels[previous.stamp];
      const auto due = (previous.expected_qpc + item.expected_qpc) * .5;
      const auto available_late_ms = (item.submitted_qpc - due) * 1000.;
      earliest_producer_i = (std::min)(earliest_producer_i, available_late_ms);
      const bool seen = interpolation.qpc != 0;
      const bool both_bases = base.qpc != 0 && prev_base.qpc != 0;
      const bool ordered = seen && both_bases && prev_base.qpc < interpolation.qpc && interpolation.qpc < base.qpc;
      const bool distinct = seen && both_bases && interpolation.body_hash != prev_base.body_hash && interpolation.body_hash != base.body_hash;
      observed_i += seen;
      interpolation_overlay_mismatch += seen && !has_exact_layer(interpolation, 3);
      distinct_i += distinct;
      in_order += ordered;
      const auto late = seen ? (interpolation.qpc / window.frequency - due) * 1000. : -1.;
      const auto base_late = base.qpc != 0 ? (base.qpc / window.frequency - item.expected_qpc) * 1000. : -1.;
      if (seen) worst_late_i = (std::max)(worst_late_i, late);
      std::cout << "native_i source_epoch=" << item.source_generation << " pts_100ns=" << item.pts
                << " displayed=" << seen << " distinct_body=" << distinct << " ordered_between_bases=" << ordered
                << " source_available_after_i_due_ms=" << available_late_ms << " i_late_ms=" << late << " b_late_ms=" << base_late
                << " rendered_caption=" << interpolation.caption
                << " glyph=" << interpolation.glyph_levels[0] << ',' << interpolation.glyph_levels[1]
                << " reference=" << interpolation.reference_levels[0] << ',' << interpolation.reference_levels[1] << '\n';
    }
    std::cout << "OBSERVED_MANUAL_FG " << label << " source_presents=" << submitted.size() << " base_seen=" << base_seen
              << " base_overlay_mismatches=" << base_overlay_mismatch << " midpoint_overlay_mismatches=" << interpolation_overlay_mismatch
              << " prepared=" << window.fg->prepared << " scheduled=" << window.fg->scheduled
              << " physical_i=" << observed_i << " distinct_i=" << distinct_i << " ordered_i=" << in_order
              << " base_only=" << window.fg->base_only << " errors=" << window.fg->failed
              << " earliest_producer_after_i_due_ms=" << (observed_i == 0 ? 0. : earliest_producer_i)
              << " worst_i_late_ms=" << worst_late_i << " worst_b_late_ms=" << worst_late_b
              << " actual_time=" << (measured_audio ? "WASAPI_audio_device" : "observed_QPC_relative") << '\n';
    Check(window.fg->failed == 0 && window.fg->prepared == submitted.size(), "every native frontend source is admitted at its actual logical sequence");
    Check(base_seen == submitted.size() && base_overlay_mismatch == 0, "actual base and subtitle are visible for every accepted app Present");
    if (early) {
      Check(observed_i != 0 && observed_i == window.fg->scheduled && observed_i == in_order && observed_i == distinct_i,
            "genuine separately timed interpolation reaches the real window between its pixel-distinct bases");
      Check(interpolation_overlay_mismatch == 0, "midpoint's separate subtitle is composed exactly once, not inherited from its bases");
      Check(worst_late_i < FRAME_MS / 2. && earliest_producer_i < 0., "actual early interpolation has a separate deadline before its next base");
    } else {
      Check(window.fg->base_only >= 2 * (frame_count - 1) && observed_i == 0 && window.fg->scheduled == 0,
            "late consecutive real bases never replay an interpolation or feed a pending phantom");
    }
    return;
  }

  std::array<uint64_t, 2> previous_body{};
  std::array<double, 2> clap_error_ms{};
  double worst_ms = 0.;
  unsigned corroborated = 0;
  for (const auto& item : submitted) {
    const auto& pixels = display.pixels[item.stamp];
    Check(pixels.qpc > 0 && pixels.slate == item.slate && pixels.caption == item.caption, "actual displayed marker, subtitle and slate match source plan");
    if (item.repeat) {
      Check(pixels.body_hash == previous_body[item.epoch], "actual repeat preserves movie body while changing subtitle");
    } else if (item.source_sequence > 1) {
      Check(pixels.body_hash != previous_body[item.epoch], "actual adjacent decoded bodies differ");
    }
    previous_body[item.epoch] = pixels.body_hash;
    const double delta_ms = (pixels.qpc / window.frequency - item.expected_qpc) * 1000.;
    worst_ms = (std::max)(worst_ms, std::abs(delta_ms));
    if (item.slate) clap_error_ms[item.epoch] = delta_ms;
    const auto stats = std::ranges::find(display.statistics, item.present_count, &DXGI_FRAME_STATISTICS::PresentCount);
    corroborated += stats != display.statistics.end();
    std::cout << "display stamp=" << item.stamp << " native_present=" << item.present_count
              << " epoch=" << item.source_generation << " source=" << item.source_sequence << " pts_100ns=" << item.pts
              << " caption=" << pixels.caption << " slate=" << pixels.slate << " delta_ms=" << delta_ms << '\n';
  }
  Check(sequence.accepted == 2 * frame_count, "real repeats do not increment source cardinality");
  Check(corroborated != 0, "independent desktop evidence has native DXGI corroboration");
  Check(worst_ms < FRAME_MS, "actual video presentation stays within one 25fps source interval of clock schedule");
  if (measured_audio) {
    Check(std::abs(clap_error_ms[0]) < 25. && std::abs(clap_error_ms[1]) < 25., "actual visible slate stays within 25ms of real playback-clock clap");
  }
  std::cout << "PASS " << label << " pixel_display=" << submitted.size() << " dxgi_stats=" << corroborated
            << " accepted_sources=" << sequence.accepted << " repeats=2 subtitle_changes=2"
            << " actual_time=" << (measured_audio ? "WASAPI_audio_device" : "observed_QPC_relative")
            << " clap_delta_ms=" << clap_error_ms[0] << ',' << clap_error_ms[1]
            << " worst_delta_ms=" << worst_ms << '\n';
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 3 && argc != 5) return 2;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  std::cout << std::unitbuf;
  if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
  if (FAILED(MFStartup(MF_VERSION))) {
    CoUninitialize();
    return 2;
  }
  int result = 0;
  try {
    if (argc == 5) {
      FgPaths paths{.companion = argv[3], .sdk = argv[4]};
      Run(argv[2], "reordered_H264_missed_I_no_B_delay", &paths);
      paths.early = true;
      Run(argv[2], "reordered_H264_early_I_same_owner", &paths);
    } else {
      Run(argv[1], "ordinary_H264");
      Run(argv[2], "reordered_H264");
    }
  } catch (const std::exception& failure) {
    std::cerr << "FAIL native media window: " << failure.what() << '\n';
    result = 1;
  }
  MFShutdown();
  CoUninitialize();
  return result;
}
