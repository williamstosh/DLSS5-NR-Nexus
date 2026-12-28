/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <windows.h>

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <temporal/standalone_xefg_dx12.hpp>


namespace {
namespace sdk = renodx::addons::dlss5::temporal_backend::standalone_xefg;
namespace output = renodx::addons::dlss5::temporal_backend::standalone_xefg_output;
using renodx::addons::dlss5::temporal_backend::standalone_xefg_camera::VirtualCamera;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
constexpr auto FORMAT = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr UINT CAPTURE_SOURCES = 4;
constexpr std::array BASE_CASES{"scene_change", "history_reset", "paused"};
constexpr LONG ALPHA_ROWS = 16;

void Require(bool valid, const char* stage) {
  if (!valid) throw std::runtime_error(stage);
}

void Check(HRESULT result, const char* stage) {
  if (FAILED(result)) {
    std::fprintf(stderr, "%s failed hr=0x%08lx\n", stage, result);
    throw std::runtime_error(stage);
  }
}

ComPtr<ID3D12Resource> Readback(ID3D12Device* device, UINT64 bytes) {
  constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes,
      .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  ComPtr<ID3D12Resource> data;
  Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_COPY_DEST,
                                        nullptr, IID_PPV_ARGS(&data)), "readback buffer");
  return data;
}

// Each recorder is confined to one queue. Its allocator lives for the run and
// is never reset, so earlier timestamps and copies can still be in flight.
struct Recorder {
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ComPtr<ID3D12Fence> fence;
  UINT64 value = 0;

  void Initialize(ID3D12Device* device, ID3D12CommandQueue* target) {
    queue = target;
    Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "allocator");
    Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                    IID_PPV_ARGS(&commands)), "command list");
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
  }

  void Submit() {
    Check(commands->Close(), "close");
    ID3D12CommandList* lists[]{commands.Get()};
    queue->ExecuteCommandLists(1, lists);
    Check(commands->Reset(allocator.Get(), nullptr), "reset");
  }

  void Drain() {
    Check(queue->Signal(fence.Get(), ++value), "signal");
    Check(fence->SetEventOnCompletion(value, nullptr), "wait");
    Require(fence->GetCompletedValue() == value, "GPU retirement");
  }
};

struct Capture {
  Recorder display;
  bool real_present = false;
  ComPtr<ID3D12Resource> data;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  UINT64 stride = 0;
  UINT count = 0, slots = 0, tail_start = 0;
  std::atomic_uint accepted = 0;
  std::atomic<HRESULT> error = S_OK;

