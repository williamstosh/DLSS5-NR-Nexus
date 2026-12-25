/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <DirectXPackedVector.h>
#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../hdr/truehdr.hpp"
#include "d3d12_test_gpu.hpp"
#include "sr_runtime_identity_cases.hpp"

namespace {
namespace nr = renodx::addons::dlss5;
namespace backend = nr::temporal_backend;
namespace dlss = nr::native_dlaa;
namespace hdr = nr::hdr::truehdr;
namespace sr = nr::sr;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using Result = dlss::Result;

constexpr auto SDR = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr auto BGRA = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr auto RGB10 = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr auto LINEAR = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr auto COMMON = D3D12_RESOURCE_STATE_COMMON;
constexpr auto FEATURE = NVSDK_NGX_Feature_Reserved14;
constexpr auto SETTINGS = hdr::Settings::FromPaperWhite(100, 100, 203, 1000);
static_assert(SETTINGS.middle_gray == 43 && SETTINGS.Valid());
static_assert(hdr::Settings::FromPaperWhite(201, UINT32_MAX, 0, UINT32_MAX).Valid());
static_assert(hdr::Settings::FromPaperWhite(200, 0, UINT32_MAX, 0).middle_gray == 100);
static_assert(!hdr::Settings{.peak_nits = 399}.Valid());

void Ready(const dlss::Status& status) {
  if (status.result == Result::READY) return;
  std::cerr << "SDK=0x" << std::hex << status.sdk << " HRESULT=0x" << status.hresult << std::dec << '\n';
  throw std::runtime_error(status.reason ? status.reason : "NGX operation failed");
}

template <typename Read>
void Await(Read read) {
  const auto deadline = Clock::now() + std::chrono::seconds(60);
  auto status = read();
  while (status.result == Result::BUSY && Clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    status = read();
  }
  Ready(status);
}

void VerifyRuntime(sr::RuntimeIdentity report, bool system) {
  const auto path = std::filesystem::current_path() / L"NR-Nexus" / L"nvngx_truehdr.dll";
  auto module = GetModuleHandleW(path.c_str());
  const auto selected = sr::ResolveTrueHdrRuntime(report, module);
  Check(report && selected && (system ? !module : selected.evidence == sr::RuntimeEvidence::FEATURE_IMAGE),
        "TrueHDR runtime must be identified by NGX and agree with the staged image");
  std::cout << "TrueHDR " << (system ? "system" : "staged") << " version=" << selected.major << '.'
            << selected.minor << '.' << selected.patch << " feature=14\n";
}

// Rec.709/D65 SDR codes. The lower quarter checks RGB channel handling
// independently of the gray ramp. There is no HDR signal in this fixture.
std::vector<uint32_t> Chart(backend::VideoExtent size, DXGI_FORMAT format) {
  std::vector<uint32_t> pixels(static_cast<size_t>(size.width) * size.height);
  for (uint32_t y = 0; y < size.height; ++y) {
    for (uint32_t x = 0; x < size.width; ++x) {
      const auto gray = x * 256 / size.width;
      const bool color = y >= size.height * 3 / 4;
      const auto red = (color ? 230u : gray);
      const auto green = (color ? 64u : gray);
      const auto blue = (color ? 32u : gray);
      auto& pixel = pixels[static_cast<size_t>(y) * size.width + x];
      if (format == RGB10) {
        pixel = 0xc0000000u | (red * 1023 / 255) | ((green * 1023 / 255) << 10) | ((blue * 1023 / 255) << 20);
      } else {
        const auto rb = (format == BGRA ? (blue | (red << 16)) : (red | (blue << 16)));
        pixel = 0xff000000u | (green << 8) | rb;
      }
    }
  }
  return pixels;
}

void VerifyChart(const uint8_t* image, uint32_t pitch, backend::VideoExtent size, DXGI_FORMAT format) {
  const auto nits = [&](uint32_t x, uint32_t y, uint32_t channel) {
    const auto* row = image + static_cast<size_t>(y) * pitch;
    if (format == LINEAR) {
      uint16_t half = 0;
      std::memcpy(&half, row + x * 8 + channel * 2, sizeof(half));
      return 80.0 * DirectX::PackedVector::XMConvertHalfToFloat(half);
    }
    uint32_t packed = 0;
    std::memcpy(&packed, row + x * 4, sizeof(packed));
    const auto code = ((packed >> (channel * 10)) & 1023u) / 1023.0;
    const auto p = std::pow(code, 32.0 / 2523);
    return 10000.0 * std::pow((std::max)(0.0, p - 3424.0 / 4096) / (2413.0 / 128 - 2392.0 / 128 * p), 16384.0 / 2610);
  };
  const auto gray = [&](uint32_t code) { return nits((2 * code + 1) * size.width / 512, size.height / 2, 1); };
  std::cout << " gray_nits_0_118_128_255=" << gray(0) << ',' << gray(118) << ',' << gray(128) << ',' << gray(255);
  Check(gray(0) >= 0 && gray(0) < .1 && gray(118) > 30 && gray(118) < 44 && gray(128) > gray(118)
            && gray(255) > 900 && gray(255) < 1050, "black, paper-white calibration and HDR peak");
  const auto x = size.width / 2, y = size.height * 7 / 8;
  Check(nits(x, y, 0) > nits(x, y, 1) && nits(x, y, 0) > nits(x, y, 2), "red channel order");
  uint32_t inversions = 0, flat = 0;
  for (uint32_t code = 1; code < 256; ++code) {
    const auto previous = gray(code - 1), current = gray(code);
    Check(std::isfinite(current), "finite chart output");
    inversions += current < previous;
    flat += current == previous;
  }
  std::cout << " gray_inversions=" << inversions << " flat_steps=" << flat << '\n';
  Check(inversions == 0, "monotonic gray ramp");
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::cout << std::unitbuf;
    Check(argc >= 2 && argc <= 3, "expected warp, dx11, dx12, dx12borrowed or dx12vsr [--system]");
    const std::string_view mode(argv[1]);
    const bool system = argc == 3 && std::string_view(argv[2]) == "--system";
    Check(argc == 2 || system, "invalid runtime option");
    if (mode == "warp") {
      sr_runtime_identity_cases::Run([](bool ok, std::string_view label) {
        if (!ok) {
          throw std::runtime_error(std::string(label));
        }
      });
      d3d12_test::Gpu gpu;
      static unsigned calls = 0;
      static std::atomic_uint released = 0;
      static bool allow_hdr = true;
      static bool close_create_list = false;
      static auto* const handle = reinterpret_cast<NVSDK_NGX_Handle*>(&calls);
      auto api = dlss::ApiDx12::Sdk();
      api.capabilities = +[](NVSDK_NGX_Parameter** value) {
        const auto created = nr::bridge::AllocateOwnedParameters(value);
        if (NVSDK_NGX_SUCCEED(created)) {
          (*value)->Set("TrueHDR.Available", 1);
          if (!allow_hdr) {
            (*value)->Set("TrueHDR.FeatureInitResult", static_cast<int>(NVSDK_NGX_Result_FAIL_FeatureNotSupported));
            (*value)->Set("VSR.Available", 1);
          }
        }
        return created;
      };
      api.destroy_parameters = nr::bridge::DestroyOwnedParameters;
      api.scratch_size = +[](NVSDK_NGX_Feature feature, const NVSDK_NGX_Parameter*, size_t* bytes) {
        *bytes = 0;
        return (feature == FEATURE ? NVSDK_NGX_Result_Success : NVSDK_NGX_Result_Fail);
      };
      api.create = +[](ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature, NVSDK_NGX_Parameter*, NVSDK_NGX_Handle** value) {
        *value = handle;
        if (close_create_list && FAILED(list->Close())) return NVSDK_NGX_Result_Fail;
        return (feature == FEATURE ? NVSDK_NGX_Result_Success : NVSDK_NGX_Result_Fail);
      };
      api.release = +[](NVSDK_NGX_Handle* value) {
        if (value == handle) {
          ++released;
        }
        return NVSDK_NGX_Result_Success;
      };
      api.evaluate = +[](ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle* value, const NVSDK_NGX_Parameter* params,
                         PFN_NVSDK_NGX_ProgressCallback) {
        ID3D12Resource* in = nullptr;
        ID3D12Resource* out = nullptr;
        params->Get(NVSDK_NGX_Parameter_Input1, &in);
        params->Get(NVSDK_NGX_Parameter_Output, &out);
        if (!in || !out || in == out || value != handle) return NVSDK_NGX_Result_FAIL_InvalidParameter;
        const auto source = in->GetDesc();
        const auto equals = [&](const char* key, uint32_t expected) {
          uint32_t actual = UINT32_MAX;
          return NVSDK_NGX_SUCCEED(params->Get(key, &actual)) && actual == expected;
        };
        if (!equals("TrueHDR.InLeft", 0) || !equals("TrueHDR.InTop", 0) || !equals("TrueHDR.OutLeft", 0)
            || !equals("TrueHDR.OutTop", 0) || !equals("TrueHDR.InRight", static_cast<uint32_t>(source.Width))
            || !equals("TrueHDR.OutRight", static_cast<uint32_t>(source.Width)) || !equals("TrueHDR.InBottom", source.Height)
            || !equals("TrueHDR.OutBottom", source.Height) || !equals("TrueHDR.MaxLuminance", SETTINGS.peak_nits)
            || !equals("TrueHDR.MiddleGray", SETTINGS.middle_gray) || !equals("TrueHDR.Contrast", SETTINGS.contrast)
            || !equals("TrueHDR.Saturation", SETTINGS.saturation)) return NVSDK_NGX_Result_FAIL_InvalidParameter;
        return (++calls == 2 ? NVSDK_NGX_Result_Fail : NVSDK_NGX_Result_Success);
      };
      for (const bool support : {true, false}) {
        allow_hdr = support;
        dlss::RuntimeDx12* runtime = nullptr;
        std::optional<dlss::Status> vsr, true_hdr;
        const auto status = dlss::RuntimeDx12::Create(api, {.device = gpu.device.Get(), .video_status = &vsr,
                                                            .true_hdr_status = &true_hdr}, &runtime);
        Check(status.result == Result::UNSUPPORTED && runtime && !runtime->initialized_here && vsr && true_hdr
                  && vsr->result == (support ? Result::UNSUPPORTED : Result::READY)
                  && true_hdr->result == (support ? Result::READY : Result::UNSUPPORTED)
                  && (support || true_hdr->sdk == NVSDK_NGX_Result_FAIL_FeatureNotSupported),
              "independent TrueHDR and VSR capability on a Core without DLSS");
        if (support) {
          auto feature = sr::video::TrueHdrFeatureDx12::Start(std::make_shared<dlss::SessionDx12>(), runtime);
          Await([&] { return feature->Read(); });
          auto input = gpu.Texture(32, 16);
          auto wrong = gpu.Texture(32, 16, LINEAR);
          ComPtr<ID3D12Resource> target;
          Check(SUCCEEDED(backend::AllocateVideoColor(gpu.device.Get(), {32, 16}, LINEAR, &target)), "mock HDR UAV");
          const auto record = [&](ID3D12Resource* destination, hdr::Settings settings = SETTINGS) {
            return feature->Record(gpu.list.Get(), input.Get(), destination, settings).result;
          };
          Check(calls == 1 && record(input.Get()) == Result::INVALID_INPUT && record(wrong.Get()) == Result::INVALID_INPUT
                    && record(target.Get(), {.middle_gray = 0}) == Result::INVALID_INPUT, "reject unsafe evaluations");
          {
            const nr::ngx_serial::Call game;
            Check(record(target.Get()) == Result::BUSY && calls == 1, "skip an occupied NGX turn without recording");
          }
          Check(record(target.Get()) == Result::FAILED && record(target.Get()) == Result::READY && calls == 3,
                "restore COMMON and reuse after a failed evaluation");
          gpu.Submit();
        }
        Ready(dlss::RuntimeDx12::Destroy(&runtime));
      }
      Check(released == 1, "release feature after the last submission");
      // Real WARP command-list rejection at the boundaries, with the SDK
      // call intentionally replaced only by a deterministic test callback.
      allow_hdr = true;
      close_create_list = true;
      dlss::RuntimeDx12* rejected_runtime = nullptr;
      std::optional<dlss::Status> rejected_hdr;
      dlss::RuntimeDx12::Create(api, {.device = gpu.device.Get(), .true_hdr_status = &rejected_hdr}, &rejected_runtime);
      Check(rejected_runtime && rejected_hdr && rejected_hdr->result == Result::READY, "warmup failure fixture");
      {
        auto feature = sr::video::TrueHdrFeatureDx12::Start(std::make_shared<dlss::SessionDx12>(), rejected_runtime);
        const auto deadline = Clock::now() + std::chrono::seconds(60);
        auto status = feature->Read();
        while (status.result == Result::BUSY && Clock::now() < deadline) {
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
          status = feature->Read();
        }
        Check(status.result == Result::FAILED && FAILED(status.hresult) && status.sdk == NVSDK_NGX_Result_Success
                  && status.reason && std::string_view(status.reason) == "truehdr_warmup_create_close"
                  && calls == 3 && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
              "actual rejected Close preserves successful SDK create and never evaluates or submits");
      }
      const auto release_deadline = Clock::now() + std::chrono::seconds(2);
      while (released.load() != 2 && Clock::now() < release_deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      Check(released == 2, "rejected unsubmitted feature released once");
      Ready(dlss::RuntimeDx12::Destroy(&rejected_runtime));
      close_create_list = false;
    } else if (mode == "dx11") {
      // Direct D3D11 is an independent API reference. The production DX11
      // path consumes its already-synchronized D3D12 bridge image instead.
      ComPtr<IDXGIFactory4> factory;
      Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory");
      ComPtr<IDXGIAdapter1> adapter;
      for (uint32_t index = 0; ; ++index) {
        DXGI_ADAPTER_DESC1 desc{};
        Check(SUCCEEDED(factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf())), "NVIDIA adapter");
        Check(SUCCEEDED(adapter->GetDesc1(&desc)), "adapter identity");
        if (desc.VendorId == 0x10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
          std::wcout << L"GPU fixture: " << desc.Description << L'\n';
          break;
        }
      }
      ComPtr<ID3D11Device> device;
      ComPtr<ID3D11DeviceContext> context;
      Check(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                        &device, nullptr, &context)), "D3D11 device");
      const auto directory = std::filesystem::current_path();
      const sr::RuntimePaths paths(directory);
      const NVSDK_NGX_FeatureCommonInfo info{.PathListInfo = paths.Info(),
                                             .LoggingInfo = {&sr::ReceiveNgxLog, NVSDK_NGX_LOGGING_LEVEL_ON, true}};
      sr::NgxLoadReport load;
      const auto require = [](NVSDK_NGX_Result result) {
        if (NVSDK_NGX_FAILED(result)) {
          std::cerr << "D3D11 NGX failure 0x" << std::hex << result << std::dec << '\n';
          throw std::runtime_error("D3D11 operation failed");
        }
      };
      require(NVSDK_NGX_D3D11_Init_with_ProjectID(dlss::PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM, NR_NEXUS_NAME,
                                                  directory.c_str(), device.Get(), &info));
      NVSDK_NGX_Parameter* parameters = nullptr;
      NVSDK_NGX_Handle* handle = nullptr;
      try {
        require(NVSDK_NGX_D3D11_GetCapabilityParameters(&parameters));
        Check(parameters != nullptr, "D3D11 parameters");
        int available = 0;
        require(parameters->Get("TrueHDR.Available", &available));
        Check(available != 0, "D3D11 TrueHDR support");
        size_t scratch = 0;
        require(NVSDK_NGX_D3D11_GetScratchBufferSize(FEATURE, parameters, &scratch));
        Check(scratch == 0, "D3D11 scratch size");
        require(NVSDK_NGX_D3D11_CreateFeature(context.Get(), FEATURE, parameters, &handle));
        Check(handle != nullptr, "D3D11 feature");
        VerifyRuntime(load.true_hdr, system);
        constexpr backend::VideoExtent SIZE{1920, 1080};
        for (const auto format : {SDR, BGRA, RGB10}) {
          const auto chart = Chart(SIZE, format);
          const D3D11_SUBRESOURCE_DATA data{.pSysMem = chart.data(), .SysMemPitch = SIZE.width * 4};
          D3D11_TEXTURE2D_DESC texture{.Width = SIZE.width, .Height = SIZE.height, .MipLevels = 1, .ArraySize = 1,
                                      .Format = format, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
          ComPtr<ID3D11Texture2D> input, target, readback;
          Check(SUCCEEDED(device->CreateTexture2D(&texture, &data, &input)), "D3D11 SDR input");
          texture.Format = LINEAR;
          texture.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
          Check(SUCCEEDED(device->CreateTexture2D(&texture, nullptr, &target)), "D3D11 scRGB UAV");
          texture.Usage = D3D11_USAGE_STAGING;
          texture.BindFlags = 0;
          texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
          Check(SUCCEEDED(device->CreateTexture2D(&texture, nullptr, &readback)), "D3D11 staging readback");
          parameters->Set(NVSDK_NGX_Parameter_Input1, static_cast<ID3D11Resource*>(input.Get()));
          parameters->Set(NVSDK_NGX_Parameter_Output, static_cast<ID3D11Resource*>(target.Get()));
          SETTINGS.Bind(parameters, SIZE.width, SIZE.height);
          require(NVSDK_NGX_D3D11_EvaluateFeature(context.Get(), handle, parameters));
          context->CopyResource(readback.Get(), target.Get());
          D3D11_MAPPED_SUBRESOURCE mapped{};
          Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "D3D11 GPU completion");
          std::cout << "D3D11 input=" << format << " output=" << LINEAR << " size=" << SIZE.width << 'x' << SIZE.height;
          VerifyChart(static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch, SIZE, LINEAR);
          context->Unmap(readback.Get(), 0);
          Check(SUCCEEDED(device->GetDeviceRemovedReason()), "healthy D3D11 device");
        }
      } catch (...) {
        if (handle) {
          NVSDK_NGX_D3D11_ReleaseFeature(handle);
        }
        if (parameters) {
          NVSDK_NGX_D3D11_DestroyParameters(parameters);
        }
        NVSDK_NGX_D3D11_Shutdown1(device.Get());
        throw;
      }
      const auto release = NVSDK_NGX_D3D11_ReleaseFeature(handle);
      const auto destroy = NVSDK_NGX_D3D11_DestroyParameters(parameters);
      const auto shutdown = NVSDK_NGX_D3D11_Shutdown1(device.Get());
      require(release);
      require(destroy);
      require(shutdown);
    } else if (mode == "dx12" || mode == "dx12vsr" || mode == "dx12borrowed") {
      d3d12_test::Gpu gpu(true);
      const auto identity = backend::client::NATIVE_DEVICE_IDENTITY(gpu.device.Get());
      const auto directory = std::filesystem::current_path();
      const bool borrowed = mode == "dx12borrowed";
      const auto check_caller = [] {
        NVSDK_NGX_Parameter* capability = nullptr;
        const auto read = NVSDK_NGX_D3D12_GetCapabilityParameters(&capability);
        int available = 0;
        const bool ready = NVSDK_NGX_SUCCEED(read) && capability
                           && NVSDK_NGX_SUCCEED(capability->Get("TrueHDR.Available", &available)) && available;
        if (capability) {
          Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_DestroyParameters(capability)), "free caller capabilities");
        }
        Check(ready, "the caller retains a working TrueHDR Core");
      };
      sr::RuntimeIdentity caller;
      if (borrowed) {
        sr::NgxLoadReport load;
        const sr::RuntimePaths paths(directory);
        const NVSDK_NGX_FeatureCommonInfo info{.PathListInfo = paths.Info(),
                                               .LoggingInfo = {&sr::ReceiveNgxLog, NVSDK_NGX_LOGGING_LEVEL_ON, true}};
        Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_Init_with_ProjectID(dlss::PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM,
            NR_NEXUS_NAME, directory.c_str(), gpu.device.Get(), &info)), "start caller-owned Core");
        check_caller();
        caller = load.true_hdr;
      }
      std::exception_ptr failure;
      try {
        auto session = dlss::SessionDx12::ForDevice(identity);
        Check(session && !session->Started(), "fresh NGX device");
        std::optional<hdr::StreamDx12> stream(std::in_place);
        Await([&] { return stream->Prepare(gpu.device.Get(), directory); });
        VerifyRuntime(sr::MergeRuntime(caller, stream->Identity()), system);
        dlss::Status status;
        auto* runtime = session->ReadTrueHdr(&status);
        Ready(status);
        Check(runtime && runtime->initialized_here == !borrowed && runtime->true_hdr_available, "TrueHDR device ownership");
        const bool vsr = mode == "dx12vsr";
        std::shared_ptr<sr::video::FeatureDx12> video;
        constexpr uint32_t DEBLUR = sr::video::QualityLevel(false, 2);
        constexpr backend::VideoExtent HD{1920, 1080}, UHD{3840, 2160};
        if (vsr) {
          Check(session->ReadVideo(&status) == runtime, "VSR and TrueHDR share exactly one initialized device");
          video = sr::video::FeatureDx12::Start(session, runtime, HD, HD, SDR, DEBLUR);
          Await([&] { return video->Read(); });
          const auto module = GetModuleHandleW((directory / L"NR-Nexus" / L"nvngx_vsr.dll").c_str());
          const auto version = sr::ResolveVideoRuntime(video->Identity(), module);
          Check(module && version.evidence == sr::RuntimeEvidence::FEATURE_IMAGE, "VSR runtime");
          std::cout << "VSR version=" << version.major << '.' << version.minor << '.' << version.patch << '\n';
        }
        const auto submit = [&] {
          gpu.Submit();
          Check(gpu.fence->GetCompletedValue() == gpu.serial && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
                "D3D12 queue completion and healthy device");
        };
        const auto run = [&](backend::VideoExtent size, DXGI_FORMAT format, DXGI_FORMAT destination, bool controls) {
          auto source = gpu.Texture(size.width, size.height, format, D3D12_RESOURCE_STATE_COPY_DEST);
          auto upload = gpu.CreateTextureTransfer(source.Get());
          const auto pixels = Chart(size, format);
          gpu.UploadTexture(source.Get(), upload, reinterpret_cast<const uint8_t*>(pixels.data()),
                            pixels.size() * sizeof(uint32_t), upload.row_bytes);
          gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, COMMON);
          ComPtr<ID3D12Resource> target, filtered;
          Check(SUCCEEDED(backend::AllocateVideoColor(gpu.device.Get(), size, destination, &target)), "TrueHDR target");
          const auto readback = gpu.CreateTextureTransfer(target.Get());
          if (vsr) {
            Check(SUCCEEDED(backend::AllocateVideoColor(gpu.device.Get(), size, format, &filtered)), "VSR target");
          }
          const auto record = [&](const hdr::Settings& settings) {
            auto* input = source.Get();
            if (video) {
              Ready(video->Record(gpu.list.Get(), source.Get(), filtered.Get(), DEBLUR, .5f));
              input = filtered.Get();
            }
            Ready(stream->Record(gpu.list.Get(), input, target.Get(), settings));
          };
          const auto read = [&](ID3D12Resource* color, const d3d12_test::TextureTransfer& transfer) {
            gpu.Transition(color, COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            gpu.RecordTextureReadback(color, transfer);
            gpu.Transition(color, D3D12_RESOURCE_STATE_COPY_SOURCE, COMMON);
            submit();
            return gpu.ReadTexture(transfer);
          };
          record(SETTINGS);
          auto reference = read(target.Get(), readback);
          std::cout << "D3D12 vsr=" << vsr << " input=" << format << " output=" << destination
                    << " size=" << size.width << 'x' << size.height << " fence=" << gpu.serial;
          VerifyChart(reference.data(), static_cast<uint32_t>(readback.row_bytes), size, destination);
          if (controls) {
            for (auto adjusted : {hdr::Settings{.contrast = 125}, hdr::Settings{.saturation = 0},
                                  hdr::Settings{.middle_gray = 50}, hdr::Settings{.peak_nits = 600}}) {
              record(adjusted);
              Check(read(target.Get(), readback) != reference, "live control must affect RGB");
            }
            record(SETTINGS);
            Check(read(target.Get(), readback) == reference, "identical SDR input restores identical output");
          }
          constexpr uint32_t COUNT = 16;
          auto timestamps = d3d12_test::CreateTimestampQueries(gpu, COUNT);
          for (uint32_t sample = 0; sample < COUNT; ++sample) {
            timestamps.Begin(gpu.list.Get(), sample);
            record(SETTINGS);
            timestamps.EndAndResolve(gpu.list.Get(), sample);
            if (sample % 4 == 3) {
              submit();
            }
          }
          std::array<double, COUNT> ms{};
          for (uint32_t sample = 0; sample < COUNT; ++sample) {
            ms[sample] = timestamps.Read(sample).gpu_ms;
          }
          std::ranges::sort(ms);
          std::cout << "D3D12 input=" << format << " output=" << destination << " vsr=" << vsr << " width=" << size.width
                    << " frames=" << COUNT << " median_gpu_ms=" << (ms[COUNT / 2 - 1] + ms[COUNT / 2]) / 2
                    << " max_gpu_ms=" << ms.back()
                    << " target_bytes=" << readback.row_bytes * size.height << '\n';
          const auto original = read(source.Get(), upload);
          Check(original.size() == pixels.size() * sizeof(uint32_t)
                    && std::memcmp(original.data(), pixels.data(), original.size()) == 0, "preserve source image");
        };
        run(HD, SDR, LINEAR, !vsr);
        if (!vsr && !borrowed) {
          run(HD, BGRA, LINEAR, false);
          run(HD, RGB10, LINEAR, false);
          run(UHD, SDR, LINEAR, false);
          run(UHD, SDR, RGB10, false);
        }
        // Dropping the final owner while a title call is active must defer
        // release and keep the same device lease until NGX is available.
        const std::weak_ptr<dlss::SessionDx12> closing = session;
        {
          const nr::ngx_serial::Call game;
          video.reset();
          session.reset();
          stream.reset();
          Check(!closing.expired(), "busy NGX retirement preserves the shared session");
        }
      } catch (...) {
        failure = std::current_exception();
      }
      const auto deadline = Clock::now() + std::chrono::seconds(10);
      for (;;) {
        auto replacement = dlss::SessionDx12::ForDevice(identity);
        if (replacement && !replacement->Started()) break;
        Check(Clock::now() < deadline, "deferred NGX retirement completed");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      if (borrowed) {
        check_caller();
        Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_Shutdown1(gpu.device.Get())), "caller closes its own Core");
      }
      if (failure) {
        std::rethrow_exception(failure);
      }
    } else {
      throw std::runtime_error("unknown test mode");
    }
    std::cout << "PASS TrueHDR " << mode << " evidence=" << (mode == "warp" ? "WARP+MOCK" : "NATIVE_NGX+NATIVE_GPU") << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "TrueHDR test failed: " << error.what() << '\n';
    return 1;
  }
}
