/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <share.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>

#include "source_directx.hpp"
#include "source_frame.hpp"
#include "source_gl.hpp"
#include "source_gl_display.hpp"
#include "source_vulkan.hpp"

namespace {

using namespace nr::test::source;

struct PresentedFrame {
  int64_t presenting;
  int64_t done;
  HRESULT result;
  bool rebuilt;
};

template <class Recover>
PresentedFrame RenderFrame(Renderer& renderer, const Pattern& pattern, uint32_t stamp, bool still, Recover recover) {
  bool rebuilt = false;
  for (;;) {
    try {
      renderer.Draw(pattern, stamp, still);
      const auto presenting = Qpc();
      const HRESULT result = renderer.Present();
      return {presenting, Qpc(), result, rebuilt};
    } catch (const VulkanSurfaceChange& change) {
      // A failed acquire or Present doesn't advance the source stamp, CSV
      // index or metadata schedule. Recovery owns the bounded retry budget.
      recover(change);
      rebuilt = true;
    }
  }
}

VulkanFullscreenRequest ParseVulkanFullscreen(std::wstring_view name) {
  using Fse = VulkanFullscreenRequest;
  if (name == L"none") return Fse::NONE;
  if (name == L"default") return Fse::DEFAULT;
  if (name == L"allowed") return Fse::ALLOWED;
  if (name == L"disallowed") return Fse::DISALLOWED;
  if (name == L"application") return Fse::APPLICATION;
  throw std::runtime_error("--vk-fse none|default|allowed|disallowed|application required");
}

// One owner thread, one source HWND. Supersede queued sizes, and take the
// request before ResizeBuffers so a reentrant WM_SIZE survives until next frame.
struct ClientResize {
  struct Request {
    Size size{};
    uint32_t sequence = 0;
    int64_t received = 0;
  };

  HWND owner = nullptr;
  uint32_t notices = 0;
  uint32_t changes = 0;
  Request pending{};

  void Record(HWND hwnd, WPARAM state, LPARAM packed) {
    if (owner != hwnd) return;
    const Size size{LOWORD(packed), HIWORD(packed)};
    if (state == SIZE_MINIMIZED || !size.width || !size.height) {
      pending = {};
      return;
    }
    pending = {size, ++notices, Qpc()};
  }

  Request Take(Size current) {
    const auto request = pending;
    pending = {};
    if (request.size.width == current.width && request.size.height == current.height) return {};
    return request;
  }
};

// Only the window owner writes this receipt. No rendering or logging inside
// WM_SIZE: a host can change the window again while handling SwapBuffers.
struct WindowSample {
  ClientResize follow;
  uint32_t notices = 0;
  uint32_t activated = 0, deactivated = 0, display_changes = 0;
  int64_t activation_qpc = 0;
  uint32_t reason = 0;
  Size message{};
  RECT client{};
  bool valid = false;
  int64_t received = 0;
  int64_t settle_at = 0;
  int64_t presenting = 0;
  int64_t returned = 0;
  uint32_t frame = 0;

  void Resize(HWND hwnd, WPARAM state, LPARAM packed) {
    if (follow.owner) {
      follow.Record(hwnd, state, packed);
      return;
    }
    ++notices;
    received = Qpc();
    reason = static_cast<uint32_t>(state);
    message = {LOWORD(packed), HIWORD(packed)};
    valid = GetClientRect(hwnd, &client) != FALSE;
    settle_at = 0;
  }

  bool Presented(uint32_t index, int64_t start, int64_t done, int64_t frequency) {
    frame = index;
    presenting = start;
    returned = done;
    if (!settle_at) settle_at = done + frequency;
    if (done < settle_at) return false;
    settle_at = INT64_MAX;
    return true;
  }