  void Copy(ID3D12Resource* image, UINT index) {
    Require(image != nullptr && index < slots, "readback index");
    const auto desc = image->GetDesc();
    Require(desc.Format == FORMAT && desc.Width == footprint.Footprint.Width
        && desc.Height == footprint.Footprint.Height, "output format or size");
    auto* commands = display.commands.Get();
    D3D12_TEXTURE_COPY_LOCATION to{.pResource = data.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
    to.PlacedFootprint.Offset = index * stride;
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = image,
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    sdk::Transition(commands, image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    sdk::Transition(commands, image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  }
};

struct BaseProbe {
  const char* scenario;
  UINT source, scene, callback, output_slot, sdk_outputs;
  bool enabled, sdk_enabled, reset;
  xefg_swapchain_result_t generation;
};

// The offscreen receiver observes the final SDK callback. The SL receiver
// observes the B actually staged for the Host, regardless of its origin.
// Both compare against the application texture, independent of Tensor A/B.
Json CompareBases(const Capture& original, const Capture& capture, const void* output,
                  std::span<const BaseProbe> bases) {
  const auto& layout = original.footprint.Footprint;
  const uint64_t pixels = uint64_t{layout.Width} * layout.Height;
  Json result{{"format", "R10G10B10A2_UNORM"}, {"color_space", "RGB_FULL_G2084_NONE_P2020"},
              {"ui_mode", "NONE"}, {"hudless", false},
              {"input", "d3d12_application_color"}, {"output", "xefg_callback_before_present"}};
  void* raw = nullptr;
  Check(original.data->Map(0, nullptr, &raw), "map incoming color");
  for (size_t i = 0; i < bases.size(); ++i) {
    const auto& base = bases[i];
    const auto* source = static_cast<const std::byte*>(raw) + i * original.stride;
    const auto* image = static_cast<const std::byte*>(output) + base.output_slot * capture.stride;
    uint64_t different = 0, alpha = 0;
    std::array<uint64_t, 4> input_alpha{}, output_alpha{};
    Json sample{{"case", base.scenario}, {"source_sequence", base.source + 1}, {"scene", base.scene},
                {"color_version", base.source + 1}, {"receiver_sequence", base.callback + 1},
                {"requested_enabled", base.enabled}, {"sdk_enabled", base.sdk_enabled}, {"reset", base.reset},
                {"sdk_outputs", base.sdk_outputs}, {"sdk_framegen_result", base.generation}};
    // Ignore footprint alignment padding. Compare all 32 packed bits.
    for (UINT y = 0; y < layout.Height; ++y) {
      const auto* a = reinterpret_cast<const uint32_t*>(source + y * layout.RowPitch);
      const auto* b = reinterpret_cast<const uint32_t*>(image + y * layout.RowPitch);
      for (UINT x = 0; x < layout.Width; ++x) {
        ++input_alpha[a[x] >> 30];
        ++output_alpha[b[x] >> 30];
        if (a[x] == b[x]) continue;
        if (different == 0) {
          sample["first_difference"] = {{"x", x}, {"y", y}, {"input", a[x]}, {"output", b[x]}};
        }
        ++different;
        if ((a[x] >> 30) != (b[x] >> 30)) ++alpha;
      }
    }
    if (std::string_view(base.scenario) == BASE_CASES.front()) {
      const auto band = uint64_t{layout.Width} * ALPHA_ROWS;
      Require(input_alpha == std::array{band, band, band, pixels - 3 * band}, "R10 input alpha pattern");
    }
    sample["opaque_input"] = input_alpha.back() == pixels;
    sample["input_alpha_histogram"] = input_alpha;
    sample["output_alpha_histogram"] = output_alpha;
    const auto add = [&](Json& totals) {
      if (totals.is_null()) totals = Json::object();
      totals["images"] = totals.value("images", 0u) + 1;
      totals["compared_pixels"] = totals.value("compared_pixels", uint64_t{}) + pixels;
      totals["different_pixels"] = totals.value("different_pixels", uint64_t{}) + different;
      totals["alpha_differences"] = totals.value("alpha_differences", uint64_t{}) + alpha;
    };
    add(sample);
    add(result["by_case"][base.scenario]);
    add(result["total"]);
    result["frames"].push_back(std::move(sample));
    std::printf("B case=%s sequence=%u receiver=%u sdk_outputs=%u different=%llu/%llu alpha=%llu\n",
        base.scenario, base.source + 1, base.callback + 1, base.sdk_outputs, different, pixels, alpha);
  }
  constexpr D3D12_RANGE no_write{};
  original.data->Unmap(0, &no_write);
  result["all_pixels_equal"] = result["total"]["different_pixels"] == 0;
  std::printf("B total %s\n", result["total"].dump().c_str());
  return result;
}

// Optional 2x input for the same offscreen receiver. Each plane is a tightly
// packed array of four-byte pixels. Motion is unjittered current-to-previous
// displacement in pixels, with positive Y down. The first field seeds history.
struct RecordedSequence {
  Json frames;
  std::string arm;
  UINT spacing = 0;
  UINT count = 0;
  uint64_t frequency = 0;
  std::array<std::ifstream, 3> planes;
  std::vector<ComPtr<ID3D12Resource>> uploads;

  void Open(const std::filesystem::path& root, std::string variant, UINT width, UINT height) {
    arm = std::move(variant);
    if (arm == "adjacent-ue4" || arm == "adjacent-nvof") spacing = 1;
    if (arm == "holdout-camera" || arm == "holdout-nvof") spacing = 2;
    Require(spacing != 0, "replay variant");
    std::ifstream input(root / "manifest.json");
    const auto manifest = Json::parse(input);
    Require(manifest.at("schema") == "xefg-pq-reverse-z-v1" && manifest.at("width") == width
        && manifest.at("height") == height, "replay layout");
    frequency = manifest.at("qpc_hz").get<uint64_t>();
    frames = manifest.at("frames");
    Require(frequency != 0 && frames.is_array() && frames.size() >= 3 && frames.size() <= 64, "replay length");
    count = (static_cast<UINT>(frames.size()) - 1) / spacing + 1;
    for (size_t i = 1; i < frames.size(); ++i) {
      Require(frames[i].at("frame").get<uint64_t>() == frames[i-1].at("frame").get<uint64_t>() + 1
          && frames[i].at("qpc").get<uint64_t>() > frames[i-1].at("qpc").get<uint64_t>(), "replay discontinuity");
    }
    const std::array<std::string, 3> names{"source.r10", arm + ".rg16", "depth.f32"};
    for (size_t i = 0; i < names.size(); ++i) {
      const auto path = root / names[i];
      const auto size = uint64_t{width} * height * 4 * (i == 1 ? count : frames.size());
      Require(std::filesystem::file_size(path) == size, "replay plane length");
      planes[i].open(path, std::ios::binary);
      Require(planes[i].good(), "open replay plane");
    }
  }

  void Upload(ID3D12Device* device, ID3D12GraphicsCommandList* commands, ID3D12Resource* target,
              size_t image, size_t part) {
    const auto desc = target->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    auto& upload = uploads.emplace_back();
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ,
                                          nullptr, IID_PPV_ARGS(&upload)), "replay upload");
    void* data = nullptr;
    constexpr D3D12_RANGE no_read{};
    Check(upload->Map(0, &no_read, &data), "map replay input");
    auto& file = planes[part];
    const auto row_bytes = static_cast<std::streamsize>(desc.Width * 4);
    file.seekg(static_cast<std::streamoff>(image * (part == 1 ? 1 : spacing) * desc.Height * desc.Width * 4));
    for (UINT y = 0; y < desc.Height; ++y) {
      file.read(static_cast<char*>(data) + y * footprint.Footprint.RowPitch, row_bytes);
    }
    upload->Unmap(0, nullptr);
    Require(file.good(), "read replay plane");
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = upload.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = target,
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    sdk::Transition(commands, target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  }

  void Constants(UINT image, xefg_swapchain_frame_constant_data_t& constants) const {
    const auto index = image * spacing;
    const auto& sample = frames.at(index);
    const auto matrix = [&](const char* key, float* destination) {
      const auto& values = sample.at(key);
      Require(values.is_array() && values.size() == 16, "replay matrix");
      for (size_t k = 0; k < 16; ++k) destination[k] = values.at(k).get<float>();
    };
    matrix("view", constants.viewMatrix);
    matrix("projection", constants.projectionMatrix);
    constants.jitterOffsetX = sample.at("jitter").at(0).get<float>();
    constants.jitterOffsetY = sample.at("jitter").at(1).get<float>();
    Require(std::abs(constants.jitterOffsetX) <= .5f && std::abs(constants.jitterOffsetY) <= .5f, "replay jitter");
    constants.frameRenderTime = 0.f;
    if (image != 0) {
      const auto ticks = sample.at("qpc").get<uint64_t>() - frames.at(index - spacing).at("qpc").get<uint64_t>();
      constants.frameRenderTime = static_cast<float>(1000.0 * ticks / frequency);
    }
  }

  void Save(Capture& original, Capture& capture, const std::vector<BaseProbe>& bases, Json& report) {
    Require(bases.size() == count && capture.accepted == capture.count, "missing replay callback");
    report.erase("warmup");
    report.erase("samples");
    report["variant"] = arm;
    report["spacing"] = spacing;
    report["qpc_hz"] = frequency;
    report["reverse_z"] = true;
    report["sources"] = count;
    void* raw = nullptr;
    Check(capture.data->Map(0, nullptr, &raw), "map replay receiver");
    report["base_comparison"] = CompareBases(original, capture, raw, bases);
    std::ofstream pixels(arm + ".r10", std::ios::binary);
    const auto& layout = capture.footprint.Footprint;
    for (UINT i = 1; i < count; ++i) {
      const auto right = i * spacing;
      const auto left = right - spacing;
      const auto callback = bases[i].callback - 1;
      Require(bases[i].sdk_outputs == 2 && callback == bases[i-1].callback + 1, "replay callback order");
      const auto* data = static_cast<const char*>(raw) + callback * capture.stride;
      for (UINT y = 0; y < layout.Height; ++y) pixels.write(data + y * layout.RowPitch, layout.Width * 4);
      report["generated"].push_back({{"left", left}, {"right", right}, {"phase", 0.5},
          {"left_frame", frames.at(left).at("frame")}, {"right_frame", frames.at(right).at("frame")},
          {"left_qpc", frames.at(left).at("qpc")}, {"right_qpc", frames.at(right).at("qpc")},
          {"receiver_sequence", callback + 1}, {"present_id", i + 1}});
    }
    constexpr D3D12_RANGE no_write{};
    capture.data->Unmap(0, &no_write);
    pixels.close();
    Require(pixels.good(), "save replay output");
    std::ofstream result(arm + ".json");
    result << report.dump(2) << '\n';
    result.close();
    Require(result.good(), "save replay report");
  }
};

// The real XeFG producer may present on its own thread and queue. Copy the
// current image on that queue before returning the back buffer to DXGI.
class ObservedChain final : public IDXGISwapChain4 {
 public:
  std::atomic_ulong references{1};
  ComPtr<IDXGISwapChain4> original;
  std::shared_ptr<Capture> capture;
  std::unique_ptr<output::StagedOutput> offscreen;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIDeviceSubObject)
        || iid == __uuidof(IDXGISwapChain) || iid == __uuidof(IDXGISwapChain1) || iid == __uuidof(IDXGISwapChain2)
        || iid == __uuidof(IDXGISwapChain3) || iid == __uuidof(IDXGISwapChain4)) {
      *value = static_cast<IDXGISwapChain4*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) delete this;
    return remaining;
  }

  HRESULT Submit(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, bool present1) noexcept {
    auto& evidence = *capture;
    const bool test = (flags & DXGI_PRESENT_TEST) != 0;
    const auto index = evidence.accepted.load();
    if (!test && (index < evidence.count || index >= evidence.tail_start)) {
      try {
        ComPtr<ID3D12Resource> image;
        Check(GetBuffer(GetCurrentBackBufferIndex(), IID_PPV_ARGS(&image)), "capture image");
        // The SDK may present I and B or only B. Preserve each callback
        // until its matching Present receipt identifies the final one.
        const auto slot = (index < evidence.count ? index : evidence.count + index - evidence.tail_start);
        evidence.Copy(image.Get(), slot);
        evidence.display.Submit();
      } catch (...) {
        evidence.error = E_FAIL;
        return E_FAIL;
      }
    }
    if (offscreen != nullptr) {
      if (!test) {
        // Both the SDK and our readbacks submit to the receiver queue.
        // No display consumer or cross-queue reader can hold an old slot.
        offscreen->AdvanceRetainedBase();
        ++evidence.accepted;
      }
      return S_OK;
    }
    const auto result = (present1 ? original->Present1(sync, flags, parameters) : original->Present(sync, flags));
    if (!test && result == S_OK) {
      ++evidence.accepted;
    } else if (!test && result != DXGI_ERROR_WAS_STILL_DRAWING) {
      evidence.error = result;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
    return Submit(sync, flags, nullptr, false);
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    return Submit(sync, flags, parameters, true);
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    if (offscreen != nullptr) return offscreen->GetBuffer(index, iid, value);
    return original->GetBuffer(index, iid, value);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return original->SetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override { return original->SetPrivateDataInterface(name, value); }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override { return original->GetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return original->GetParent(iid, value); }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return original->GetDevice(iid, value); }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override { return original->SetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override { return original->GetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* value) override { return original->GetDesc(value); }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override { return original->ResizeBuffers(count, width, height, format, flags); }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* value) override { return original->ResizeTarget(value); }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override { return original->GetContainingOutput(value); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* value) override { return original->GetFrameStatistics(value); }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override {
    if (offscreen == nullptr) return original->GetLastPresentCount(value);
    if (value == nullptr) return E_POINTER;
    *value = capture->accepted;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* value) override { return original->GetDesc1(value); }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) override { return original->GetFullscreenDesc(value); }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* value) override { return original->GetHwnd(value); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return original->GetCoreWindow(iid, value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return original->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** value) override { return original->GetRestrictToOutput(value); }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* value) override { return original->SetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* value) override { return original->GetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION value) override { return original->SetRotation(value); }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* value) override { return original->GetRotation(value); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override { return original->SetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return original->GetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override {
    return (offscreen != nullptr ? offscreen->SetMaximumLatency(value) : original->SetMaximumFrameLatency(value));
  }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override {
    return (offscreen != nullptr ? offscreen->GetMaximumLatency(value) : original->GetMaximumFrameLatency(value));
  }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    return (offscreen != nullptr ? offscreen->DuplicateCapacity() : original->GetFrameLatencyWaitableObject());
  }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* value) override { return original->SetMatrixTransform(value); }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* value) override { return original->GetMatrixTransform(value); }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override {
    return (offscreen != nullptr ? offscreen->Current() : original->GetCurrentBackBufferIndex());
  }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override { return original->CheckColorSpaceSupport(space, flags); }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override { return original->SetColorSpace1(space); }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags, const UINT* nodes, IUnknown* const* queues) override { return original->ResizeBuffers1(count, width, height, format, flags, nodes, queues); }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* value) override { return original->SetHDRMetaData(type, size, value); }
};
}  // namespace