  void Print(const char* stage, HWND hwnd, bool gl, Size size, const Renderer& renderer) const {
    const auto desktop = DesktopMode::Read(hwnd);
    const auto view = WindowView::Read(hwnd);
    std::printf("{\"event\":\"window_view\",\"api\":\"%s\",\"stage\":\"%s\",\"hwnd\":%llu,"
                "\"frame\":%u,\"present_qpc\":%lld,\"return_qpc\":%lld,\"qpc\":%lld,"
                "\"width\":%u,\"height\":%u,\"wm_size_count\":%u",
                gl ? "gl" : "vk", stage, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)),
                frame, presenting, returned, Qpc(), size.width, size.height, notices);
    view.Print(desktop, size);
    if (notices) {
      std::printf(",\"wm_size_qpc\":%lld,\"wm_size_type\":%u,\"wm_size\":[%u,%u],\"wm_client_rect\":",
                  received, reason, message.width, message.height);
      if (valid) {
        std::printf("[%ld,%ld,%ld,%ld]", client.left, client.top, client.right, client.bottom);
      } else {
        std::printf("null");
      }
    }
    if (gl) {
      // GL_VIEWPORT is application state. It can remain small when the
      // WGL window grows. Only the consuming bridge knows its capture size.
      std::printf(",\"gl_draw_pixels\":[%u,%u],\"gl_viewport\":", size.width, size.height);
      GLint viewport[4]{0, 0, -1, -1};
      const auto dc = wglGetCurrentDC();
      if (dc && wglGetCurrentContext() && WindowFromDC(dc) == hwnd) glGetIntegerv(GL_VIEWPORT, viewport);
      if (viewport[2] >= 0 && viewport[3] >= 0) {
        std::printf("[%d,%d,%d,%d]", viewport[0], viewport[1], viewport[2], viewport[3]);
      } else {
        std::printf("null");
      }
    } else {
      // Vulkan::Resize requires and creates the exact selected WSI extent.
      std::printf(",\"vk_image_extent\":[%u,%u]", size.width, size.height);
    }
    renderer.PrintSync();
    std::puts("}");
    std::fflush(stdout);
  }
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_NCCREATE) {
    const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    if (creation->lpCreateParams) SetWindowLongPtrW(window, 0, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
  } else if (message == WM_SIZE) {
    auto* sample = reinterpret_cast<WindowSample*>(GetWindowLongPtrW(window, 0));
    if (sample) sample->Resize(window, wparam, lparam);
  } else if (message == WM_ACTIVATEAPP || message == WM_DISPLAYCHANGE) {
    if (auto* sample = reinterpret_cast<WindowSample*>(GetWindowLongPtrW(window, 0))) {
      if (message == WM_DISPLAYCHANGE) {
        ++sample->display_changes;
      } else {
        sample->activation_qpc = Qpc();
        ++(wparam ? sample->activated : sample->deactivated);
      }
    }
  }
  if (message == WM_CLOSE) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void CheckSignalPatterns() {
  constexpr Size SIZE{1024, 128};
  constexpr uint32_t STAMP = 0xc4a601;
  constexpr std::array<uint32_t, 11> PQ{0, 15, 64, 153, 307, 497, 520, 594, 668, 712, 769};
  constexpr std::array<uint32_t, 11> SDR{0, 11, 44, 126, 262, 359, 469, 545, 747, 898, 1023};
  const Pattern pattern;
  for (auto signal : {Signal::SDR8, Signal::SDR10, Signal::HDR10, Signal::SCRGB}) {
    SignalPattern source(signal);
    source.Resize(SIZE.width);
    const auto bytes = source.Bytes();
    const auto pitch = SIZE.width * bytes + 32;
    std::vector<uint8_t> pixels(pitch * SIZE.height, 0xdd);
    source.Draw(pattern, pixels.data(), pitch, SIZE, STAMP, false);
    if (signal == Signal::SDR8) {
      std::vector<uint8_t> expected(pixels.size(), 0xdd);
      pattern.Draw(expected.data(), pitch, SIZE, STAMP, false);
      Check(expected == pixels, "SDR8 regression");
      continue;
    }
    const bool fp16 = signal == Signal::SCRGB;
    const auto pixel = [&](uint32_t x, uint32_t y, uint32_t c = 0) {
      uint64_t raw = 0;
      std::memcpy(&raw, pixels.data() + y * pitch + x * bytes, bytes);
      if (fp16) return DirectX::PackedVector::XMConvertHalfToFloat(static_cast<uint16_t>(raw >> (c * 16)));
      return static_cast<float>((raw >> (c * 10)) & (c == 3 ? 3U : 1023U));
    };
    for (uint32_t y = 0; y < SIZE.height; ++y) {
      for (uint32_t x = SIZE.width * bytes; x < pitch; ++x) Check(pixels[y * pitch + x] == 0xdd, "padding overwritten");
      Check(pixel(0, y, 3) == (fp16 ? 1.f : 3.f), "non-opaque pattern");
    }
    for (uint32_t i = 0; i < PQ.size(); ++i) {
      const auto value = pixel((2 * i + 1) * SIZE.width / (2 * static_cast<uint32_t>(PQ.size())), 52);
      if (fp16) {
        const auto nits = SignalPattern::HDR_NITS[i];
        Check(std::abs(value * 80.0 - nits) <= std::max(.00001, nits * .0005), "scRGB patch luminance");
      } else {
        Check(value == (signal == Signal::SDR10 ? SDR[i] : PQ[i]), "R10 patch code");
      }
    }
    const auto peak = signal == Signal::SDR10 ? 1023.f : (fp16 ? 12.5f : 769.f);
    Check(pixel(0, 68) == (fp16 ? -.125f : 0.f) && pixel(1023, 68) == peak, "ramp range");
    for (uint32_t x = 1; x < SIZE.width; ++x) {
      Check(pixel(x, 68) >= pixel(x - 1, 68), "non-monotonic ramp");
      if (signal == Signal::SDR10) Check(pixel(x, 68) == x, "lost SDR10 precision");
    }
    Check(pixel(12, 12) > 0 && pixel(12, 12, 2) == 0 && pixel(1012, 12, 1) > 0
              && pixel(12, 116, 2) > 0 && pixel(1012, 116) > 0 && pixel(1012, 116, 1) > 0,
          "marker order");
    uint32_t recovered = 0;
    for (uint32_t i = 0; i < 24; ++i) {
      if (pixel(44 + 8 * i, 12) > 0) recovered |= 1U << i;
    }
    Check(recovered == STAMP, "frame stamp");
  }
  const MetadataSchedule schedule{.change = 3, .clear = 6};
  const auto first = MetadataSchedule::Payload(schedule.Stage(2));
  const auto second = MetadataSchedule::Payload(schedule.Stage(3));
  const auto clear = MetadataSchedule::Payload(schedule.Stage(6));
  Check(first.MaxMasteringLuminance == 1000 && second.MaxMasteringLuminance == 4000 && !clear.MaxMasteringLuminance
            && first.MinMasteringLuminance == 1 && second.MinMasteringLuminance == 50 && schedule.Stage(6) == MetadataStage::CLEAR,
        "HDR10 metadata boundaries");
  std::puts("CPU: SDR8 parity, SDR10 ramp, PQ codes, scRGB nits, signed values, row pitch, stamps and metadata stages passed");
}

float ParseDepthViewport(const wchar_t* value) {
  wchar_t* end = nullptr;
  const auto maximum = std::wcstod(value, &end);
  Check(end != value && !*end && maximum >= 0. && maximum <= 1., "--depth-viewport-max must be in [0, 1]");
  return static_cast<float>(maximum);
}

D3D10_FEATURE_LEVEL1 ParseDx10FeatureLevel(std::wstring_view value) {
  if (value == L"10.0") return D3D10_FEATURE_LEVEL_10_0;
  if (value == L"10.1") return D3D10_FEATURE_LEVEL_10_1;
  throw std::runtime_error("--dx10-feature-level requires 10.0 or 10.1");
}

void CheckDepthScene() {
  Dx11SceneFields::CheckShaders();
  Check(DepthScene::Compile(false, false, false, "vs_4_0", false, true)->GetBufferSize() != 0
        && Dx10DepthScene::CompileFields()->GetBufferSize() != 0, "DX10 MRT shader bytecode");
  Check(DepthScene::Compile(false, false, false, "vs_5_0", false, true)->GetBufferSize() != 0
        && Dx12DepthScene::CompileColor(Signal::SDR8, true)->GetBufferSize() != 0, "DX12 MRT shader bytecode");
  const auto level10 = ParseDx10FeatureLevel(L"10.0");
  const auto level101 = ParseDx10FeatureLevel(L"10.1");
  Check(level10 == D3D10_FEATURE_LEVEL_10_0 && level101 == D3D10_FEATURE_LEVEL_10_1
            && Dx10DepthScene::BindFlags(level10, 4) == D3D10_BIND_DEPTH_STENCIL
            && (Dx10DepthScene::BindFlags(level10, 1) & D3D10_BIND_SHADER_RESOURCE)
            && (Dx10DepthScene::BindFlags(level101, 4) & D3D10_BIND_SHADER_RESOURCE),
        "DX10.1 feature level and depth binding");
  Check(DepthScene::Compile()->GetBufferSize() != 0, "depth vertex shader bytecode");
  Check(DepthScene::Compile(true)->GetBufferSize() != 0, "partitioned depth vertex shader bytecode");
  Check(DepthScene::Compile(false, true)->GetBufferSize() != 0, "reversed depth vertex shader bytecode");
  Check(DepthScene::Compile(false, false, false, "vs_5_0")->GetBufferSize() != 0, "DX12 depth vertex shader bytecode");
  Check(DepthScene::Compile(false, false, true, "vs_5_0")->GetBufferSize() != 0, "DX12 camera vertex shader bytecode");
  for (const auto signal : {Signal::SDR8, Signal::HDR10, Signal::SCRGB}) {
    Check(Dx12DepthScene::CompileColor(signal)->GetBufferSize() != 0, "DX12 depth color shader bytecode");
  }
  constexpr DepthSchedule reversed{.enabled = true, .samples = 4, .reversed = true};
  Check(reversed.NearDepth() == 0.8 && reversed.FarDepth() == 0.2 && reversed.SampleCount() == 4
            && DepthSchedule{}.SampleCount() == 1, "DX10 MSAA and reversed depth");
  constexpr DepthSchedule split{.enabled = true, .clear_before_present = true, .viewport_set = true,
                                .viewport_max = .98f, .complementary = true};
  Check(split.FarDepth() > .995999 && split.FarDepth() < .996001, "complementary far depth");
  constexpr Size SIZE{1280, 720};
  const auto moving = DepthScene::Foreground(Signal::SDR8, SIZE, 100);
  Check(DepthScene::Compile(false, false, true)->GetBufferSize() != 0, "camera depth vertex shader bytecode");
  const auto next = DepthScene::Matrices(SIZE, Pattern::Foreground(SIZE, 101, true), false);
  for (const bool reverse_z : {false, true}) {
    const auto camera = DepthScene::Matrices(SIZE, moving, reverse_z);
    const auto z = [&](float distance) { return camera.projection[10] + camera.projection[11] / distance; };
    const auto shift = (next.view[3] - camera.view[3]) * camera.projection[0] * static_cast<float>(SIZE.width) * .5f;
    Check(camera.view[3] > 0 && std::abs(shift - 3.f) < .001f
              && std::abs(z(1.f) - (reverse_z ? .8f : .2f)) < .0001f
              && std::abs(z(3.f) - (reverse_z ? .2f : .8f)) < .0001f,
          "camera translation and device depth");
  }
  constexpr Size PAN{350, 144};
  const Pattern pattern;
  std::vector<uint32_t> a(PAN.width * PAN.height), b(a.size());
  pattern.Draw(a.data(), PAN.width * 4, PAN, 0, false, true);
  pattern.Draw(b.data(), PAN.width * 4, PAN, 1, false, true);
  const auto row = PAN.width * (PAN.height / 2);
  Check(a[row + 32] == b[row + 35] && a[row + 32] != b[row + 34]
            && std::equal(a.begin() + row + 120, a.begin() + row + 240, b.begin() + row + 121, b.begin() + row + 241),
        "camera color near and far displacement");
  pattern.Draw(a.data(), PAN.width * 4, PAN, 1, false);
  constexpr auto MARKER = PAN.width * (PAN.height - 20) + (PAN.width - 192) / 2;
  Check(std::equal(a.begin() + MARKER, a.begin() + MARKER + 192, b.begin() + MARKER, b.begin() + MARKER + 192),
        "camera frame stamp witness");
  const auto steps = DepthScene::Foreground(Signal::HDR10, SIZE, 100);
  Check(moving.left == 332 && moving.right == 545 && moving.top == 240 && moving.bottom == 480
            && !steps.left && steps.right == 1280 && steps.top == 270 && steps.bottom == 450,
        "depth rectangle alignment");
  const DepthSchedule gap{true, 60, 2};
  Check(!DepthSchedule{}.DrawAt(0) && DepthSchedule{true}.DrawAt(0) && gap.DrawAt(59)
            && !gap.DrawAt(60) && !gap.DrawAt(61) && gap.DrawAt(62), "depth gap schedule");
  Check(ParseDepthViewport(L"0") == 0.f && ParseDepthViewport(L"0.98") == .98f
            && ParseDepthViewport(L"1") == 1.f, "depth viewport range");
  for (const auto* invalid : {L"", L"-0.01", L"1.01", L"nan", L"0.98x"}) {
    try {
      ParseDepthViewport(invalid);
    } catch (const std::runtime_error&) {
      continue;
    }
    throw std::runtime_error("invalid depth viewport accepted");
  }
  for (auto action : {DepthAction::DISCARD_VIEW, DepthAction::DISCARD_RESOURCE, DepthAction::SWAP_STATE,
                      DepthAction::REWRITE}) {
    const DepthSchedule test{true, 60, 2, action, action == DepthAction::REWRITE};
    Check(test.DrawAt(60) && test.DrawAt(61) && test.ActionAt(59) == DepthAction::NONE
              && test.ActionAt(60) == action && test.ActionAt(61) == action && test.ActionAt(62) == DepthAction::NONE,
          "depth action schedule");
  }
  std::puts("CPU: DX10.1 feature levels, DX10/11 depth shaders, rectangles, viewport range, gap and actions passed");
}

void CheckVulkanSignals() {
  const VkSurfaceFormatKHR bgra{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
  const VkSurfaceFormatKHR sdr{VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
  const VkSurfaceFormatKHR pq{VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT};
  const VkSurfaceFormatKHR alternate{VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT};
  const VkSurfaceFormatKHR linear{VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT};
  const std::vector<VkSurfaceFormatKHR> offered{alternate, bgra, sdr, linear, pq};
  Check(VulkanFormat(Signal::SDR8, offered).value().format == bgra.format
            && VulkanFormat(Signal::SDR10, offered).value().colorSpace == sdr.colorSpace
            && VulkanFormat(Signal::HDR10, offered).value().format == pq.format
            && VulkanFormat(Signal::HDR10, {sdr, alternate}).value().format == alternate.format
            && VulkanFormat(Signal::SCRGB, offered).value().format == linear.format
            && !VulkanFormat(Signal::HDR10, {bgra, sdr, linear})
            && !VulkanFormat(Signal::SCRGB, {{linear.format, sdr.colorSpace}})
            && !VulkanFormat(Signal::SDR10, {pq, alternate}), "Vulkan format and color space selection");
  std::array<uint32_t, 3> pixels{0xc00003ffU, 0xbff00000U, 0x401558ffU};
  const auto original = pixels;
  SwapRedBlue10(pixels.data(), pixels.size());
  Check(pixels[0] == 0xfff00000U && pixels[1] == 0x800003ffU && pixels[2] == 0x4ff55801U, "Vulkan RGB10 packing");
  SwapRedBlue10(pixels.data(), pixels.size());
  Check(pixels == original, "Vulkan RGB10 round trip");
  const auto initial = VulkanMetadata(MetadataStage::INITIAL).value();
  const auto change = VulkanMetadata(MetadataStage::CHANGE).value();
  Check(initial.sType == VK_STRUCTURE_TYPE_HDR_METADATA_EXT && initial.pNext == nullptr
            && initial.displayPrimaryRed.x == .708f && initial.displayPrimaryRed.y == .292f
            && initial.displayPrimaryGreen.x == .17f && initial.displayPrimaryGreen.y == .797f
            && initial.displayPrimaryBlue.x == .131f && initial.displayPrimaryBlue.y == .046f
            && initial.whitePoint.x == .3127f && initial.whitePoint.y == .329f
            && initial.maxLuminance == 1000.f && initial.minLuminance == .0001f
            && change.maxLuminance == 4000.f && change.minLuminance == .005f
            && change.maxContentLightLevel == 1000.f && change.maxFrameAverageLightLevel == 400.f
            && !VulkanMetadata(MetadataStage::CLEAR), "Vulkan HDR metadata representation");
  for (std::wstring_view name : {L"none", L"default", L"allowed", L"disallowed", L"application"}) {
    const auto request = ParseVulkanFullscreen(name);
    const auto actual = std::string_view(VulkanFullscreenName(request));
    Check(request != VulkanFullscreenRequest::OFF && std::ranges::equal(name, actual), "Vulkan FSE name mismatch");
  }
  const Size extent{3840, 2160};
  const Size requested{960, 540};
  VkSurfaceCapabilitiesKHR caps{.currentExtent = {3840, 2160}, .minImageExtent = {320, 128}, .maxImageExtent = {3840, 2160}};
  Check(VulkanSurfaceMatches(caps, extent) && !VulkanSurfaceMatches(caps, requested),
        "Vulkan constrained resize must use the effective client");
  caps.currentExtent = {960, 540};
  Check(VulkanSurfaceMatches(caps, requested) && !VulkanSurfaceMatches(caps, extent),
        "Vulkan unconstrained resize must not retain the old extent");
  caps.currentExtent = {UINT32_MAX, UINT32_MAX};
  Check(VulkanSurfaceMatches(caps, requested) && !VulkanSurfaceMatches(caps, {4096, 2160})
            && !VulkanSurfaceMatches(caps, {}) && !VulkanClientExtent({960, 0}), "Vulkan variable extent bounds");
  caps.currentExtent = {960, UINT32_MAX};
  Check(!VulkanSurfaceMatches(caps, requested), "invalid Vulkan surface dimensions");
  VulkanRecovery recovery;
  Check(!recovery.Allow(2, {}) && recovery.Allow(2, extent) && recovery.Allow(2, extent)
            && !recovery.Allow(2, extent), "Vulkan repeated invalidation limit");
  for (uint32_t i = 3; i < 9; ++i) Check(recovery.Allow(i, extent), "Vulkan valid resize rejected");
  Check(!recovery.Allow(9, extent), "Vulkan lifetime invalidation limit");
  struct MockSurface final : Renderer {
    MockSurface() : Renderer(Vsync::DEFAULT) {}
    uint32_t draws = 0, presents = 0;
    void Resize(Size) override {}
    void Draw(const Pattern&, uint32_t stamp, bool) override {
      Check(stamp == 7, "Vulkan discarded frame advanced the stamp");
      if (++draws == 1) throw VulkanSurfaceChange{"acquire", VK_ERROR_OUT_OF_DATE_KHR, 1, 2};
    }
    HRESULT Present() override {
      if (++presents == 1) throw VulkanSurfaceChange{"present", VK_ERROR_OUT_OF_DATE_KHR, 3, 4};
      return S_OK;
    }
  } surface;
  VulkanRecovery trial;
  const auto receipt = RenderFrame(surface, Pattern(false), 7, false, [&](const auto& failure) {
    Check(failure.result == VK_ERROR_OUT_OF_DATE_KHR && trial.Allow(7, extent), "Vulkan retry failed");
  });
  Check(receipt.rebuilt && receipt.result == S_OK && surface.draws == 3 && surface.presents == 2 && trial.total == 2,
        "Vulkan same-frame acquire and present recovery");
  std::puts("CPU: Vulkan surface recovery, SDR8/SDR10/PQ/scRGB pairs, packed channels, HDR metadata units and FSE options passed");
}

void CheckDisplaySchedule() {
  const ModeSchedule startup{.startup = true, .enter = 90, .leave = 40};
  const ModeSchedule later{.enter = 40, .leave = 90};
  for (const auto& plan : {startup, later}) {
    plan.Validate(true, false, 0, UINT32_MAX, (plan.startup ? 60 : 100));
    Check(plan.Requested(0) == plan.startup && plan.Requested(39) == plan.startup
              && plan.Requested(40) != plan.startup && plan.Requested(89) != plan.startup
              && plan.Requested(90) == plan.startup, "exclusive schedule edges");
  }
  const auto invalid = [](const ModeSchedule& plan, uint32_t resize = UINT32_MAX) {
    try {
      plan.Validate(true, false, 0, UINT32_MAX, resize);
      return false;
    } catch (const std::runtime_error&) {
      return true;
    }
  };
  Check(invalid({.leave = 1}) && invalid({.startup = true, .enter = 3}) && invalid({.enter = 7, .leave = 7})
            && invalid(later, 41) && !invalid(later, 39), "invalid fullscreen transition accepted");
  DesktopMode a{.bounds = {-1920, -60, 0, 1020}, .refresh = {60000, 1001}};
  auto b = a;
  b.refresh = {120000, 2002};
  Check(a.Same(b) && a.Dimensions().width == 1920 && a.Dimensions().height == 1080, "desktop rational match");
  b.refresh = {60, 1};
  Check(!a.Same(b), "fractional desktop refresh rounded");
  const D3DDISPLAYMODE mode{3840, 2160, 120, D3DFMT_X8R8G8B8};
  const D3DDISPLAYMODEEX lower{sizeof(lower), 1920, 1080, 120, mode.Format, D3DSCANLINEORDERING_PROGRESSIVE};
  const Size target{1920, 1080};
  Check(Dx9::Matches(lower, mode, target) && !Dx9::Matches(mode, mode, target)
            && !Dx9::Matches(D3DDISPLAYMODE{1920, 1080, 60, mode.Format}, mode, target)
            && !Dx9::Matches(D3DDISPLAYMODE{1920, 1080, 120, D3DFMT_R5G6B5}, mode, target),
        "D3D9 fullscreen dimensions, refresh and format");
  WindowSample sample;
  Check(!sample.Presented(0, 2, 3, 10) && !sample.Presented(1, 9, 12, 10) && sample.Presented(2, 12, 13, 10)
            && !sample.Presented(3, 15, 20, 10), "single settled observation");
  sample.settle_at = 0;
  Check(!sample.Presented(4, 22, 24, 10) && sample.Presented(5, 30, 35, 10)
            && sample.frame == 5 && sample.presenting == 30 && sample.returned == 35, "settling after resize");
  auto& follow = sample.follow;
  HWND__ owner{}, other{};
  follow.owner = &owner;
  sample.Resize(&owner, SIZE_RESTORED, MAKELPARAM(1280, 720));
  sample.Resize(&owner, SIZE_MINIMIZED, MAKELPARAM(1280, 720));
  sample.Resize(&owner, SIZE_RESTORED, MAKELPARAM(0, 720));
  sample.Resize(&other, SIZE_RESTORED, MAKELPARAM(1280, 720));
  Check(!follow.Take(target).sequence && follow.notices == 1, "invalid pending client resize");
  sample.Resize(&owner, SIZE_RESTORED, MAKELPARAM(1280, 720));
  sample.Resize(&owner, SIZE_MAXIMIZED, MAKELPARAM(3840, 2160));
  const auto initial = follow.Take(target);
  Check(initial.sequence == 3 && initial.size.width == 3840 && initial.size.height == 2160
            && initial.received > 0 && !follow.Take(target).sequence, "lost or replayed startup client resize");
  sample.Resize(&owner, SIZE_RESTORED, MAKELPARAM(3840, 2160));
  Check(!follow.Take(initial.size).sequence && !follow.Take(target).sequence, "duplicate client resize");
  sample.Resize(&owner, SIZE_RESTORED, MAKELPARAM(1920, 1080));
  Check(follow.Take(initial.size).sequence == 5, "reentrant client resize lost");
  std::puts("CPU: fullscreen transition ordering, resize constraints, signed geometry, refresh and settling passed");
}

// The filter only observes an unhandled exception on this fixture's main
// thread. Never replace a host or system error handler or suppress a fault.
bool diagnose_reset = false;
LONG ReportResetFault(EXCEPTION_POINTERS* fault) noexcept {
  if (!diagnose_reset || !fault || !fault->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
  const auto& record = *fault->ExceptionRecord;
  const auto* address = static_cast<const wchar_t*>(record.ExceptionAddress);
  HMODULE module = nullptr;
  wchar_t path[MAX_PATH]{};
  const wchar_t* name = L"unknown";
  uintptr_t offset = 0;
  if (address && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    address, &module)) {
    const auto length = GetModuleFileNameW(module, path, MAX_PATH);
    if (length && length < MAX_PATH) {
      if (const auto* file = std::wcsrchr(path, L'\\')) name = file + 1;
    }
    offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
  }
  std::fprintf(stderr, "D3D9 fault code=%08lx module=%ls rva=%zx\n", record.ExceptionCode, name, offset);
  std::fflush(stderr);
  return EXCEPTION_CONTINUE_SEARCH;
}

int RunSource(int argc, wchar_t** argv) {
  try {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--cpu-check") {
      CheckSignalPatterns();
      CheckDepthScene();
      CheckVulkanSignals();
      CheckDisplaySchedule();
      GlDisplayProbe::CheckDescriptors();
      return 0;
    }
    std::wstring_view api;
    D3D10_FEATURE_LEVEL1 level10{};
    Signal signal = Signal::SDR8;
    MetadataSchedule metadata;
    DepthSchedule depth;
    bool scene_fields = false;
    uint32_t scene_cut_at = UINT32_MAX;
    ModeSchedule modes;
    Size exclusive_size{};
    Size size{1280, 720};
    Size client{};
    Size resized_client{};
    Size resized{960, 540};
    Vsync sync = Vsync::DEFAULT;
    uint32_t fps = 60;
    uint32_t requested = 0;
    uint32_t seconds = 15;
    EmbeddedFsr2::Mode fsr2;
    std::wstring fsr2_receipt;
    std::wstring_view fsr2_snorm, fsr2_direction;
    uint32_t frame_limit = 0;
    uint32_t camera_phase = UINT32_MAX;
    uint32_t switch_at = 0;
    uint32_t resize_at = UINT32_MAX;
    uint32_t resize_restore_at = UINT32_MAX;
    uint32_t client_resize_at = UINT32_MAX;
    uint32_t client_restore_at = UINT32_MAX;
    uint32_t abrupt_at = UINT32_MAX;
    bool hidden = false;
    bool borderless = false;
    bool still = false;
    bool idle_probe = false;
    bool auto_resize_client = false;
    bool dpi_unaware = false;
    bool startup_resize_style = false;
    bool vk_semaphore = true;
    char wgl_cds = 0;
    using Fse = VulkanFullscreenRequest;
    auto vk_fse = Fse::OFF;
    const wchar_t* csv_path = nullptr;
    for (int i = 1; i < argc; ++i) {
      const std::wstring_view option = argv[i];
      const auto number = [&](uint32_t minimum, uint32_t maximum) {
        Check(++i < argc && *argv[i] >= L'0' && *argv[i] <= L'9', "missing numeric argument");
        wchar_t* end = nullptr;
        const auto value = std::wcstoul(argv[i], &end, 10);
        Check(!*end && value >= minimum && value <= maximum, "invalid numeric argument");
        return static_cast<uint32_t>(value);
      };
      if (option == L"--api" && i + 1 < argc) {
        api = argv[++i];
      } else if (option == L"--dx10-feature-level" && i + 1 < argc) {
        Check(!level10, "duplicate --dx10-feature-level");
        level10 = ParseDx10FeatureLevel(argv[++i]);
      } else if (option == L"--signal" && i + 1 < argc) {
        const std::wstring_view name = argv[++i];
        if (name == L"sdr8") signal = Signal::SDR8;
        else if (name == L"sdr10") signal = Signal::SDR10;
        else if (name == L"hdr10") signal = Signal::HDR10;
        else if (name == L"scrgb") signal = Signal::SCRGB;
        else throw std::runtime_error("--signal sdr8|sdr10|hdr10|scrgb required");
      } else if (option == L"--embedded-fsr2" || option == L"--fsr2-faults") {
        Check(!fsr2.enabled, "duplicate embedded FSR2 mode");
        fsr2.enabled = true;
        fsr2.faults = option == L"--fsr2-faults";
      } else if (option == L"--scene-hud") {
        fsr2.scene_hud = true;
      } else if (option == L"--fsr2-receipt-probe" && i + 1 < argc) {
        Check(fsr2_receipt.empty(), "duplicate FSR2 receipt probe");
        fsr2_receipt = argv[++i];
        if (fsr2_receipt == L"readonly") fsr2.receipt_probe = EmbeddedFsr2::ReceiptProbe::READ_ONLY;
        else if (fsr2_receipt == L"disjoint") fsr2.receipt_probe = EmbeddedFsr2::ReceiptProbe::DISJOINT;
        else if (fsr2_receipt == L"overlap") fsr2.receipt_probe = EmbeddedFsr2::ReceiptProbe::OVERLAP;
        else throw std::runtime_error("--fsr2-receipt-probe readonly|disjoint|overlap required");
      } else if (option == L"--fsr2-source-switch") {
        fsr2.source_switch = true;
      } else if (option == L"--fsr2-depth-direction" && i + 1 < argc) {
        Check(fsr2_direction.empty(), "duplicate FSR2 depth direction");
        fsr2_direction = argv[++i];
        Check(fsr2_direction == L"unknown" || fsr2_direction == L"forward" || fsr2_direction == L"reversed",
              "unknown FSR2 depth direction");
        if (fsr2_direction == L"forward") fsr2.depth_direction = EmbeddedFsr2::DepthDirection::FORWARD;
        if (fsr2_direction == L"reversed") fsr2.depth_direction = EmbeddedFsr2::DepthDirection::REVERSED;
      } else if (option == L"--fsr2-snorm" && i + 1 < argc) {
        Check(fsr2_snorm.empty(), "duplicate FSR2 motion layout");
        fsr2_snorm = argv[++i];
        const bool packed = fsr2_snorm == L"rgba" || fsr2_snorm == L"rgba-typeless";
        Check(packed || fsr2_snorm == L"rg" || fsr2_snorm == L"rg-typeless", "unknown FSR2 SNORM layout");
        fsr2.motion_view = (packed ? DXGI_FORMAT_R16G16B16A16_SNORM : DXGI_FORMAT_R16G16_SNORM);
        fsr2.motion_resource = fsr2.motion_view;
        if (fsr2_snorm.ends_with(L"-typeless")) {
          fsr2.motion_resource = (packed ? DXGI_FORMAT_R16G16B16A16_TYPELESS : DXGI_FORMAT_R16G16_TYPELESS);
        }
      } else if (option == L"--metadata-change-at") {
        metadata.change = number(1, 0xffffff);
      } else if (option == L"--metadata-clear-at") {
        metadata.clear = number(1, 0xffffff);
      } else if (option == L"--no-metadata") {
        metadata.disabled = true;
      } else if (option == L"--mode-probe") {
        modes.probe = true;
      } else if (option == L"--idle-probe") {
        Check(!idle_probe, "duplicate --idle-probe");
        idle_probe = true;
      } else if (option == L"--dpi-unaware") {
        Check(!dpi_unaware, "duplicate --dpi-unaware");
        dpi_unaware = true;
      } else if (option == L"--auto-resize-client") {
        Check(!auto_resize_client, "duplicate --auto-resize-client");
        auto_resize_client = true;
      } else if (option == L"--use-startup-resize-style") {
        Check(!startup_resize_style, "duplicate --use-startup-resize-style");
        startup_resize_style = true;
      } else if (option == L"--scene-fields") {
        Check(!scene_fields, "duplicate --scene-fields");
        scene_fields = true;
      } else if (option == L"--scene-cut-at") {
        Check(scene_cut_at == UINT32_MAX, "duplicate --scene-cut-at");
        scene_cut_at = number(1, 1000000);
      } else if (option == L"--scene-motion-snorm") {
        Check(!depth.snorm_motion, "duplicate --scene-motion-snorm");
        depth.snorm_motion = true;
      } else if (option == L"--camera-phase") {
        Check(camera_phase == UINT32_MAX, "duplicate --camera-phase");
        camera_phase = number(0, 1);
      } else if (option == L"--depth-scene") {
        Check(!depth.enabled, "duplicate --depth-scene");
        depth.enabled = true;
      } else if (option == L"--depth-camera") {
        Check(!depth.camera, "duplicate --depth-camera");
        depth.camera = true;
      } else if (option == L"--mapped-depth-camera") {
        Check(!depth.mapped_camera, "duplicate --mapped-depth-camera");
        depth.mapped_camera = true;
      } else if (option == L"--depth-samples") {
        Check(!depth.samples, "duplicate --depth-samples");
        depth.samples = number(1, 8);
        Check((depth.samples & (depth.samples - 1)) == 0, "--depth-samples requires 1, 2, 4 or 8");
      } else if (option == L"--depth-reversed") {
        Check(!depth.reversed, "duplicate --depth-reversed");
        depth.reversed = true;
      } else if (option == L"--depth-clear-before-present") {
        Check(!depth.clear_before_present, "duplicate --depth-clear-before-present");
        depth.clear_before_present = true;
      } else if (option == L"--depth-complementary") {
        Check(!depth.complementary, "duplicate --depth-complementary");
        depth.complementary = true;
      } else if (option == L"--depth-viewport-max" && i + 1 < argc) {
        Check(!depth.viewport_set, "duplicate --depth-viewport-max");
        depth.viewport_max = ParseDepthViewport(argv[++i]);
        depth.viewport_set = true;
      } else if (option == L"--depth-gap-at") {
        Check(!depth.gap_at, "duplicate --depth-gap-at");
        depth.gap_at = number(1, 1000000);
      } else if (option == L"--depth-gap-frames") {
        Check(!depth.gap_frames, "duplicate --depth-gap-frames");
        depth.gap_frames = number(1, 1000000);
      } else if (option == L"--depth-gap-action" && i + 1 < argc) {
        Check(depth.action == DepthAction::NONE, "duplicate --depth-gap-action");
        const std::wstring_view value = argv[++i];
        if (value == L"discard-view") depth.action = DepthAction::DISCARD_VIEW;
        else if (value == L"discard-resource") depth.action = DepthAction::DISCARD_RESOURCE;
        else if (value == L"swap-state") depth.action = DepthAction::SWAP_STATE;
        else if (value == L"rewrite") depth.action = DepthAction::REWRITE;
        else throw std::runtime_error("--depth-gap-action discard-view|discard-resource|swap-state|rewrite required");
      } else if (option == L"--wgl-cds-probe" && i + 1 < argc) {
        const std::wstring_view abi = argv[++i];
        Check(!wgl_cds && (abi == L"A" || abi == L"W"), "--wgl-cds-probe A|W");
        wgl_cds = static_cast<char>(abi.front());
      } else if (option == L"--exclusive" || option == L"-exclusive") {
        modes.startup = true;
      } else if (option == L"--exclusive-at") {
        modes.enter = number(1, 0xffffff);
      } else if (option == L"--exclusive-width") {
        exclusive_size.width = number(320, 8192);
      } else if (option == L"--exclusive-height") {
        exclusive_size.height = number(128, 8192);
      } else if (option == L"--windowed-at") {
        modes.leave = number(1, 0xffffff);
      } else if (option == L"--reposition-at") {
        modes.reposition = number(1, 0xffffff);
      } else if (option == L"--vendor" && i + 1 < argc) {
        const std::wstring_view vendor = argv[++i];
        Check(vendor == L"amd" || vendor == L"nvidia", "--vendor amd|nvidia required");
        requested = (vendor == L"amd" ? 0x1002U : 0x10deU);
      } else if (option == L"--width") {
        size.width = number(320, 8192);
      } else if (option == L"--height") {
        size.height = number(128, 8192);
      } else if (option == L"--client-width") {
        client.width = number(320, 8192);
      } else if (option == L"--client-height") {
        client.height = number(128, 8192);
      } else if (option == L"--client-resize-at") {
        client_resize_at = number(1, 0xffffff);
      } else if (option == L"--client-resize-width") {
        resized_client.width = number(320, 8192);
      } else if (option == L"--client-resize-height") {
        resized_client.height = number(128, 8192);
      } else if (option == L"--client-restore-at") {
        client_restore_at = number(1, 0xffffff);
      } else if (option == L"--vsync" && i + 1 < argc) {
        const std::wstring_view setting = argv[++i];
        Check(setting == L"on" || setting == L"off", "--vsync on|off required");
        sync = setting == L"on" ? Vsync::ON : Vsync::OFF;
      } else if (option == L"--fps") {
        fps = number(0, 2000);
      } else if (option == L"--seconds") {
        seconds = number(1, 86400);
      } else if (option == L"--frames") {
        frame_limit = number(1, 0xffffff);
      } else if (option == L"--switch-at") {
        switch_at = number(2, 0x7fffff / 5);
      } else if (option == L"--resize-at") {
        resize_at = number(1, 0xffffff);
      } else if (option == L"--resize-restore-at") {
        Check(resize_restore_at == UINT32_MAX, "duplicate --resize-restore-at");
        resize_restore_at = number(1, 0xffffff);
      } else if (option == L"--resize-width") {
        resized.width = number(320, 8192);
      } else if (option == L"--resize-height") {
        resized.height = number(128, 8192);
      } else if (option == L"--abrupt-at") {
        abrupt_at = number(1, 0xffffff);
      } else if (option == L"--hidden") {
        hidden = true;
      } else if (option == L"--borderless") {
        borderless = true;
      } else if (option == L"--static") {
        still = true;
      } else if (option == L"--no-vk-semaphore") {
        vk_semaphore = false;
      } else if (option == L"--vk-fse" && i + 1 < argc) {
        Check(vk_fse == Fse::OFF, "duplicate --vk-fse");
        vk_fse = ParseVulkanFullscreen(argv[++i]);
      } else if (option == L"--csv" && i + 1 < argc) {
        csv_path = argv[++i];
      } else {
        throw std::runtime_error("unknown option or missing argument");
      }
    }
    Check(!api.empty(), "--api dx9|dx9ex|dx9on12|dx10|dx10.1|dx11|dx12|gl|vk required");
    const bool d3d9 = api == L"dx9" || api == L"dx9ex" || api == L"dx9on12";
    const bool dxgi_api = api == L"dx10" || api == L"dx10.1" || api == L"dx11" || api == L"dx12";
    const bool vk_application = vk_fse == Fse::APPLICATION;
    const bool dx10 = api == L"dx10" || api == L"dx10.1";
    Check(!scene_fields || ((dxgi_api || api == L"vk") && signal == Signal::SDR8
                            && (!depth.enabled || dx10 || api == L"dx12") && (!depth.camera || dx10)
                            && !switch_at && abrupt_at == UINT32_MAX),
          "--scene-fields requires one DXGI/Vulkan SDR8 window and clean exit, with optional DX10/12 depth or DX10 camera");
    Check(scene_cut_at == UINT32_MAX || (scene_fields && api == L"dx11") || (fsr2.enabled && api == L"dx12"),
          "--scene-cut-at needs DX11 --scene-fields or DX12 --embedded-fsr2");
    fsr2.cut_probe = fsr2.enabled && scene_cut_at != UINT32_MAX;
    Check(!scene_fields || !dx10 || depth.SampleCount() == 1,
          "DX10 scene fields share a single-sample color, motion and optional depth pass");
    Check(!depth.snorm_motion || (scene_fields && api == L"dx12"),
          "--scene-motion-snorm requires --api dx12 --scene-fields");
    Check(!level10 || api == L"dx10.1", "--dx10-feature-level requires --api dx10.1");
    Check(!auto_resize_client || ((dx10 || api == L"dx11") && !switch_at && !idle_probe),
          "--auto-resize-client requires one DX10, DX10.1 or DX11 window without an idle probe");
    const bool depth9 = api == L"dx9ex", depth_gl = api == L"gl";
    const bool single_depth = depth9 || depth_gl || api == L"dx12" || api == L"vk";
    Check(!depth.enabled || ((dx10 || api == L"dx11" || single_depth) && !switch_at && abrupt_at == UINT32_MAX),
          "--depth-scene requires a single supported source and a clean exit");
    Check(!depth.mapped_camera || (depth.camera && api == L"dx11"),
          "--mapped-depth-camera requires DX11 --depth-camera");
    Check(camera_phase == UINT32_MAX || (depth.camera && api == L"dx11" && !still && !depth.gap_at && fps == 60),
          "--camera-phase requires the continuous DX11 camera fixture at 60 fps");
    Check(!depth.camera || (depth.enabled && (dx10 || api == L"dx11" || api == L"dx12" || api == L"vk")
                            && signal == Signal::SDR8 && !depth.complementary),
          "--depth-camera requires DX10/10.1, DX11, DX12 or Vulkan --depth-scene with the moving SDR8 pattern");
    Check(!depth.samples || (depth.enabled && (dx10 || (single_depth && depth.samples == 1))),
          "this source supports only its own depth sample counts");
    Check(!depth.reversed || (depth.enabled && (dx10 || single_depth)),
          "--depth-reversed requires a DX9Ex, DX10/10.1, DX12, Vulkan or OpenGL depth scene");
    Check(api == L"dx11" || (!depth.viewport_set && !depth.complementary && depth.action == DepthAction::NONE
                               && (!depth.clear_before_present || depth_gl)),
          "viewport, partitions and gap actions require DX11; a closing clear requires DX11 or OpenGL");
    Check(!depth.ObserveViewport() || depth.enabled, "depth viewport and closing clear require --depth-scene");
    Check(!depth.complementary || (depth.clear_before_present && depth.viewport_set
                                    && depth.viewport_max > 0 && depth.viewport_max < 1),
          "--depth-complementary requires a closing clear and --depth-viewport-max in (0, 1)");
    Check(depth.action != DepthAction::REWRITE || depth.clear_before_present,
          "rewrite requires --depth-clear-before-present");
    Check((!depth.gap_at && !depth.gap_frames && depth.action == DepthAction::NONE)
              || (depth.enabled && depth.gap_at && depth.gap_frames),
          "a depth gap requires --depth-scene, --depth-gap-at and --depth-gap-frames");
    Check(vk_fse == Fse::OFF || api == L"vk", "--vk-fse requires Vulkan");
    Check(!wgl_cds || (api == L"gl" && !hidden && !switch_at && resize_at == UINT32_MAX
                          && client_resize_at == UINT32_MAX && client_restore_at == UINT32_MAX && abrupt_at == UINT32_MAX),
          "WGL display probe requires one stable visible OpenGL window and a clean exit");
    Check(!vk_application || (!hidden && !switch_at && resize_at == UINT32_MAX && abrupt_at == UINT32_MAX),
          "Vulkan application-controlled fullscreen requires one visible, unresized window and a clean exit");
    modes.Validate(dxgi_api || d3d9, hidden, switch_at, abrupt_at, resize_at);
    if (resize_restore_at != UINT32_MAX) {
      Check(auto_resize_client && resize_at < resize_restore_at,
            "--resize-restore-at requires --auto-resize-client and an earlier --resize-at");
      modes.Validate(dxgi_api, hidden, switch_at, abrupt_at, resize_restore_at);
    }
    const bool custom_mode = exclusive_size.width || exclusive_size.height;
    Check(!custom_mode || (exclusive_size.width && exclusive_size.height && d3d9 && modes.probe
                           && !modes.startup && modes.enter != UINT32_MAX),
          "--exclusive-width/height require D3D9 --mode-probe --exclusive-at and an active borderless frontend");
    diagnose_reset = custom_mode;
    const bool bounded = modes.Exclusive() || vk_application;
    Check(!bounded || frame_limit || seconds <= 120, "exclusive fixture is bounded to two minutes");
    if (modes.reposition != UINT32_MAX) {
      for (const auto other : {modes.enter, modes.leave, resize_at, resize_restore_at, client_resize_at, client_restore_at}) {
        Check(modes.reposition != other, "reposition must be independent of a mode or size change");
      }
    }
    Check(dxgi_api || api == L"vk" || signal == Signal::SDR8, "wide signal requires DXGI or Vulkan");
    const bool scheduled = metadata.change != UINT32_MAX || metadata.clear != UINT32_MAX;
    Check((!scheduled && !metadata.disabled) || signal == Signal::HDR10, "metadata requires --signal hdr10");
    const bool embedded_fsr2 = fsr2.enabled;
    Check(!fsr2.scene_hud || embedded_fsr2, "--scene-hud requires the embedded FSR2 fixture");
    Check(!fsr2.source_switch || (embedded_fsr2 && !frame_limit),
          "--fsr2-source-switch requires timed embedded FSR2");
    Check(fsr2_snorm.empty() || embedded_fsr2, "--fsr2-snorm requires an embedded FSR2 fixture");
    Check(fsr2_receipt.empty() || (embedded_fsr2 && fsr2.depth_direction != EmbeddedFsr2::DepthDirection::UNKNOWN
            && !fsr2.source_switch && !fsr2.faults && scene_cut_at == UINT32_MAX && resize_at == UINT32_MAX),
          "FSR2 receipt probe uses a fixed, depth-verified embedded FSR2 scene");
    Check(fsr2_direction.empty() || embedded_fsr2, "--fsr2-depth-direction requires an embedded FSR2 fixture");
    Check(!embedded_fsr2 || (api == L"dx12" && (signal == Signal::SCRGB || signal == Signal::SDR8)
                             && !depth.enabled && !scene_fields && !still && !switch_at && abrupt_at == UINT32_MAX),
          "embedded FSR2 requires one animated DX12 scRGB or SDR8 window with its own scene and a clean exit");
    Check(!scheduled || !metadata.disabled, "--no-metadata conflicts with scheduled metadata");
    Check(metadata.change == UINT32_MAX || metadata.change < metadata.clear, "metadata change must precede clear");
    const bool fixed_client = client.width || client.height || client_resize_at != UINT32_MAX;
    Check(!dpi_unaware || (api == L"gl" && !fixed_client && !switch_at && !modes.Enabled() && !wgl_cds
                           && resize_at == UINT32_MAX && abrupt_at == UINT32_MAX && !hidden && !auto_resize_client),
          "--dpi-unaware requires one stable visible OpenGL window without forced-mode or size transitions");
    Check(!startup_resize_style || (auto_resize_client && resize_at != UINT32_MAX && !fixed_client),
          "--use-startup-resize-style requires --auto-resize-client and --resize-at without a fixed client");
    const Size original_size = size;
    // Windowed D3D9/Ex can render a fixed back buffer into a larger client, just like DXGI.
    Check(dxgi_api || (d3d9 && !modes.Exclusive()) || !fixed_client,
          "independent client size requires DXGI or a windowed D3D9 swapchain");
    if (client.width || client.height) {
      Check(client.width && client.height, "--client-width and --client-height must both be set");
    } else {
      client = size;
    }
    const Size original_client = client;
    if (client_resize_at != UINT32_MAX) {
      Check(resized_client.width && resized_client.height, "missing client resize dimensions");
      Check(client_resize_at < client_restore_at, "client resize must precede restore");
      for (const auto at : {resize_at, resize_restore_at}) {
        Check(client_resize_at != at && (client_restore_at == UINT32_MAX || client_restore_at != at),
              "client switch must be independent of source resize");
      }
    } else {
      Check(!resized_client.width && !resized_client.height && client_restore_at == UINT32_MAX,
            "client switch requires --client-resize-at");
    }
    Check(vk_semaphore || api == L"vk", "--no-vk-semaphore requires --api vk");
    Check(!requested || (!d3d9 && api != L"gl"), "--vendor requires DXGI or Vulkan");
    if (switch_at) {
      // The high bit of the 24-bit stamp identifies the second window.
      if (!frame_limit) frame_limit = 5 * switch_at;
      Check(frame_limit > 4 * switch_at && frame_limit <= 0x7fffff, "--switch-at requires 4N < frames < 2^23");
    }
    uint32_t last_event = depth.gap_at + depth.gap_frames;
    for (const auto event : {resize_at, resize_restore_at, client_resize_at, client_restore_at, metadata.change, metadata.clear,
                             modes.enter, modes.leave, modes.reposition}) {
      if (event != UINT32_MAX) last_event = std::max(last_event, event);
    }
    Check(!frame_limit || last_event < frame_limit, "scheduled event exceeds --frames");
    Check(!frame_limit || abrupt_at == UINT32_MAX || abrupt_at <= frame_limit, "--abrupt-at exceeds --frames");
    Check(!idle_probe || (api == L"dx11" && !hidden && !switch_at && !frame_limit && !modes.startup
                          && !last_event && abrupt_at == UINT32_MAX && csv_path && seconds >= 10 && seconds <= 120),
          "--idle-probe requires a single visible DX11 window, CSV and 10-120 seconds without transitions");
    if (frame_limit) {
      seconds = 0;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> csv(nullptr, &std::fclose);
    if (csv_path) {
      FILE* opened = nullptr;
      if (fsr2.source_switch) {
        // The DEV sampler reads frame zero's QPC while the fixture is running.
        opened = _wfsopen(csv_path, L"wbx", _SH_DENYWR);
        Check(opened != nullptr, "cannot create the FSR2 timing CSV");
      } else {
        Check(_wfopen_s(&opened, csv_path, L"wbx") == 0 && opened, "cannot create a new CSV");
      }
      csv.reset(opened);
      const auto* extra = switch_at ? ",hwnd,stamp" : (depth.enabled ? ",depth_generation,depth_bound" : "");
      const auto* action = depth.action != DepthAction::NONE ? ",depth_action,depth_action_qpc,depth_action_return_qpc" : "";
      const auto* viewport = depth.ObserveViewport() ? ",depth_viewport_max,depth_clear_qpc,depth_clear_return_qpc" : "";
      const auto* complement = depth.complementary ? ",depth_complement_min,depth_complement_max" : "";
      std::fprintf(opened, "frame,width,height,begin_qpc,present_qpc,return_qpc,status%s%s%s%s%s\n",
                   extra, action, viewport, complement, camera_phase == UINT32_MAX ? "" : ",stamp");
    }

    if (dpi_unaware) {
      SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
      Check(GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) == DPI_AWARENESS_UNAWARE,
            "requested DPI-unaware process unavailable");
    } else {
      SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
    const WNDCLASSW registration{.style = CS_OWNDC, .lpfnWndProc = WindowProc, .cbWndExtra = sizeof(WindowSample*),
                                 .hInstance = GetModuleHandleW(nullptr),
                                 .lpszClassName = L"NexusSourceFixture"};
    Check(RegisterClassW(&registration) != 0, "RegisterClassW");
    const auto outer = [](Size dims, DWORD style, UINT dpi, DWORD extended = 0) {
      RECT rect{0, 0, static_cast<LONG>(dims.width), static_cast<LONG>(dims.height)};
      Check(AdjustWindowRectExForDpi(&rect, style, FALSE, extended, dpi) != FALSE, "AdjustWindowRectExForDpi");
      return rect;
    };
    RECT work{};
    Check(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0), "SPI_GETWORKAREA");
    if (vk_application) {
      MONITORINFO info{.cbSize = sizeof(info)};
      Check(GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &info), "Vulkan primary monitor");
      const DesktopMode primary{.bounds = info.rcMonitor};
      client = size = primary.Dimensions();
      borderless = true;
    }
    constexpr DWORD decorated = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const auto fits = [&](Size dims) {
      const auto dpi = GetDpiForSystem();
      const auto rect = outer(dims, decorated, dpi);
      const auto width = rect.right - rect.left;
      const auto height = rect.bottom - rect.top;
      return width >= GetSystemMetricsForDpi(SM_CXMINTRACK, dpi) && height >= GetSystemMetricsForDpi(SM_CYMINTRACK, dpi)
          && width <= work.right - work.left && height <= work.bottom - work.top;
    };
    // Windows clamps a decorated 4K client on a 4K monitor to the workspace.
    borderless = borderless || !fits(client) || (!fixed_client && resize_at != UINT32_MAX && !fits(resized))
                 || (client_resize_at != UINT32_MAX && !fits(resized_client));
    const DWORD style = (borderless ? WS_POPUP : decorated);
    Check(!startup_resize_style || !borderless, "startup resize style control needs a decorated initial window");
    const auto client_frame = [&](HWND hwnd, Size dimensions) {
      // The host can remove the caption after creation. Only apply the frame
      // that the window has at the time the game requests a new client size.
      const bool current = api == L"vk" || (auto_resize_client && !startup_resize_style);
      const auto active_style = current ? static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE)) : style;
      const auto extended = current ? static_cast<DWORD>(GetWindowLongW(hwnd, GWL_EXSTYLE)) : 0;
      return outer(dimensions, active_style, GetDpiForWindow(hwnd), extended);
    };
    const auto verify_size = [](HWND hwnd, Size expected_size) {
      RECT actual{};
      Check(GetClientRect(hwnd, &actual)
                && static_cast<uint32_t>(actual.right) == expected_size.width
                && static_cast<uint32_t>(actual.bottom) == expected_size.height, "unexpected client size");
    };
    using Window = std::unique_ptr<HWND__, decltype(&DestroyWindow)>;
    const bool track_window = !hidden && !switch_at && (api == L"gl" || api == L"vk");
    const bool track_mode = d3d9 && modes.Enabled();
    const bool track_messages = track_window || track_mode || idle_probe || auto_resize_client;
    WindowSample sample;
    const auto create_window = [&](bool secondary) {
      const auto initial = outer(client, style, GetDpiForSystem());
      const auto width = initial.right - initial.left;
      const auto height = initial.bottom - initial.top;
      const auto left = (borderless ? 0L : work.left + (work.right - work.left - width) / (secondary ? 4 : 2));
      const auto top = (borderless ? 0L : work.top + (work.bottom - work.top - height) / 2);
      const auto* title = secondary ? L"NR Nexus secondary fixture" : L"NR Nexus source fixture";
      Window result(CreateWindowExW(0, registration.lpszClassName, title, style, left, top,
                                    width, height, nullptr, nullptr, registration.hInstance,
                                    track_messages ? &sample : nullptr),
                    &DestroyWindow);
      Check(result != nullptr, "CreateWindowExW");
      Check(!track_messages || GetWindowLongPtrW(result.get(), 0) == reinterpret_cast<LONG_PTR>(&sample),
            "window message observer");
      if (!hidden) {
        const auto show = secondary ? SW_SHOWNOACTIVATE : SW_SHOW;
        ShowWindow(result.get(), show);
        // The first ShowWindow can be overridden by the console launcher's SW_HIDE.
        if (!IsWindowVisible(result.get())) ShowWindow(result.get(), show);
      }
      verify_size(result.get(), client);
      return result;
    };
    auto window = create_window(false);
    // Ignore the initial ShowWindow sizing, but arm before creating the
    // swapchain: the host may apply borderless synchronously during creation.
    auto& follow = sample.follow;
    if (auto_resize_client) follow.owner = window.get();
    const auto verify_vk_window = [&] {
      const auto view = WindowView::Read(window.get());
      MONITORINFO info{.cbSize = sizeof(info)};
      Check(GetMonitorInfoW(MonitorFromWindow(window.get(), MONITOR_DEFAULTTONULL), &info)
                && EqualRect(&view.client, &info.rcMonitor) && view.foreground
                && IsWindowVisible(window.get()) && !IsIconic(window.get()), "Vulkan fullscreen target changed");
    };
    if (vk_application || wgl_cds) {
      // Allow the parent foreground verifier to run before the first acquire.
      // Never activate the game or move the pointer from this diagnostic.
      const auto until = GetTickCount64() + 2000;
      while (GetForegroundWindow() != window.get() && GetTickCount64() < until) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
          Check(message.message != WM_QUIT, "window closed before fullscreen");
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
        Sleep(5);
      }
      if (vk_application) verify_vk_window();
    }
    const auto before_create = (modes.Enabled() ? WindowView::Read(window.get()) : WindowView{});
    const auto desktop = (modes.Enabled() ? DesktopMode::Read(window.get()) : DesktopMode{});
    const auto* initial = (modes.startup ? &desktop : nullptr);
    Size windowed_size = size;
    if (modes.startup) {
      size = desktop.Dimensions();
    }
    const auto verify_buffer_size = [](Size dimensions) {
      Check(dimensions.width >= 320 && dimensions.width <= 8192 && dimensions.height >= 128 && dimensions.height <= 8192,
            "unsupported desktop size for this fixture");
    };
    verify_buffer_size(size);
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> dxgi(nullptr, &FreeLibrary);
    const auto create_renderer = [&](HWND hwnd) -> std::unique_ptr<Renderer> {
      if (d3d9) {
        const auto version = api == L"dx9" ? Dx9::Api::CLASSIC : (api == L"dx9ex" ? Dx9::Api::EX : Dx9::Api::ON12);
        auto source = std::make_unique<Dx9>(hwnd, version, sync, (modes.Exclusive() ? desktop.monitor : nullptr), depth);
        source->trace_reset = diagnose_reset;
        if (initial) {
          source->SetDesktop(initial);
        }
        return source;
      }
      if (api == L"gl") return std::make_unique<Gl>(hwnd, sync, depth);
      if (api == L"vk") {
        return std::make_unique<Vulkan>(hwnd, vk_semaphore, requested, sync, signal,
                                        signal == Signal::HDR10 && !metadata.disabled, vk_fse, depth, scene_fields);
      }
      Check(dxgi_api, "unsupported API");
      // Load the selected local DXGI proxy before d3d10/11's device constructor.
      if (!dxgi) dxgi.reset(LoadLibraryW(L"dxgi.dll"));
      Check(dxgi != nullptr, "DXGI unavailable");
      if (api == L"dx12") {
        return std::make_unique<Dx12>(hwnd, (fixed_client || initial ? size : Size{}), requested, sync, signal, initial,
                                      depth, scene_fields, fsr2);
      }
      auto version = DxgiSource::Api::DX10;
      if (api == L"dx10.1") version = DxgiSource::Api::DX10_1;
      if (api == L"dx11") version = DxgiSource::Api::DX11;
      return std::make_unique<DxgiSource>(hwnd, version, requested, sync, signal, initial, depth,
                                          level10 ? level10 : D3D10_FEATURE_LEVEL_10_1, auto_resize_client, scene_fields);
    };
    const auto create_start = Qpc();
    const auto scene_depth = [&](Renderer* source) -> const DepthScene& {
      if (api == L"dx12") return static_cast<Dx12*>(source)->Depth();
      if (depth9) return static_cast<Dx9*>(source)->Depth();
      if (depth_gl) return static_cast<Gl*>(source)->Depth();
      if (api == L"vk") return static_cast<Vulkan*>(source)->Depth();
      return static_cast<DxgiSource*>(source)->Depth();
    };
    auto renderer = create_renderer(window.get());
    Window secondary(nullptr, &DestroyWindow);
    std::unique_ptr<Renderer> alternate;
    if (vk_application) {
      verify_vk_window();
    }
    renderer->Resize(size);
    const auto create_end = Qpc();
    if (!modes.Enabled() && !auto_resize_client) {
      verify_size(window.get(), client);
    }
    RECT logical_client{}, physical_client{};
    Size drawable{};
    UINT system_dpi = 0;
    if (dpi_unaware) {
      drawable = static_cast<Gl*>(renderer.get())->InitialDrawable();
      Check(GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(window.get())) == DPI_AWARENESS_UNAWARE
                && GetClientRect(window.get(), &logical_client),
            "DPI-unaware logical client identity");
      const auto previous_dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      Check(previous_dpi != nullptr, "query physical client");
      SetLastError(ERROR_SUCCESS);
      bool ok = GetClientRect(window.get(), &physical_client)
          && (MapWindowPoints(window.get(), nullptr, reinterpret_cast<POINT*>(&physical_client), 2)
              || GetLastError() == ERROR_SUCCESS);
      MONITORINFO monitor{.cbSize = sizeof(monitor)};
      ok = ok && GetMonitorInfoW(MonitorFromWindow(window.get(), MONITOR_DEFAULTTONULL), &monitor);
      system_dpi = GetDpiForSystem();
      SetThreadDpiAwarenessContext(previous_dpi);
      Check(ok && drawable.width == size.width && drawable.height == size.height
                && logical_client.right == static_cast<LONG>(size.width)
                && logical_client.bottom == static_cast<LONG>(size.height)
                && physical_client.right - physical_client.left > logical_client.right
                && physical_client.bottom - physical_client.top > logical_client.bottom
                && physical_client.left >= monitor.rcMonitor.left && physical_client.top >= monitor.rcMonitor.top
                && physical_client.right <= monitor.rcMonitor.right && physical_client.bottom <= monitor.rcMonitor.bottom,
            "DPI virtualization did not yield a larger, on-monitor physical client and genuine smaller WGL drawable");
    }
    Check(!requested || requested == renderer->vendor_id, "actual render device vendor mismatch");
    const bool on12 = api == L"dx9on12" && static_cast<Dx9*>(renderer.get())->HasOn12Device();
    const Pattern pattern(api == L"dx10");
    LARGE_INTEGER frequency{};
    Check(QueryPerformanceFrequency(&frequency), "QueryPerformanceFrequency");
    const auto hz = frequency.QuadPart;
    std::unique_ptr<void, decltype(&CloseHandle)> timer(
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS), &CloseHandle);
    Check(fps == 0 || timer, "CreateWaitableTimerExW");
    const auto window_id = [](HWND hwnd) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)); };
    const auto print_resize_counts = [&] {
      if (!auto_resize_client) return;
      std::printf(",\"auto_resize_count\":%u,\"wm_size_count\":%u,\"pending_wm_size\":%u",
                  follow.changes, follow.notices, follow.pending.sequence);
    };
    std::printf("{\"event\":\"started\",\"api\":\"%ls\",\"pid\":%lu,\"hwnd\":%llu,\"bits\":%zu,"
                "\"width\":%u,\"height\":%u,\"fps\":%u,\"seconds\":%u,\"frames\":%u,\"hidden\":%u,"
                "\"static\":%u,\"borderless\":%u,\"vk_external_semaphore_requested\":%u,"
                "\"source\":\"%s\",\"qpc_frequency\":%lld",
                api.data(), GetCurrentProcessId(), window_id(window.get()),
                sizeof(void*) * 8U, size.width, size.height, fps, seconds, frame_limit,
                static_cast<unsigned>(hidden), static_cast<unsigned>(still), static_cast<unsigned>(borderless),
                static_cast<unsigned>(api == L"vk" && vk_semaphore), Encoding(signal, api == L"dx10" || embedded_fsr2), hz);
    if (dpi_unaware) {
      std::printf(",\"dpi_unaware\":true,\"system_dpi\":%u,\"drawable_width\":%u,\"drawable_height\":%u,"
                  "\"logical_client_width\":%ld,\"logical_client_height\":%ld,\"physical_client_width\":%ld,"
                  "\"physical_client_height\":%ld,\"physical_client_rect\":[%ld,%ld,%ld,%ld]",
                  system_dpi, drawable.width, drawable.height, logical_client.right, logical_client.bottom,
                  physical_client.right - physical_client.left, physical_client.bottom - physical_client.top,
                  physical_client.left, physical_client.top, physical_client.right, physical_client.bottom);
    }
    if (signal != Signal::SDR8) {
      std::printf(",\"reference_white_nits\":%u,\"patch_nits\":[", signal == Signal::SDR10 ? 100U : 203U);
      const auto& levels = signal == Signal::SDR10 ? SignalPattern::SDR_NITS : SignalPattern::HDR_NITS;
      for (size_t i = 0; i < levels.size(); ++i) std::printf("%s%g", i ? "," : "", levels[i]);
      std::printf("],\"metadata_requested\":%u", static_cast<unsigned>(signal == Signal::HDR10 && !metadata.disabled));
    }
    if (renderer->vendor_id) {
      std::printf(",\"vendor_id\":%u,\"device_id\":%u,\"luid\":\"%08lx:%08lx\"",
                  renderer->vendor_id, renderer->device_id, static_cast<unsigned long>(renderer->luid.HighPart),
                  renderer->luid.LowPart);
    }
    if (api == L"dx9on12") std::printf(",\"on12_device_visible\":%u", static_cast<unsigned>(on12));
    if (api == L"dx10.1") static_cast<DxgiSource*>(renderer.get())->PrintFeatureLevel();
    if (scene_fields) {
      const auto* name = dx10 ? "dx10-mrt" : api == L"vk" ? "vk-mrt" : api == L"dx12" ? "dx12-mrt" : "ue4-taa";
      std::printf(",\"scene_fields\":\"%s\"", name);
      if (dx10 || api == L"dx12") {
        std::printf(",\"scene_motion_dxgi\":%u", static_cast<unsigned>(scene_depth(renderer.get()).motion_format));
      }
    }
    if (switch_at) std::printf(",\"switch_at\":%u", switch_at);
    if (auto_resize_client) {
      std::printf(",\"auto_resize_client\":true,\"wm_size_count\":%u,\"resize_window_style\":\"%s\"",
                  follow.notices, startup_resize_style ? "startup" : "current");
      if (resize_restore_at != UINT32_MAX) std::printf(",\"resize_restore_at\":%u", resize_restore_at);
    }
    if (embedded_fsr2) {
      if (fsr2.scene_hud) std::printf(",\"scene_hud\":true");
      if (fsr2.source_switch) std::printf(",\"fsr2_source_switch\":true");
      std::printf(",\"embedded_fsr2\":true,\"fsr2_faults\":%u,\"fsr2_output_dxgi\":%u", unsigned(fsr2.faults),
                  unsigned(static_cast<Dx12*>(renderer.get())->Description(size).BufferDesc.Format));
      if (!fsr2_direction.empty()) std::printf(",\"fsr2_depth_direction\":\"%ls\"", fsr2_direction.data());
      if (!fsr2_receipt.empty()) std::printf(",\"fsr2_receipt_probe\":\"%ls\"", fsr2_receipt.c_str());
      if (fsr2.cut_probe) std::printf(",\"fsr2_cut_at\":%u", scene_cut_at);
      if (!fsr2_snorm.empty()) {
        std::printf(",\"fsr2_snorm\":\"%ls\",\"fsr2_resource_dxgi\":%u,\"fsr2_view_dxgi\":%u",
                    fsr2_snorm.data(), unsigned(fsr2.motion_resource), unsigned(fsr2.motion_view));
      }
    }
    if (idle_probe) {
      std::printf(",\"idle_probe\":true");
    }
    if (depth.enabled) {
      std::printf(",\"depth_scene\":\"%s\",\"depth_compare\":\"%s\",\"depth_clear\":%u,"
                  "\"depth_near\":%.9g,\"depth_far\":%.9g,\"depth_gap_at\":%u,\"depth_gap_frames\":%u",
                  api == L"vk" ? "D32_SFLOAT" : "D24S8",
                  depth.reversed ? "GREATER" : "LESS", depth.reversed ? 0u : 1u,
                  depth.NearDepth(), depth.FarDepth(), depth.gap_at, depth.gap_frames);
      if (depth.camera) std::printf(",\"depth_camera\":true");
      if (depth.mapped_camera) {
        std::printf(",\"mapped_depth_camera\":true");
      }
      if (dx10 || single_depth) std::printf(",\"depth_samples\":%u", scene_depth(renderer.get()).samples);
      if (depth.complementary) std::printf(",\"depth_complementary\":true");
      if (depth.ObserveViewport()) {
        std::printf(",\"depth_clear_before_present\":%u,\"depth_viewport_max\":%.9g",
                    static_cast<unsigned>(depth.clear_before_present), depth.viewport_max);
      }
      if (depth.action != DepthAction::NONE) {
        std::printf(",\"depth_gap_action\":\"%s\"", DepthActionName(depth.action));
      }
    }
    if (modes.Enabled()) {
      std::printf(",\"mode_probe\":true,\"exclusive_startup\":%u,\"windowed_width\":%u,\"windowed_height\":%u",
                  static_cast<unsigned>(modes.startup), windowed_size.width, windowed_size.height);
    }
    if (custom_mode) {
      std::printf(",\"exclusive_width\":%u,\"exclusive_height\":%u", exclusive_size.width, exclusive_size.height);
    }
    const auto created_client = (modes.Enabled() || auto_resize_client ? WindowView::Read(window.get()).Dimensions() : client);
    std::printf(",\"client_width\":%u,\"client_height\":%u", created_client.width, created_client.height);
    renderer->PrintSync();
    std::puts("}");
    std::fflush(stdout);
    if (vk_fse != Fse::OFF) {
      static_cast<Vulkan*>(renderer.get())->FlushFse();
    }
    GlDisplayProbe gl_probe;
    if (wgl_cds) gl_probe.Start(window.get(), wgl_cds, sample.display_changes);
    if (vk_application) {
      verify_vk_window();
      const auto current = DesktopMode::Read(window.get());
      const auto view = WindowView::Read(window.get());
      std::printf("{\"event\":\"vk_fse_window\",\"hwnd\":%llu,\"qpc\":%lld", window_id(window.get()), Qpc());
      view.Print(current, size);
      std::puts("}");
      std::fflush(stdout);
    }

    uint32_t frame = 0;
    uint32_t depth_generation = 0, depth_draws = 0;
    bool depth_bound = false;
    DepthAction depth_action = DepthAction::NONE;
    uint32_t depth_actions = 0, closing_clears = 0, complementary_frames = 0;
    uint32_t occluded = 0;
    uint32_t phase = 0;
    auto* nine = (d3d9 ? static_cast<Dx9*>(renderer.get()) : nullptr);
    DxgiMode* dxgi_mode = nullptr;
    if (api == L"dx12") {
      dxgi_mode = &static_cast<Dx12*>(renderer.get())->mode;
    } else if (dxgi_api) {
      dxgi_mode = &static_cast<DxgiSource*>(renderer.get())->mode;
    }
    bool exclusive = modes.startup;
    bool pending_present = modes.Enabled();
    int64_t settle_at = 0;
    const auto report_mode = [&](const char* stage, int64_t before = 0, int64_t after = 0, HRESULT hr = E_PENDING) {
      const bool baseline = std::string_view(stage) == "before_create";
      const auto stamp = (baseline ? create_start : Qpc());
      const auto current = (baseline ? desktop : DesktopMode::Read(window.get()));
      const auto actual = (baseline ? before_create : WindowView::Read(window.get()));
      const auto buffers = (baseline ? windowed_size : size);
      std::printf("{\"event\":\"display_mode\",\"stage\":\"%s\",\"frame\":%u,\"hwnd\":%llu,\"qpc\":%lld,"
                  "\"requested_exclusive\":%u,\"width\":%u,\"height\":%u,\"desktop_matches_initial\":%u,"
                  "\"window_matches_initial\":%u,\"has_chain\":%u",
                  stage, frame, window_id(window.get()), stamp, static_cast<unsigned>(exclusive), buffers.width, buffers.height,
                  static_cast<unsigned>(current.Same(desktop)), static_cast<unsigned>(actual.Same(before_create)),
                  static_cast<unsigned>(!baseline && renderer));
      if (before) {
        std::printf(",\"call_qpc\":%lld,\"return_qpc\":%lld", before, after);
        if (hr != E_PENDING) {
          std::printf(",\"hr\":%ld", hr);
        }
      }
      actual.Print(current, buffers);
      if (!baseline) print_resize_counts();
      if (track_mode && !baseline) {
        std::printf(",\"wm_activated\":%u,\"wm_deactivated\":%u,\"wm_activation_qpc\":%lld,\"wm_display_changes\":%u",
                    sample.activated, sample.deactivated, sample.activation_qpc, sample.display_changes);
      }
      if (!baseline && renderer) {
        if (nine) {
          nine->PrintMode();
        } else {
          dxgi_mode->Print(current.monitor);
          if (dxgi_mode->resized != E_PENDING) {
            std::printf(",\"last_resize_hr\":%ld", dxgi_mode->resized);
          }
        }
        renderer->PrintSync();
      }
      std::puts("}");
      std::fflush(stdout);
      Check(!custom_mode || current.Same(desktop), "desktop changed during virtual D3D9 fullscreen test");
      return actual.Dimensions();
    };
    if (modes.Enabled()) {
      report_mode("before_create");
      report_mode("created", create_start, create_end, (nine ? nine->result : dxgi_mode->creation));
    }
    const auto set_mode = [&](bool enter, const char* stage) {
      const auto current = DesktopMode::Read(window.get());
      if (enter) {
        Check(current.Same(desktop), "desktop changed before exclusive entry");
      }
      const auto next = enter ? (custom_mode ? exclusive_size : current.Dimensions()) : windowed_size;
      verify_buffer_size(next);
      exclusive = enter;
      const auto before = Qpc();
      HRESULT hr = E_PENDING;
      if (nine) {
        nine->SetDesktop(enter ? &current : nullptr, exclusive_size);
        try {
          nine->Resize(next);
        } catch (...) {
          report_mode(stage, before, Qpc(), nine->result);
          throw;
        }
        hr = nine->result;
      } else {
        hr = dxgi_mode->Change(enter, current.monitor);
        if (hr != S_OK) {
          report_mode(stage, before, Qpc(), hr);
          CheckHr(hr, "SetFullscreenState");
          throw std::runtime_error("SetFullscreenState transition incomplete");
        }
        // Flip-model chains need ResizeBuffers after SetFullscreenState.
        // No ALLOW_MODE_SWITCH or ResizeTarget: keep the active desktop mode.
        try {
          renderer->Resize(next);
        } catch (...) {
          report_mode(stage, before, Qpc(), hr);
          throw;
        }
      }
      size = next;
      report_mode(stage, before, Qpc(), hr);
      pending_present = true;
    };
    // Avoid a sample vector growing with the duration of x86 address-space trials.
    std::map<uint64_t, uint32_t> intervals_us;
    struct IdleObservation {
      std::wstring directory;
      std::unique_ptr<void, decltype(&CloseHandle)> process{nullptr, &CloseHandle};
      HWND output = nullptr;
      DWORD pid = 0;
      uint32_t deactivated = 0, phase = 0;
      int64_t next_bind = 0, stable = 0, paused = 0, sampled = 0;
    } idle;
    if (idle_probe) {
      idle.directory.resize(32768);
      const auto length = GetModuleFileNameW(nullptr, idle.directory.data(), static_cast<DWORD>(idle.directory.size()));
      Check(length && length < idle.directory.size(), "idle source path");
      idle.directory.resize(length);
      const auto slash = idle.directory.rfind(L'\\');
      Check(slash != std::wstring::npos, "idle source directory");
      idle.directory.resize(slash + 1);
      idle.directory += L"NR-Nexus-Carrier\\";
    }
    std::array<int64_t, 3> fsr2_begin{};
    const auto start = Qpc();
    auto deadline = start;
    auto previous = start;
    int64_t first = 0;
    int64_t present_sum = 0;
    bool quit = false;
    auto activation_qpc = sample.activation_qpc;
    while (!frame_limit || frame < frame_limit) {
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
          quit = true;
          break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      if (quit) break;
      if (idle_probe && frame && idle.phase < 5) {
        const bool foreground = GetForegroundWindow() == window.get() && IsWindowVisible(window.get())
                             && !IsIconic(window.get());
        if (!idle.output && foreground && Qpc() >= idle.next_bind) {
          // Bind only the output named by this fixture's first DEV session.
          // Do not enumerate windows or infer ownership from Z order.
          idle.next_bind = Qpc() + hz / 10;
          const auto file = CreateFileW((idle.directory + L"NR-Nexus-Bridge.jsonl").c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
          if (file != INVALID_HANDLE_VALUE) {
            std::unique_ptr<void, decltype(&CloseHandle)> log(file, &CloseHandle);
            char buffer[2048];
            DWORD bytes = 0;
            Check(ReadFile(log.get(), buffer, sizeof(buffer), &bytes, nullptr), "idle session header");
            std::string_view line(buffer, bytes);
            const auto end = line.find('\n');
            Check(end != line.npos || bytes < sizeof(buffer), "oversized idle session header");
            if (end != line.npos) {
              line = line.substr(0, end);
              const auto field = [&](std::string_view key) {
                const auto offset = line.find(key);
                Check(offset != line.npos, "missing idle session field");
                uint64_t value = 0;
                const auto* finish = line.data() + line.size();
                const auto parsed = std::from_chars(line.data() + offset + key.size(), finish, value);
                Check(parsed.ec == std::errc{} && parsed.ptr < finish && *parsed.ptr == ',' && value,
                      "invalid idle session field");
                return value;
              };
              const auto pid = field("\"processor_pid\":");
              const auto output = field("\"output_window\":");
              Check(line.find("\"type\":\"session\"") != line.npos && field("\"source_pid\":") == GetCurrentProcessId()
                        && field("\"source_window\":") == window_id(window.get()) && output <= UINTPTR_MAX
                        && pid <= MAXDWORD && pid != GetCurrentProcessId(), "idle session mismatch");
              idle.output = reinterpret_cast<HWND>(static_cast<uintptr_t>(output));
              idle.pid = static_cast<DWORD>(pid);
              idle.process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, idle.pid));
              std::wstring path(32768, L'\0');
              DWORD size_chars = static_cast<DWORD>(path.size());
              Check(idle.process && QueryFullProcessImageNameW(idle.process.get(), 0, path.data(), &size_chars)
                        && !_wcsicmp(path.c_str(), (idle.directory + L"nexus-carrier.exe").c_str()), "idle Carrier path");
              const auto creation = [](HANDLE process) {
                FILETIME created{}, exited{}, kernel{}, user{};
                Check(GetProcessTimes(process, &created, &exited, &kernel, &user), "idle process creation");
                return (uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
              };
              idle.deactivated = sample.deactivated;
              std::printf("{\"event\":\"idle_bound\",\"source_created\":%llu,\"processor_created\":%llu,"
                          "\"processor_pid\":%lu,\"output_window\":%llu,\"session_qpc\":%llu,\"generation\":%llu}\n",
                          creation(GetCurrentProcess()), creation(idle.process.get()), idle.pid, output,
                          field("\"session_qpc\":"), field("\"generation\":"));
              std::fflush(stdout);
            }
          }
        }
        if (idle.output) {
          DWORD owner = 0;
          wchar_t name[64]{};
          Check(WaitForSingleObject(idle.process.get(), 0) == WAIT_TIMEOUT
                    && GetWindowThreadProcessId(idle.output, &owner) && owner == idle.pid
                    && GetClassNameW(idle.output, name, ARRAYSIZE(name)) && !std::wcscmp(name, L"NRNexusCarrierOutput"),
                "idle output identity changed");
          const bool visible = IsWindowVisible(idle.output) && !IsIconic(idle.output);
          const auto now = Qpc();
          const auto prior_phase = idle.phase;
          // Even phases render normally. Each pause requires a newly observed
          // continuous visible interval, including after the previous resume.
          if ((idle.phase & 1U) == 0) {
            if (!visible || now - idle.sampled > hz / 10) {
              idle.stable = 0;
            }
            if (visible && !idle.stable) {
              idle.stable = now;
            }
            if (idle.stable && now - idle.stable >= 5 * hz / 4) {
              ++idle.phase;
              idle.paused = now;
            }
          } else if (now - idle.paused >= (idle.phase == 1 ? 1600 : 3200) * hz / 1000) {
            ++idle.phase;
            idle.stable = 0;
            deadline = now;
          }
          idle.sampled = now;
          std::printf("{\"event\":\"idle_sample\",\"phase\":%u,\"frame\":%u,\"qpc\":%lld,"
                      "\"previous_return_qpc\":%lld,\"foreground\":%u,\"deactivated\":%u,\"visible\":%u}\n",
                      idle.phase, frame, now, previous, static_cast<unsigned>(foreground), sample.deactivated,
                      static_cast<unsigned>(visible));
          if (prior_phase != idle.phase) {
            std::fflush(stdout);
          }
          Check(foreground && idle.deactivated == sample.deactivated, "idle source lost foreground");
          if (idle.phase == 1 || idle.phase == 3) {
            // Keep the same message pump and HWND. Skip Draw, Present and
            // frame/stamp advancement until the actual QPC deadline.
            Check(MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE) != WAIT_FAILED,
                  "idle wait");
            continue;
          }
        }
      }
      if (track_mode && activation_qpc != sample.activation_qpc && !IsIconic(window.get())) {
        activation_qpc = sample.activation_qpc;
        report_mode(GetForegroundWindow() == window.get() ? "foreground_restored" : "foreground_lost");
        pending_present = true;
      }
      if (fps) {
        const int64_t remaining = deadline - Qpc();
        if (remaining > 0) {
          LARGE_INTEGER delay{.QuadPart = -std::max<int64_t>(1, remaining * 10000000 / hz)};
          Check(SetWaitableTimer(timer.get(), &delay, 0, nullptr, nullptr, FALSE) != FALSE, "SetWaitableTimer");
          Check(WaitForSingleObject(timer.get(), 2000) == WAIT_OBJECT_0, "frame pacing timeout");
        }
      }
      const auto begin = Qpc();
      if (!frame_limit && begin - start >= seconds * hz) break;
      Check(!bounded || begin - start < 120 * hz, "exclusive trial exceeded two minutes");
      if (vk_application) {
        Check(GetForegroundWindow() == window.get(), "Vulkan fullscreen lost foreground");
        if (frame == metadata.clear) {
          verify_vk_window();
        }
      }
      const bool mode_changed = frame == modes.enter || frame == modes.leave;
      const bool buffer_resize = frame == resize_at || frame == resize_restore_at;
      bool client_rebuilt = false;
      // A scheduled application ResizeBuffers or fullscreen change owns this
      // frame. Its window messages are eligible on the following iteration.
      if (auto_resize_client && !mode_changed && !buffer_resize) {
        const auto request = follow.Take(size);
        if (request.sequence) {
          verify_buffer_size(request.size);
          const auto observed = WindowView::Read(window.get()).Dimensions();
          const auto before = Qpc();
          renderer->Resize(request.size);
          const auto after = Qpc();
          ++follow.changes;
          std::printf("{\"event\":\"auto_resize_client\",\"frame\":%u,\"hwnd\":%llu,"
                      "\"previous_width\":%u,\"previous_height\":%u,\"width\":%u,\"height\":%u,"
                      "\"client_width\":%u,\"client_height\":%u,\"wm_size_count\":%u,\"wm_size_qpc\":%lld,"
                      "\"qpc\":%lld,\"return_qpc\":%lld,\"hr\":%ld}\n",
                      frame, window_id(window.get()), size.width, size.height, request.size.width, request.size.height,
                      observed.width, observed.height, request.sequence, request.received, before, after, dxgi_mode->resized);
          std::fflush(stdout);
          size = request.size;
          if (!exclusive) windowed_size = size;
          client_rebuilt = true;
          if (modes.Enabled()) {
            report_mode("auto_resize", before, after, dxgi_mode->resized);
            pending_present = true;
          }
        }
      }
      if (mode_changed) {
        const bool entering = frame == modes.enter;
        set_mode(entering, (entering ? "enter" : "leave"));
      }
      if (frame == modes.reposition) {
        // Simulate a game reasserting its window size. Do not change style,
        // activate, reorder or move any other window.
        const auto rect = client_frame(window.get(), client);
        const auto width = rect.right - rect.left;
        const auto height = rect.bottom - rect.top;
        const auto x = work.left + std::max(0L, work.right - work.left - width) / 4;
        const auto y = work.top + std::max(0L, work.bottom - work.top - height) / 4;
        const auto before = Qpc();
        Check(SetWindowPos(window.get(), nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE), "reposition");
        report_mode("reposition", before, Qpc());
        pending_present = true;
      }
      bool new_secondary = false;
      if (switch_at && frame <= 4 * switch_at && frame % switch_at == 0) {
        // A alone, alternate A/B, B while A stays alive but hidden, recreate B, restore A.
        phase = frame / switch_at;
        if (phase == 3 || phase == 4) {
          if (vk_fse != Fse::OFF && alternate) {
            static_cast<Vulkan*>(alternate.get())->EndFse();
          }
          alternate.reset();
          secondary.reset();
        }
        if (phase == 1 || phase == 3) {
          new_secondary = true;
          secondary = create_window(true);
          alternate = create_renderer(secondary.get());
          alternate->Resize(size);
          if (vk_fse != Fse::OFF) {
            static_cast<Vulkan*>(alternate.get())->FlushFse();
          }
          Check(!requested || requested == alternate->vendor_id, "secondary render device vendor mismatch");
        }
        if (!hidden && phase == 2) ShowWindow(window.get(), SW_HIDE);
        if (!hidden && phase == 4) ShowWindow(window.get(), SW_SHOWNOACTIVATE);
        const bool primary_visible = IsWindowVisible(window.get()) != FALSE;
        const bool secondary_visible = secondary && IsWindowVisible(secondary.get());
        Check(primary_visible == (!hidden && (phase < 2 || phase == 4)) &&
              secondary_visible == (!hidden && phase > 0 && phase < 4), "unexpected window visibility");
        std::printf("{\"event\":\"phase\",\"index\":%u,\"frame\":%u,\"primary\":%llu,\"secondary\":%llu,"
                    "\"primary_visible\":%u,\"secondary_visible\":%u,\"qpc\":%lld}\n",
                    phase, frame, window_id(window.get()), window_id(secondary.get()),
                    static_cast<unsigned>(primary_visible), static_cast<unsigned>(secondary_visible), Qpc());
        std::fflush(stdout);
      }
      if (buffer_resize) {
        const bool restoring = frame == resize_restore_at;
        const Size requested_size = restoring ? original_size : resized;
        if (!fixed_client) client = requested_size;
        const auto resize = [&](HWND hwnd, Renderer* target) {
          const bool vulkan = api == L"vk";
          const auto before = Qpc();
          if (!fixed_client) {
            const auto next = client_frame(hwnd, client);
            Check(SetWindowPos(hwnd, nullptr, 0, 0, next.right - next.left, next.bottom - next.top,
                               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE), "SetWindowPos");
          }
          if (vulkan) {
            const auto actual = static_cast<Vulkan*>(target)->ResizeWindow(requested_size, frame, before);
            verify_size(hwnd, actual);
            return actual;
          }
          target->Resize(requested_size);
          if (!modes.Enabled() && !auto_resize_client) {
            verify_size(hwnd, client);
          }
          return requested_size;
        };
        size = resize(window.get(), renderer.get());
        if (alternate) resize(secondary.get(), alternate.get());
        if (api == L"vk") {
          client = size;
          sample.settle_at = 0;
        }
        windowed_size = size;
        if (modes.Enabled()) {
          report_mode(restoring ? "resize_restore" : "resize");
          pending_present = true;
        }
      }
      if (frame == client_resize_at || frame == client_restore_at) {
        const bool restoring = frame == client_restore_at;
        client = restoring ? original_client : resized_client;
        const auto move = [&](HWND hwnd, Renderer* target, bool second) {
          const auto next = client_frame(hwnd, client);
          const auto width = next.right - next.left;
          const auto height = next.bottom - next.top;
          const auto left = borderless ? 0L : work.left + (work.right - work.left - width) / (second ? 4 : 2);
          const auto top = borderless ? 0L : work.top + (work.bottom - work.top - height) / 2;
          const auto before = Qpc();
          Check(SetWindowPos(hwnd, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE), "client resize");
          if (!modes.Enabled() && !auto_resize_client) {
            verify_size(hwnd, client);
          }
          // The window changed, while the app still renders to the original
          // buffers. Calling ResizeBuffers here would hide stale target bugs.
          const auto actual = static_cast<DxgiRenderer*>(target)->Description(size);
          const auto observed = (modes.Enabled() || auto_resize_client ? WindowView::Read(hwnd).Dimensions() : client);
          std::printf("{\"event\":\"client_resize\",\"stage\":\"%s\",\"frame\":%u,\"hwnd\":%llu,"
                      "\"width\":%u,\"height\":%u,\"client_width\":%u,\"client_height\":%u,"
                      "\"format\":%u,\"qpc\":%lld,\"return_qpc\":%lld}\n",
                      restoring ? "restore" : "change", frame, window_id(hwnd),
                      actual.BufferDesc.Width, actual.BufferDesc.Height, observed.width, observed.height,
                      static_cast<unsigned>(actual.BufferDesc.Format), before, Qpc());
          std::fflush(stdout);
        };
        move(window.get(), renderer.get(), false);
        if (alternate) move(secondary.get(), alternate.get(), true);
        if (modes.Enabled()) {
          report_mode(restoring ? "client_restore" : "client_change");
          pending_present = true;
        }
      }
      if (signal != Signal::SDR8) {
        const bool new_buffers = !frame || buffer_resize || mode_changed || client_rebuilt;
        const bool update = new_buffers || frame == metadata.change || frame == metadata.clear;
        const auto configure = [&](Renderer* target, bool created) {
          if (api == L"vk") {
            auto* source = static_cast<Vulkan*>(target);
            source->Configure(source->Extent(), metadata, frame, created);
          } else {
            static_cast<DxgiRenderer*>(target)->Configure(size, metadata, frame, created);
          }
        };
        if (update) configure(renderer.get(), new_buffers);
        if (alternate && (new_secondary || update)) configure(alternate.get(), new_secondary || new_buffers);
      }
      const bool use_secondary = alternate && (phase != 1 || (frame - switch_at) % 2 == 0);
      auto* active = use_secondary ? alternate.get() : renderer.get();
      if (frame == scene_cut_at && !embedded_fsr2) static_cast<DxgiSource*>(active)->CutScene();
      // Color, camera and depth must advance together. Keep the source Present index independent.
      const auto stamp = camera_phase != UINT32_MAX ? 2U * frame + camera_phase
                                                    : (use_secondary ? (frame | 0x800000U) : frame);
      if (fsr2.source_switch) {
        const auto segment = static_cast<uint32_t>(3 * (begin - start) / (seconds * hz));
        if (!fsr2_begin[segment]) fsr2_begin[segment] = begin;
        static_cast<Dx12*>(active)->SetFsr2Segment(segment);
      }
      if (frame == scene_cut_at && embedded_fsr2) static_cast<Dx12*>(active)->CutFsr2History(frame);
      const auto [presenting, done, result, rebuilt] = RenderFrame(*active, pattern, stamp, still, [&](const auto& change) {
        Check(api == L"vk", "unexpected Vulkan surface event");
        if (vk_application) verify_vk_window();
        auto* source = static_cast<Vulkan*>(active);
        source->Recover(change, metadata, frame);
        if (vk_application) verify_vk_window();
        if (!use_secondary) size = client = source->Extent();
      });
      if (frame == scene_cut_at) {
        std::printf("{\"event\":\"scene_cut\",\"frame\":%u,\"present_qpc\":%lld,\"return_qpc\":%lld}\n", frame, presenting, done);
        std::fflush(stdout);
      }
      const auto rendered = api == L"vk" ? static_cast<Vulkan*>(active)->Extent() : size;
      if (depth.enabled) {
        const auto& actual = scene_depth(active);
        if (actual.generation != depth_generation || actual.bound != depth_bound || actual.performed != depth_action) {
          std::printf("{\"event\":\"depth_scene\",\"frame\":%u,\"hwnd\":%llu,\"generation\":%u,"
                      "\"bound\":%u,\"width\":%u,\"height\":%u,\"present_qpc\":%lld,\"return_qpc\":%lld,\"hr\":%ld",
                      frame, window_id(window.get()), actual.generation, static_cast<unsigned>(actual.bound),
                      rendered.width, rendered.height, presenting, done, result);
          if (dx10 || single_depth) std::printf(",\"depth_samples\":%u", actual.samples);
          if (depth.action != DepthAction::NONE) {
            std::printf(",\"action\":\"%s\",\"action_qpc\":%lld,\"action_return_qpc\":%lld",
                        DepthActionName(actual.performed), actual.action_qpc, actual.action_return_qpc);
          }
          if (depth.ObserveViewport()) {
            if (actual.bound) std::printf(",\"viewport_max\":%.9g", actual.viewport_max);
            else std::printf(",\"viewport_max\":null");
            std::printf(",\"clear_qpc\":%lld,\"clear_return_qpc\":%lld", actual.clear_qpc, actual.clear_return_qpc);
            if (depth.complementary) {
              if (actual.bound) {
                std::printf(",\"complement_min\":%.9g,\"complement_max\":%.9g,\"split_x\":%u",
                            actual.complement_min, actual.complement_max, rendered.width / 2);
              } else {
                std::printf(",\"complement_min\":null,\"complement_max\":null,\"split_x\":null");
              }
            }
          }
          std::puts("}");
          std::fflush(stdout);
        }
        depth_generation = actual.generation;
        depth_bound = actual.bound;
        depth_draws += depth_bound;
        depth_action = actual.performed;
        depth_actions += depth_action != DepthAction::NONE;
        closing_clears += actual.clear_return_qpc != 0;
        complementary_frames += actual.complement_max == 1.f;
      }
      if (rebuilt) {
        std::printf("{\"event\":\"vk_surface\",\"stage\":\"presented\",\"frame\":%u,\"hwnd\":%llu,"
                    "\"qpc\":%lld,\"return_qpc\":%lld,\"hr\":%ld,\"vk_image_extent\":[%u,%u]",
                    frame, window_id(use_secondary ? secondary.get() : window.get()), presenting, done, result,
                    rendered.width, rendered.height);
        active->PrintSync();
        std::puts("}");
        std::fflush(stdout);
        sample.settle_at = 0;
      }
      if (track_window && SUCCEEDED(result) && sample.Presented(frame, presenting, done, hz)) {
        sample.Print("settled", window.get(), api == L"gl", size, *renderer);
      }
      if (pending_present) {
        report_mode("presented", presenting, done, result);
        pending_present = false;
        settle_at = done + hz;
      } else if (settle_at && done >= settle_at) {
        report_mode("settled", presenting, done, result);
        settle_at = 0;
      }
      if (csv) {
        Check(std::fprintf(csv.get(), "%u,%u,%u,%lld,%lld,%lld,%ld",
                           frame, rendered.width, rendered.height, begin, presenting, done, result) > 0, "write CSV");
        if (switch_at) {
          const auto id = window_id(use_secondary ? secondary.get() : window.get());
          Check(std::fprintf(csv.get(), ",%llu,%u", id, stamp) > 0, "write CSV window");
        } else if (depth.enabled) {
          const auto& actual = scene_depth(active);
          Check(std::fprintf(csv.get(), ",%u,%u", depth_generation, static_cast<unsigned>(depth_bound)) > 0,
                "write CSV depth");
          if (depth.action != DepthAction::NONE) {
            Check(std::fprintf(csv.get(), ",%s,%lld,%lld", DepthActionName(depth_action),
                               actual.action_qpc, actual.action_return_qpc) > 0, "write CSV depth action");
          }
          if (depth.ObserveViewport()) {
            if (depth_bound) Check(std::fprintf(csv.get(), ",%.9g", actual.viewport_max) > 0, "write CSV depth range");
            else Check(std::fputc(',', csv.get()) != EOF, "write CSV missing viewport");
            Check(std::fprintf(csv.get(), ",%lld,%lld", actual.clear_qpc, actual.clear_return_qpc) > 0,
                  "write CSV closing clear");
            if (depth.complementary) {
              const int written = depth_bound
                  ? std::fprintf(csv.get(), ",%.9g,%.9g", actual.complement_min, actual.complement_max)
                  : std::fputs(",,", csv.get());
              Check(written >= 0, "write CSV complementary range");
            }
          }
        }
        if (camera_phase != UINT32_MAX) Check(std::fprintf(csv.get(), ",%u", stamp) > 0, "write phase stamp");
        Check(std::fputc('\n', csv.get()) != EOF, "write CSV line");
        if (fsr2.source_switch && !frame) Check(std::fflush(csv.get()) == 0, "publish FSR2 start time");
      }
      CheckHr(result, "Present");
      if (result == DXGI_STATUS_OCCLUDED || result == S_PRESENT_OCCLUDED) {
        ++occluded;
      }
      if (frame) {
        ++intervals_us[(1000000 * (done - previous) + hz / 2) / hz];
      } else {
        first = done;
      }
      previous = done;
      present_sum += done - presenting;
      if (++frame == abrupt_at) {
        std::printf("{\"event\":\"abrupt\",\"frames\":%u", frame);
        print_resize_counts();
        std::puts("}");
        std::fflush(nullptr);
        Check(TerminateProcess(GetCurrentProcess(), 90), "TerminateProcess(self)");
        return 90;
      }
      if (fps) {
        // Missed deadlines do not enqueue a burst of synthetic catch-up frames.
        deadline = std::max(deadline + hz / fps, done);
      }
    }
    if (csv) {
      Check(std::fflush(csv.get()) == 0, "flush CSV");
    }
    const auto last_rendered = size;
    EmbeddedFsr2::Counts fsr2_counts;
    if (embedded_fsr2) {
      fsr2_counts = static_cast<Dx12*>(renderer.get())->FinishFsr2();
      if (fsr2.source_switch) {
        constexpr const char* SOURCES[] = {"fsr2", "spatial", "fsr2_restored"};
        for (size_t i = 0; i < fsr2_begin.size(); ++i) {
          const auto& segment = fsr2_counts.segments[i];
          const auto end = i + 1 < fsr2_begin.size() ? fsr2_begin[i + 1] : previous;
          std::printf("{\"event\":\"fsr2_segment\",\"source\":\"%s\",\"output_allocation\":%u,"
                      "\"begin_qpc\":%lld,\"end_qpc\":%lld,\"frames\":%u,\"original\":%u,\"changed\":%u}\n",
                      SOURCES[i], i == 2 ? 2u : 1u, fsr2_begin[i], end,
                      segment.frames, segment.frames - segment.changed, segment.changed);
        }
      }
    }
    SceneFieldCounts fields;
    if (scene_fields) {
      if (api == L"vk") fields = static_cast<Vulkan*>(renderer.get())->SceneCounts();
      else if (api == L"dx12") fields = static_cast<Dx12*>(renderer.get())->SceneCounts();
      else fields = static_cast<DxgiSource*>(renderer.get())->SceneCounts();
    }
    const auto camera_frames = depth.camera ? scene_depth(renderer.get()).camera_frames : 0U;
    if (auto_resize_client) {
      follow.owner = nullptr;
      if (!quit && !IsIconic(window.get())) client = WindowView::Read(window.get()).Dimensions();
    }
    if (track_window && frame) {
      sample.Print("before_exit", window.get(), api == L"gl", size, *renderer);
    }
    if (wgl_cds) gl_probe.Finish(sample.display_changes);
    if (vk_fse != Fse::OFF) {
      if (alternate) {
        static_cast<Vulkan*>(alternate.get())->EndFse();
      }
      static_cast<Vulkan*>(renderer.get())->EndFse();
    }
    if (modes.Enabled()) {
      report_mode("before_exit");
      if (exclusive) {
        set_mode(false, "auto_leave");
      }
      renderer.reset();
      // Let the add-on process its deferred restore on the owner thread.
      // Never force the original window placement or a stale monitor mode.
      const auto until = Qpc() + hz / 4;
      for (MSG message{}; Qpc() < until && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);) {
        if (message.message == WM_QUIT) break;
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      client = report_mode("released");
      if (auto_resize_client) size = last_rendered;
    }
    Check(frame > 0, "no frames");
    Check(quit || !idle_probe || idle.phase == 5, "idle probe did not bind or complete both visible recoveries");
    Check(quit || frame > last_event, "scheduled event was not reached");
    Check(quit || abrupt_at == UINT32_MAX, "abrupt exit was not reached");
    const uint64_t count = frame - 1U;
    const auto tail = (count + 99) / 100;
    const auto slower = count - (count * 95 + 99) / 100;
    uint64_t seen = 0;
    uint64_t worst_us = 0;
    uint64_t p95_us = 0;
    for (auto bin = intervals_us.rbegin(); bin != intervals_us.rend(); ++bin) {
      const auto [duration, occurrences] = *bin;
      if (seen < tail) {
        worst_us += std::min<uint64_t>(tail - seen, occurrences) * duration;
      }
      seen += occurrences;
      if (seen > slower) {
        p95_us = duration;
        break;
      }
    }
    std::printf("{\"event\":\"finished\",\"api\":\"%ls\",\"frames\":%u,\"width\":%u,\"height\":%u,"
                "\"client_width\":%u,\"client_height\":%u", api.data(), frame, size.width, size.height, client.width, client.height);
    print_resize_counts();
    if (renderer) {
      renderer->PrintSync();
    }
    if (scene_fields) {
      std::printf(",\"scene_fields_frames\":%u,\"scene_fields_resets\":%u", fields.frames, fields.resets);
    }
    if (depth.enabled) {
      std::printf(",\"depth_draw_frames\":%u,\"depth_generations\":%u", depth_draws, depth_generation);
      if (depth.camera) std::printf(",\"depth_camera_frames\":%u", camera_frames);
      if (depth.action != DepthAction::NONE) std::printf(",\"depth_action_frames\":%u", depth_actions);
      if (depth.ObserveViewport()) std::printf(",\"depth_closing_clears\":%u", closing_clears);
      if (depth.complementary) std::printf(",\"depth_complementary_frames\":%u", complementary_frames);
    }
    if (embedded_fsr2) {
      std::printf(",\"fsr2_frames\":%u,\"fsr2_original\":%u,\"fsr2_changed\":%u,\"fsr2_wrong_groups\":%u,"
                  "\"fsr2_wrong_constants\":%u,\"fsr2_resumed\":%u,\"fsr2_resumed_changed\":%u",
                  fsr2_counts.frames, fsr2_counts.original, fsr2_counts.changed, fsr2_counts.wrong_groups,
                  fsr2_counts.wrong_constants, fsr2_counts.resumed, fsr2_counts.resumed_changed);
      if (fsr2.depth_direction != EmbeddedFsr2::DepthDirection::UNKNOWN) {
        std::printf(",\"fsr2_depth_frames\":%u", fsr2_counts.depth_frames);
      }
      if (fsr2.cut_probe) std::printf(",\"fsr2_cut_probe_frames\":%u", fsr2_counts.cut_probe_frames);
      if (fsr2.scene_hud) std::printf(",\"fsr2_hud_frames\":%u", fsr2_counts.hud_frames);
      if (!fsr2_receipt.empty()) {
        std::printf(",\"fsr2_receipt_frames\":%u,\"fsr2_read_only_frames\":%u,\"fsr2_alias_frames\":%u",
                    fsr2_counts.receipt_frames, fsr2_counts.read_only_frames, fsr2_counts.alias_frames);
      }
      if (!fsr2_snorm.empty()) {
        std::printf(",\"fsr2_snorm_frames\":%u", fsr2_counts.snorm_frames);
      }
    }
    std::printf(",\"occluded\":%u,\"quit\":%u,\"elapsed_s\":%.6f,\"mean_present_call_ms\":%.5f,",
                occluded, static_cast<unsigned>(quit),
                static_cast<double>(previous - start) / hz, 1000.0 * present_sum / hz / frame);
    if (count && worst_us && previous > first) {
      std::printf("\"source_fps\":%.3f,\"p95_interval_ms\":%.3f,\"slowest_one_percent_fps\":%.3f}\n",
                  static_cast<double>(hz) * count / (previous - first),
                  p95_us / 1000.0, 1000000.0 * tail / worst_us);
    } else {
      std::printf("\"source_fps\":null,\"p95_interval_ms\":null,\"slowest_one_percent_fps\":null}\n");
    }
    std::fflush(stdout);
    return (quit ? 2 : 0);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "source fixture: %s\n", error.what());
    return 1;
  }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  __try {
    return RunSource(argc, argv);
  } __except (ReportResetFault(GetExceptionInformation())) {
    return 1;
  }
}