int wmain(int argc, wchar_t** argv) try {
  Require(argc == 10 || argc == 12, "arguments: IntelBin multiplier width height warmup samples baseline|fatbin receiver sourceFps [replay arm]");
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  const std::filesystem::path intel = argv[1];
  const auto multiplier = static_cast<UINT>(std::stoul(argv[2]));
  const auto width = static_cast<UINT>(std::stoul(argv[3]));
  const auto height = static_cast<UINT>(std::stoul(argv[4]));
  const auto warmup = static_cast<UINT>(std::stoul(argv[5]));
  const auto samples = static_cast<UINT>(std::stoul(argv[6]));
  const bool replay = argc == 12;
  // Only the synthetic strips depend on a 640x360 canvas. Keep native replay crops on the motion worker's grid.
  Require(multiplier >= 2 && multiplier <= sdk::MAX_OUTPUT_INTERPOLATIONS + 1
      && width >= (replay ? 64u : 640u) && width <= 3840 && height >= (replay ? 64u : 360u) && height <= 2160
      && warmup >= 1 && warmup <= 100 && samples >= 2 && samples <= 512, "fixture bounds");
  const bool tensor = std::wstring_view(argv[7]) != L"baseline";
  const std::wstring_view receiver_mode = argv[8];
  const bool real_present = receiver_mode == L"dxgi";
  const auto source_fps = static_cast<UINT>(std::stoul(argv[9]));
  Require(source_fps == 0 || (source_fps >= 10 && source_fps <= 240), "source fps");
  Require(real_present || receiver_mode == L"offscreen", "receiver mode");
  RecordedSequence recorded;
  if (replay) {
    Require(multiplier == 2 && !tensor && !real_present && source_fps == 0, "replay needs baseline 2x offscreen");
    recorded.Open(argv[10], std::filesystem::path(argv[11]).string(), width, height);
  }
  const auto mode = (tensor ? "tensor" : "baseline");
  const std::string name = std::to_string(multiplier) + "x-" + mode;
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("NATIVE_GPU %s %ux%u R10G10B10A2 PQ, %s, no UI\n", name.c_str(), width, height,
              replay ? recorded.arm.c_str() : "layered motion");

  ComPtr<IDXGIFactory4> factory;
  Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "DXGI");
  ComPtr<IDXGIAdapter1> adapter;
  DXGI_ADAPTER_DESC1 gpu{};
  for (UINT index = 0; ; ++index) {
    Check(factory->EnumAdapters1(index, &adapter), "NVIDIA adapter");
    Check(adapter->GetDesc1(&gpu), "adapter identity");
    if (gpu.VendorId == 0x10de && (gpu.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) break;
  }
  LARGE_INTEGER driver{};
  const bool driver_known = SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver));
  std::printf("gpu=%ls luid=%08lx:%08lx driver_umd=%lld\n", gpu.Description,
              static_cast<unsigned long>(gpu.AdapterLuid.HighPart), gpu.AdapterLuid.LowPart, driver.QuadPart);
  Json report{{"mode", mode}, {"multiplier", multiplier}, {"width", width}, {"height", height},
              {"input_api", "D3D12"}, {"receiver", real_present ? "DXGI" : "offscreen"},
              {"device", gpu.DeviceId}, {"luid_high", gpu.AdapterLuid.HighPart}, {"luid_low", gpu.AdapterLuid.LowPart},
              {"evidence", "NATIVE_GPU"}, {"warmup", warmup}, {"samples", samples}, {"source_fps", source_fps}};
  if (driver_known) report["driver_umd"] = driver.QuadPart;
  ComPtr<ID3D12Device> device;
  Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "D3D12");
  constexpr D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> queue;
  Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "direct queue");
  Recorder submission;
  submission.Initialize(device.Get(), queue.Get());

  // Same moving foreground and static background as the standalone phase
  // fixture. Precompute both directions before timing. Motion points back
  // to the preceding source. Forward depth puts the strip at 0.25.
  constexpr std::array positions{0, 1, 2, 3, 4, 3, 2, 1};
  constexpr std::array formats{FORMAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_FLOAT};
  const UINT observed_sources = (replay ? recorded.count : CAPTURE_SOURCES);
  const UINT inputs = (replay ? observed_sources : CAPTURE_SOURCES + warmup);
  const UINT measured_end = (replay ? inputs : inputs + samples);
  const UINT extra_sources = (!replay && multiplier == 2 ? static_cast<UINT>(BASE_CASES.size()) : 0u);
  const UINT source_count = measured_end + extra_sources;
  std::vector<std::array<ComPtr<ID3D12Resource>, formats.size()>> scene(replay ? recorded.count : positions.size());
  constexpr D3D12_DESCRIPTOR_HEAP_DESC descriptors{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
      .NumDescriptors = static_cast<UINT>(positions.size() * formats.size())};
  ComPtr<ID3D12DescriptorHeap> views;
  D3D12_CPU_DESCRIPTOR_HANDLE handle{};
  Check(device->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&views)), "RTV heap");
  handle = views->GetCPUDescriptorHandleForHeapStart();
  const auto step = 48L;
  const auto origin = static_cast<LONG>(width / 4);
  for (size_t image = 0; image < scene.size(); ++image) {
    const auto center = origin + step * positions[image % positions.size()];
    const D3D12_RECT strip{center - 44, 80, center + 44, static_cast<LONG>(height) - 80};
    const auto dx = (image > 0 && image <= 4 ? -step : step);
    constexpr float background[][4]{{0.1f, 128.f / 1023.f, 0.2f, 1.f}, {0.f}, {0.75f}};
    const float strip_values[][4]{{0.3f, 768.f / 1023.f, 0.1f, 1.f}, {static_cast<float>(dx)}, {0.25f}};
    for (size_t part = 0; part < formats.size(); ++part) {
      auto& texture = scene[image][part];
      constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width, .Height = height,
          .DepthOrArraySize = 1, .MipLevels = 1, .Format = formats[part], .SampleDesc = {1, 0},
          .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
      const auto state = (replay ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_RENDER_TARGET);
      Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                            nullptr, IID_PPV_ARGS(&texture)), "scene texture");
      if (replay) {
        recorded.Upload(device.Get(), submission.commands.Get(), texture.Get(), image, part);
        continue;
      }
      device->CreateRenderTargetView(texture.Get(), nullptr, handle);
      const auto clear = [&](const float* values, const D3D12_RECT* rect) {
        submission.commands->ClearRenderTargetView(handle, values, rect ? 1 : 0, rect);
      };
      clear(background[part], nullptr);
      if (part == 0) {
        // Different frequencies and chroma on either side of the occlusion
        // boundary exercise more than a single foreground silhouette.
        constexpr float lines[]{0.48f, 0.22f, 0.37f, 1.f};
        for (LONG x = 6; x < static_cast<LONG>(width) - 7; x += 29) {
          const D3D12_RECT line{x, 0, x + 7, static_cast<LONG>(height)};
          clear(lines, &line);
        }
      }
      clear(strip_values[part], &strip);
      if (part == 0) {
        constexpr float detail[]{0.1f, 0.64f, 0.75f, 1.f};
        for (LONG y = strip.top; y < strip.bottom - 5; y += 17) {
          const D3D12_RECT line{strip.left, y, strip.right, y + 5};
          clear(detail, &line);
        }
      }
      sdk::Transition(submission.commands.Get(), texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
      handle.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    }
  }
  submission.Submit();
  submission.Drain();
  recorded.uploads.clear();

  const auto destroy = [](HWND window) { DestroyWindow(window); };
  std::unique_ptr<HWND__, decltype(destroy)> hwnd(CreateWindowExW(WS_EX_NOACTIVATE,
      L"STATIC", L"XeFG native test", WS_POPUP, 0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr), destroy);
  Require(hwnd != nullptr && !IsWindowVisible(hwnd.get()), "create window");
  const auto pump = [&] {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    Require(IsWindow(hwnd.get()), "fixture window lost");
  };
  pump();
  // The callback signature has no context. The fixture process owns exactly
  // one output and retires it before dropping this run's evidence.
  const auto capture = std::make_shared<Capture>();
  static const std::weak_ptr<Capture> receiver = capture;
  capture->real_present = real_present;
  const auto color = scene[0][0]->GetDesc();
  device->GetCopyableFootprints(&color, 0, 1, 0, &capture->footprint, nullptr, nullptr, &capture->stride);
  capture->stride = (capture->stride + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1)
      & ~(UINT64{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT} - 1);
  capture->count = 1 + (observed_sources - 1) * multiplier;
  capture->tail_start = 1 + (measured_end - 1) * multiplier;
  capture->slots = capture->count + extra_sources * multiplier;
  capture->data = Readback(device.Get(), capture->stride * capture->slots);
  // Keep raw source reads on the queue that consumes the application color.
  // This is independent of the SDK callback and of the Tensor A/B reference.
  Capture original;
  original.display.Initialize(device.Get(), queue.Get());
  original.footprint = capture->footprint;
  original.stride = capture->stride;
  original.slots = observed_sources + extra_sources;
  original.data = Readback(device.Get(), original.stride * original.slots);
  ComPtr<IDXGIFactory2> observed;
  observed.Attach(new output::Factory(hwnd.get(), factory.Get(), nullptr, device.Get(),
    +[](IDXGIFactory2* native, IUnknown* identity, HWND target, const DXGI_SWAP_CHAIN_DESC1* desc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* restriction, IDXGISwapChain1** chain) noexcept {
      try {
        const auto evidence = receiver.lock();
        if (!evidence) return E_FAIL;
        ComPtr<IDXGISwapChain1> dxgi;
        Check(native->CreateSwapChainForHwnd(identity, target, desc, fullscreen, restriction, &dxgi), "DXGI receiver");
        ComPtr<ID3D12CommandQueue> display;
        ComPtr<ID3D12Device> gpu;
        Check(identity->QueryInterface(IID_PPV_ARGS(&display)), "output queue");
        Check(display->GetDevice(IID_PPV_ARGS(&gpu)), "output device");
        evidence->display.Initialize(gpu.Get(), display.Get());
        auto wrapper = std::make_unique<ObservedChain>();
        Check(dxgi.As(&wrapper->original), "output interface");
        wrapper->capture = evidence;
        if (!evidence->real_present) {
          wrapper->offscreen = std::make_unique<output::StagedOutput>();
          Check(wrapper->offscreen->Initialize(display.Get(), display.Get(), wrapper->original.Get(), desc->BufferCount),
                "offscreen receiver");
        }
        *chain = wrapper.release();
        return S_OK;
      } catch (const std::exception& e) {
        std::fprintf(stderr, "output: %s\n", e.what());
        return E_FAIL;
      }
    }, nullptr, {}));
  const sdk::RuntimePaths paths{.frame_generation = intel / L"libxess_fg.dll", .low_latency = intel / L"libxell.dll",
      .admit = +[](const wchar_t*, const wchar_t*, HMODULE fg, HMODULE ll, void*) noexcept {
        return GetModuleHandleW(L"libxess_fg.dll") == fg && GetModuleHandleW(L"libxell.dll") == ll;
      }, .tensor_fatbin = (tensor ? std::filesystem::path(argv[7]) : std::filesystem::path{})};
  std::ifstream shader_file("depth.cso", std::ios::binary | std::ios::ate);
  Require(shader_file && shader_file.tellg() > 0, "depth shader");
  std::vector<std::byte> shader(static_cast<size_t>(shader_file.tellg()));
  Require(static_cast<bool>(shader_file.seekg(0).read(reinterpret_cast<char*>(shader.data()), shader.size())), "shader read");
  shader_file.close();
  auto runtime = sdk::Runtime::Load(paths, sdk::compatibility::CapacityFor(multiplier - 1));
  Require(runtime != nullptr && (multiplier == 2 || runtime->SupportsStagedMultiframe(multiplier - 1)), "XeFG runtime");
  sdk::Window window;
  sdk::InitializationCapacity capacity;
  const auto initialized = window.Initialize({
      .runtime = runtime, .queue = queue.Get(), .factory = observed.Get(), .window = hwnd.get(),
      .description = {.Width = width, .Height = height, .Format = FORMAT, .SampleDesc = {1, 0},
                      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
                      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
                      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT},
      .color_space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, .maximum_interpolations = multiplier - 1,
      .inverted_depth = replay, .ui_mode = XEFG_SWAPCHAIN_UI_MODE_NONE,
      .settings = {.interpolations = multiplier - 1, .pacing_mode = sdk::PacingMode::INTEL_SDK},
      .device_depth_shader = shader, .tensor_acceleration = tensor}, &capacity);
  std::printf("initialize=%d image=%s applied=%u\n", initialized, sdk::compatibility::StateName(capacity.image_state).data(),
              capacity.applied_interpolations.value_or(0));
  Require(initialized >= 0 && capture->display.queue && capacity.applied_interpolations == multiplier - 1, "initialize");
  report["image"] = sdk::compatibility::StateName(capacity.image_state);
  report["submitted_max"] = capacity.submitted_max.value_or(0);
  report["initialized_max"] = capacity.initialized_max.value_or(0);
  report["applied_interpolations"] = *capacity.applied_interpolations;

  UINT64 frequency = 0;
  Check(queue->GetTimestampFrequency(&frequency), "timestamp frequency");
  Require(frequency > 0, "timestamp support");
  ComPtr<ID3D12QueryHeap> queries;
  const D3D12_QUERY_HEAP_DESC timestamp_desc{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = samples * 2};
  Check(device->CreateQueryHeap(&timestamp_desc, IID_PPV_ARGS(&queries)), "timestamp heap");
  auto timings = Readback(device.Get(), sizeof(UINT64) * samples * 2);
  Clock::time_point begin;
  sdk::tensor::Statistics warmed, stats;
  double seconds = 0;
  UINT expected = 0;
  std::vector<BaseProbe> bases;
  bases.reserve(original.slots);
  const auto retire = [&] {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (capture->accepted.load() < expected
           && capture->error == S_OK && Clock::now() < deadline) {
      pump();
      Sleep(1);
    }
    if (capture->error != S_OK || capture->accepted != expected) {
      std::fprintf(stderr, "output hr=0x%08lx expected=%u accepted=%u\n", capture->error.load(), expected, capture->accepted.load());
      throw std::runtime_error("output count");
    }
    capture->display.Drain();
    submission.Drain();
  };
  const auto source_period = std::chrono::nanoseconds(source_fps == 0 ? 0 : 1'000'000'000u / source_fps);
  auto next_source = Clock::now();
  // Exercise a discontinuity, a real SDK reset and an explicit base-only
  // submission after all timing and launch counters have been frozen.
  const UINT changed = (positions[(measured_end - 1) % positions.size()] < 2 ? 4 : 0);
  const std::array probe_images{changed, (changed == 4 ? 5u : 1u), 2u};
  for (UINT index = 0; index < source_count; ++index) {
    const bool tail = index >= measured_end;
    const bool timed = index >= inputs && !tail;
    const bool observe = index < observed_sources || tail;
    if (index == inputs) {
      retire();
      original.display.Drain();
      warmed = window.TensorStatistics();
      begin = Clock::now();
      next_source = begin;
    }
    if (source_fps != 0) {
      // Simulate game work before the next source. A late frame does not
      // accumulate debt that could cause an artificial burst of sources.
      next_source = std::max(Clock::now(), next_source + source_period);
      std::this_thread::sleep_until(next_source);
      pump();
    }
    const UINT image = (tail ? probe_images[index - measured_end] : index % static_cast<UINT>(scene.size()));
    Require(!replay || image == index, "replay source order");
    const auto& source = scene[image];
    if (index == measured_end) {
      // Only the 2x scene-change probe reuses this color after timing.
      // Draw all four A2 codes above the strip on its original producer.
      D3D12_CPU_DESCRIPTOR_HANDLE view12{};
      auto* commands = original.display.commands.Get();
      view12 = views->GetCPUDescriptorHandleForHeapStart();
      view12.ptr += image * formats.size() * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
      sdk::Transition(commands, source[0].Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
      for (LONG level = 0; level < 4; ++level) {
        const D3D12_RECT band{0, level * ALPHA_ROWS, static_cast<LONG>(width), (level + 1) * ALPHA_ROWS};
        const float rgba[]{0.25f, 0.2f, 0.125f, static_cast<float>(level) / 3.f};
        commands->ClearRenderTargetView(view12, rgba, 1, &band);
      }
      sdk::Transition(commands, source[0].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
      original.display.Submit();
    }
    sdk::Frame frame{.base = {.texture = source[0].Get()}, .motion = {.texture = source[1].Get()},
        .depth = {.texture = source[2].Get()}, .source_epoch = 1, .source_sequence = index + 1,
        .color_version = index + 1, .present_id = index + 1, .camera_valid = true};
    if (replay) {
      recorded.Constants(index, frame.constants);
    } else {
      std::ranges::copy(VirtualCamera::VIEW, frame.constants.viewMatrix);
      std::ranges::copy(VirtualCamera::VIEW, frame.constants.projectionMatrix);
      frame.constants.frameRenderTime = (source_fps != 0 ? 1000.f / source_fps : 33.33f);
    }
    frame.constants.motionVectorScaleX = frame.constants.motionVectorScaleY = 1.f;
    frame.constants.resetHistory = index == measured_end + 1;
    frame.enabled = index != measured_end + 2;
    const auto observe_color = [&](ID3D12Resource* color) {
      if (!observe) return;
      original.Copy(color, static_cast<UINT>(bases.size()));
      original.display.Submit();
    };
    sdk::Receipt receipt;
    const auto prepared = window.Prepare(frame, &receipt);
    if (prepared < 0 || receipt.interpolation_enabled != frame.enabled || (frame.enabled && !receipt.resources_tagged)) {
      std::fprintf(stderr, "prepare source=%u hr=0x%08lx result=%d\n", index, receipt.prepare_result, prepared);
      throw std::runtime_error("source preparation");
    }
    if (observe) observe_color(frame.base.texture);
    if (timed) {
      submission.commands->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (index - inputs) * 2);
      submission.Submit();
    }
    const auto presented = window.Present(0, 0, nullptr, &receipt);
    if (timed) {
      const auto offset = (index - inputs) * 2;
      submission.commands->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, offset + 1);
      submission.commands->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, offset, 2, timings.Get(),
                                            sizeof(UINT64) * offset);
      submission.Submit();
    }
    const auto count = receipt.sdk_present.framesPresented;
    if (index < observed_sources || presented != S_OK || count != multiplier) {
      std::printf("source=%u hr=0x%08lx generation=%d reset=%d enabled=%d frames=%u accepted=%u\n", index, presented,
          receipt.sdk_present.frameGenResult, receipt.reset_history, receipt.sdk_present.isFrameGenEnabled, count,
          capture->accepted.load());
    }
    Require(presented == S_OK && SUCCEEDED(receipt.completion_result) && receipt.present_status_valid, "XeFG submission");
    if (!tail) {
      Require((index == 0 && count == 1 && receipt.reset_history)
          || (index > 0 && count == multiplier && receipt.GeneratedOutputWasQueued()), "incomplete XeFG group");
    } else {
      Require((count == 1 || (count == multiplier && receipt.GeneratedOutputWasQueued()))
          && (!frame.constants.resetHistory || receipt.reset_history)
          && (frame.enabled || count == 1), "invalid base probe group");
    }
    if (observe) {
      Require(receipt.source_sequence == index + 1 && receipt.color_version == index + 1
          && receipt.source_epoch == 1 && receipt.present_id == index + 1, "base source identity");
      const UINT last_callback = expected + count - 1;
      const UINT slot = (tail ? capture->count + last_callback - capture->tail_start : index * multiplier);
      Require(slot < capture->slots, "base callback slot");
      bases.push_back({(tail ? BASE_CASES[index - measured_end] : index == 0 ? "seed" : "steady"),
                       index, image, last_callback, slot, count, frame.enabled, receipt.sdk_present.isFrameGenEnabled != 0,
                       receipt.reset_history, receipt.sdk_present.frameGenResult});
    }
    expected += count;
    if (index + 1 == measured_end) {
      retire();
      if (!replay) seconds = std::chrono::duration<double>(Clock::now() - begin).count();
      stats = window.TensorStatistics();
      report["accepted"] = capture->accepted.load();
    }
  }
  if (extra_sources != 0 || replay) {
    if (!replay) retire();
    original.display.Drain();
  }
  Require(bases.size() == original.slots, "missing base comparison");
  Check(device->GetDeviceRemovedReason(), "device retirement");
  if (replay) {
    Require(window.Close() >= 0, "XeFG replay shutdown");
    runtime.reset();
    Require(!sdk::compatibility::HasUnrestoredImage(), "runtime retirement");
    recorded.Save(original, *capture, bases, report);
    return 0;
  }
  report["sources_per_second"] = samples / seconds;
  report["timestamp_frequency"] = frequency;
  // The pinned 3.0.2 graph reuses several kernels. The launch count per
  // interpolation is higher than the number of unique shader identities.
  constexpr uint64_t LOCKED_LAUNCHES_PER_IMAGE = 21;
  const auto per_source = (tensor ? LOCKED_LAUNCHES_PER_IMAGE * (multiplier - 1) : 0);
  const auto expected_timed = per_source * samples;
  const auto expected_total = per_source * (inputs + samples - 1);
  report["tensor"] = {{"status", stats.status}, {"driver_result", stats.driver_result}, {"pipelines", stats.pipelines},
      {"matched", stats.matched}, {"dispatches", stats.dispatches}, {"launches", stats.launches},
      {"submitted_launches", stats.submitted_launches}, {"timed_submitted_launches", stats.submitted_launches - warmed.submitted_launches},
      {"expected_launches", expected_total}, {"expected_timed_launches", expected_timed},
      {"timed_launches", stats.launches - warmed.launches}, {"fallbacks", stats.fallbacks}};
  std::printf("tensor=%s driver=%d pipelines=%llu matched=%llu dispatches=%llu launches=%llu timed=%llu fallbacks=%llu\n",
      stats.status, stats.driver_result, stats.pipelines, stats.matched, stats.dispatches, stats.launches,
      stats.launches - warmed.launches, stats.fallbacks);

  void* raw = nullptr;
  Check(timings->Map(0, nullptr, &raw), "map timestamps");
  const auto* ticks = static_cast<const UINT64*>(raw);
  std::vector<double> gpu_ms;
  for (UINT i = 0; i < samples; ++i) {
    Require(ticks[2 * i + 1] > ticks[2 * i], "invalid GPU interval");
    gpu_ms.push_back((ticks[2 * i + 1] - ticks[2 * i]) * 1000.0 / frequency);
  }
  constexpr D3D12_RANGE no_write{};
  timings->Unmap(0, &no_write);
  report["present_queue_ms"] = gpu_ms;
  std::ranges::sort(gpu_ms);
  report["present_queue_p50_ms"] = gpu_ms[(samples - 1) / 2];
  report["present_queue_p95_ms"] = gpu_ms[(samples * 95 - 1) / 100];
  std::printf("sources/s=%.2f present_queue_p50_ms=%.4f p95_ms=%.4f\n",
              samples / seconds, gpu_ms[(samples - 1) / 2], gpu_ms[(samples * 95 - 1) / 100]);
  Require(window.Close() >= 0, "XeFG shutdown");
  runtime.reset();
  Require(!sdk::compatibility::HasUnrestoredImage(), "runtime retirement");
  const auto baseline_path = std::to_string(multiplier) + "x.r10";
  std::ifstream reference;
  std::ofstream baseline;
  if (tensor) {
    reference.open(baseline_path, std::ios::binary);
    Require(reference.good(), "open baseline");
  } else {
    baseline.open(baseline_path, std::ios::binary);
    Require(baseline.good(), "create baseline");
  }
  Check(capture->data->Map(0, nullptr, &raw), "map readback");
  report["base_comparison"] = CompareBases(original, *capture, raw, bases);
  std::vector<uint32_t> ref(width);
  double last_center = -1;
  uint64_t different_pixels = 0;
  bool ordered = true;
  for (UINT i = 0; i < capture->count; ++i) {
    const auto* bytes = static_cast<const std::byte*>(raw) + i * capture->stride;
    const auto source = (i + multiplier - 1) / multiplier;
    const auto phase = i % multiplier;
    const double target = origin + step * static_cast<double>(i) / multiplier;
    uint64_t hits = 0, sum_x = 0, different = 0, absolute = 0, square = 0, alpha = 0;
    UINT maximum = 0;
    for (UINT y = 0; y < height; ++y) {
      const auto* row = reinterpret_cast<const uint32_t*>(bytes + y * capture->footprint.Footprint.RowPitch);
      if (tensor) {
        Require(static_cast<bool>(reference.read(reinterpret_cast<char*>(ref.data()), width * sizeof(uint32_t))),
                "read baseline");
      } else {
        Require(static_cast<bool>(baseline.write(reinterpret_cast<const char*>(row), width * sizeof(uint32_t))),
                "write baseline");
      }
      for (UINT x = 0; x < width; ++x) {
        if (((row[x] >> 10) & 1023u) > 448) {
          ++hits;
          sum_x += x;
        }
        if (!tensor || row[x] == ref[x]) continue;
        ++different;
        if ((row[x] >> 30) != (ref[x] >> 30)) ++alpha;
        for (const auto shift : {0, 10, 20}) {
          const auto delta = static_cast<UINT>(std::abs(static_cast<int>((row[x] >> shift) & 1023u)
                                                       - static_cast<int>((ref[x] >> shift) & 1023u)));
          maximum = std::max(maximum, delta);
          absolute += delta;
          square += delta * delta;
        }
      }
    }
    const double center = (hits > 0 ? static_cast<double>(sum_x) / hits + 0.5 : -1.0);
    const double components = width * height * 3.0;
    Json pixel{{"source", source}, {"phase", phase}, {"center", center}, {"expected", target}, {"foreground_pixels", hits}};
    if (tensor) {
      different_pixels += different;
      pixel.update(Json{{"different_pixels", different}, {"alpha_differences", alpha}, {"max_rgb10", maximum},
                        {"mae_rgb10", absolute / components}, {"rmse_rgb10", std::sqrt(square / components)}});
    }
    report["frames"].push_back(pixel);
    std::printf("source=%u phase=%u x=%.2f target=%.2f pixels=%llu", source, phase, center, target, hits);
    if (tensor) {
      std::printf(" delta=%llu max=%u rmse=%.6f", different, maximum, std::sqrt(square / components));
    }
    std::putchar('\n');
    // A moving silhouette must be closer to its own phase than either
    // neighbour. A source must land at its original pixel position.
    const double radius = (phase == 0 ? 0.5 : 0.5 * step / multiplier);
    ordered &= center > last_center && std::abs(center - target) < radius;
    last_center = center;
  }
  capture->data->Unmap(0, &no_write);
  report["ordered"] = ordered;
  if (tensor) {
    report["different_pixels"] = different_pixels;
    Require(reference.peek() == std::char_traits<char>::eof(), "unexpected baseline length");
  } else {
    baseline.close();
    Require(baseline.good(), "save baseline");
  }
  std::ofstream result(name + ".json");
  result << report.dump(2) << '\n';
  result.close();
  Require(result.good(), "save report");
  Require(ordered, "missing foreground, duplicate or incorrect phase");
  Require((!tensor || stats.matched >= LOCKED_LAUNCHES_PER_IMAGE) && stats.fallbacks == 0
      && stats.launches == expected_total && stats.launches - warmed.launches == expected_timed
      && stats.submitted_launches == expected_total && stats.submitted_launches - warmed.submitted_launches == expected_timed,
      "Tensor coverage or fallback mismatch");
  Require(different_pixels == 0, "output differs from the locked XeFG reference");
  return 0;
} catch (const std::exception& e) {
  std::fprintf(stderr, "FAIL: %s\n", e.what());
  return 1;
}
