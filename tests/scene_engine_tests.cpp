/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <type_traits>

#include "temporal/scene_engine_runtime.hpp"
#include "temporal/scene_unity_input.hpp"
#include "third_party/mfg-unlocker/source/native/scene_feed/dunia_policy.h"

namespace {

namespace engine = renodx::addons::dlss5::scene_feed::engine;
namespace probe = engine::internal;
using engine::Confidence;
using engine::Family;
using engine::Id;
using probe::Observation;
using probe::Place;
static_assert(std::is_trivially_copyable_v<engine::Result>);
// A cache can now own an asynchronous result. The published value stays POD.
static_assert(std::is_nothrow_move_constructible_v<engine::Cache>);

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void CheckVersionResource() {
  constexpr wchar_t KEY[] = L"VS_VERSION_INFO";
  std::array<uint8_t, 40 + sizeof(VS_FIXEDFILEINFO)> bytes{};
  const WORD header[]{static_cast<WORD>(bytes.size()), sizeof(VS_FIXEDFILEINFO), 0};
  const VS_FIXEDFILEINFO version{
      .dwSignature = VS_FFI_SIGNATURE, .dwFileVersionMS = MAKELONG(27, 4), .dwFileVersionLS = MAKELONG(0, 2)};
  std::memcpy(bytes.data(), header, sizeof(header));
  std::memcpy(bytes.data() + sizeof(header), KEY, sizeof(KEY));
  std::memcpy(bytes.data() + 40, &version, sizeof(version));
  Check(probe::FileVersion(bytes) == "4.27.2.0", "fixed version");
  for (size_t size = 0; size < bytes.size(); ++size) {
    Check(probe::FileVersion({bytes.data(), size}).empty(), "partial version");
  }
  for (size_t invalid : {0, 2, 4, 6, 40}) {
    bytes[invalid] ^= 1;
    Check(probe::FileVersion(bytes).empty(), "malformed version");
    bytes[invalid] ^= 1;
  }
}

void CheckDirectories() {
  namespace layout = probe::layout;
  using Folder = layout::Folder;
  const auto inspect = [](std::vector<std::string> files, std::vector<std::string> root,
                          std::vector<std::string> managed = {}) {
    Observation observation;
    const std::wstring image = LR"(Q:\Synthetic\Example\bin\x64\Sample.exe)";
    probe::AddExecutable(observation, image);
    layout::GatherLayout(observation, image, [&](const std::wstring& dir) {
      if (dir == LR"(Q:\Synthetic\Example\bin\x64)") return Folder{true, files};
      if (dir == LR"(Q:\Synthetic\Example)") return Folder{true, root};
      if (!managed.empty()) {
        if (dir == LR"(Q:\Synthetic\Example\bin\x64\Sample_Data)") {
          return Folder{true, {"globalgamemanagers", "managed\\"}};
        }
        if (dir == LR"(Q:\Synthetic\Example\bin\x64\Sample_Data\Managed)") return Folder{true, managed};
      }
      return Folder{};
    });
    return probe::Classify(observation, true);
  };
  Check(layout::Root(LR"(Q:\Library\common\Game)") == LR"(Q:\Library\common\Game)", "never scan the library's common directory");
  Check(inspect({"stage.bdt", "stage.bhd"}, {}).VerifiedFamily() == Family::eFromSoftware, "FromSoftware archives");
  Check(inspect({"fc_m64.dll"}, {"data_final\\"}).VerifiedFamily() == Family::eDunia, "Dunia parent root");
  Check(inspect({"items.ccc", "sample_default.ini"}, {}).VerifiedFamily() == Family::eCreation, "Creation directory");
  Check(inspect({"fc_m64.dll"}, {}).VerifiedFamily() == Family::eNone, "one directory signature remains provisional");
  Check(inspect({"stage.bdt", "stage.bhd", "other.ccc"}, {}).VerifiedFamily() == Family::eNone,
        "competing engines do not supply an encoding hint");
  Check(inspect({"sample_data\\"}, {}, {"assembly-csharp.dll"}).VerifiedFamily() == Family::eUnityBuiltIn, "Unity built-in");
  for (const auto* runtime : {"unity.renderpipelines.highdefinition.runtime.dll", "unity.renderpipelines.universal.runtime.dll"}) {
    Check(inspect({"sample_data\\"}, {}, {runtime}).VerifiedFamily() == Family::eNone, "SRP is not built-in");
  }
  Check(inspect({"sample_data\\", "gameassembly.dll"}, {}, {"assembly-csharp.dll"}).VerifiedFamily() == Family::eNone,
        "IL2CPP deployment does not prove a managed pipeline");
}

void CheckWindowCache() {
  // A message-only window belongs to this test process and never appears on
  // the desktop. A title is unnecessary for both creation and identification.
  WNDCLASSW descriptor{};
  descriptor.lpfnWndProc = DefWindowProcW;
  descriptor.hInstance = GetModuleHandleW(nullptr);
  descriptor.lpszClassName = L"UnrealWindow";
  const auto atom = RegisterClassW(&descriptor);
  Check(atom != 0, "register local class");
  const auto window = CreateWindowExW(0, descriptor.lpszClassName, nullptr, 0, 0, 0, 0, 0,
                                      HWND_MESSAGE, nullptr, descriptor.hInstance, nullptr);
  Check(window != nullptr, "create message window");
  Observation observed;
  probe::AddWindow(observed, GetDesktopWindow());
  Check(observed[Place::eWindow].empty(), "ignore foreign window");
  probe::AddWindow(observed, window);
  Check(observed[Place::eWindow].size() == 1 && observed[Place::eWindow][0] == "unrealwindow", "local class");
  engine::Cache cache;
  Check(cache.Get(0, window) == engine::Result{}, "no device");
  const auto local = cache.Get(1, window);
  Check(local.modules_complete && local.id == Id::UNREAL && local == cache.Get(1, window), "current process and cache");
  const auto headless = cache.Get(1, nullptr);
  Check(headless.modules_complete && headless.score < local.score, "window identity change");
  Check(cache.Get(1, window) == local, "window reacquisition");
  Check(DestroyWindow(window) && UnregisterClassW(descriptor.lpszClassName, descriptor.hInstance), "release window");
  Check(cache.Get(2, window) == headless, "new device ignores a stale window");
  cache.Reset();
  Check(cache.Get(1, window) == headless, "output lifecycle reset");
}

void CheckUnityClient() {
  // Use our own ordinary USER32 import as the player. The windows are
  // hidden and the tests neither move the real pointer nor send input.
  const auto window = CreateWindowExW(0, L"STATIC", nullptr, WS_POPUP, 51, 73, 3840, 2160,
                                      nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  const auto other = CreateWindowExW(0, L"STATIC", nullptr, WS_POPUP, 15, 37, 512, 512,
                                     nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  Check(window && other, "hidden input test windows");
  const auto point = [](HWND target, LONG x, LONG y, LONG expected_x, LONG expected_y) {
    POINT message{x, y};
    Check(ClientToScreen(target, &message), "message enters Unity in screen coordinates");
    auto host = message;
    Check(probe::OriginalScreenToClient()(target, &host) && host.x == x && host.y == y, "unmodified host coordinates");
    Check(ScreenToClient(target, &message) && message.x == expected_x && message.y == expected_y, "player coordinates");
  };
  engine::ScreenFrame frame{.window = window, .width = 3840, .height = 2160, .output_width = 3840,
                            .output_height = 2160, .ratio = 6667, .sr = true, .independent = true, .native_frontend = true};
  probe::SourceSize source;
  constexpr auto width_key = L"Screenmanager Resolution Width_h182942802";
  constexpr auto height_key = "Screenmanager Resolution Height_h2627697771";
  source.Posted(frame, 2560, 1440);
  probe::FollowUnityClient(frame, source);
  Check(probe::UnityDisplaySetting(width_key, 2560) == 2560, "a posted request is not a display change");
  point(window, 570, 975, 570, 975);
  frame.width = 2560;
  frame.height = 1440;
  source.Observe(frame);
  frame.native_frontend = false;
  probe::FollowUnityClient(frame, source);
  point(window, 570, 975, 570, 975);
  frame.native_frontend = true;
  probe::FollowUnityClient(frame, source);
  Check(probe::UnityDisplaySetting(width_key, 2560) == 3840 && probe::UnityDisplaySetting(height_key, 1440) == 2160,
        "the engine saves its original display extent instead of the temporary rendering size");
  Check(probe::UnityDisplaySetting(width_key, 1920) == 1920 && probe::UnityDisplaySetting("OtherSetting", 1440) == 1440,
        "player changes and unrelated settings pass through");
  point(window, 570, 975, 380, 650);
  point(other, 90, 99, 90, 99);
  point(window, -1, -1, -1, -1);
  point(window, 3839, 2159, 2559, 1439);
  point(window, 3840, 2160, 2560, 1440);
  Check(SetWindowPos(window, nullptr, 89, 125, 3200, 2160, SWP_NOZORDER | SWP_NOACTIVATE), "resize the real client");
  point(window, 1600, 1080, 1280, 720);
  Check(SetWindowPos(window, nullptr, 51, 73, 3840, 2160, SWP_NOZORDER | SWP_NOACTIVATE), "restore the real client");
  source.Posted(frame, 1920, 1080);
  probe::FollowUnityClient(frame, source);
  point(window, 570, 975, 380, 650);
  frame.width = 1920;
  frame.height = 1080;
  source.Observe(frame);
  probe::FollowUnityClient(frame, source);
  Check(probe::UnityDisplaySetting(width_key, 1920) == 3840 && probe::UnityDisplaySetting(height_key, 1080) == 2160
            && probe::UnityDisplaySetting(width_key, 2560) == 2560,
        "a second quality uses the original display size and releases the previous extent");
  point(window, 3839, 2159, 1919, 1079);
  frame.width = frame.output_width;
  frame.height = frame.output_height;
  probe::FollowUnityClient(frame, source);
  point(window, 570, 975, 570, 975);
  frame.width = 1920;
  frame.height = 1080;
  probe::FollowUnityClient(frame, source);
  point(window, 1920, 1080, 960, 540);
  probe::FollowUnityClient({}, {});
  Check(probe::UnityDisplaySetting(width_key, 1920) == 1920, "releasing the temporary display size restores ordinary writes");
  point(window, 570, 975, 570, 975);
  Check(renodx::addons::dlss5::bridge::wgl_host::Imports::Binds(GetModuleHandleW(nullptr), "USER32.dll", "ScreenToClient",
                                                               GetModuleHandleW(L"user32.dll")), "release player import");
  Check(DestroyWindow(other) && DestroyWindow(window), "release input windows");
}

}  // namespace

int main() try {
  engine::ScreenFrame frame{.sequence = 1, .width = 1920, .height = 1080, .output_width = 1920, .output_height = 1080,
                            .ratio = 6667, .sr = true};
  Check(!frame.StartSourceScale(), "direct passes do not resize the source");
  frame.independent = true;
  Check(frame.StartSourceScale() && !frame.delivered, "explicit lower request can start before 1:1 delivery");
  frame.automatic = true;
  Check(frame.StartSourceScale(), "an available ratio can start at 1:1 before an SR receipt");
  frame.width = 1280;
  frame.height = 720;
  Check(!frame.StartSourceScale(), "automatic source preserves the game's lower setting");
  frame.width = 1920;
  frame.height = 1080;
  auto reduced_source = frame;
  probe::SourceSize sizes;
  sizes.Posted(frame, 1280, 720, 2);
  struct Screen {
    uint32_t calls, width, height;
    int beforeWidth, beforeHeight;
    const char* why = "";
    int screenWidth = -1, screenHeight = -1;
  };
  sizes.UnityScreen(Screen{3, 1280, 720, 1920, 1080}, reduced_source);
  reduced_source.width = 1280;
  reduced_source.height = 720;
  sizes.Observe(reduced_source);
  sizes.Posted(reduced_source, 960, 540, 3);
  sizes.UnityScreen(Screen{3, 960, 540, 1280, 720, "windowed"}, reduced_source);
  Check(sizes.Owns(reduced_source), "a refused next size cannot discard the one still in effect");
  sizes.UnityScreen(Screen{4, 960, 540, 1280, 720}, reduced_source);
  reduced_source.width = 960;
  reduced_source.height = 540;
  sizes.Observe(reduced_source);
  Check(sizes.Owns(reduced_source) && sizes.original.width == 1920 && sizes.original.height == 1080,
        "restore the player's original size across changes of quality");
  reduced_source.width = 1440;
  reduced_source.height = 810;
  Check(!sizes.Owns(reduced_source), "do not replace a subsequent game-side change");
  sizes.Posted(reduced_source, 1920, 1080, 4);
  sizes.Observe(frame);
  Check(!sizes.Owns(frame), "a return to the original size needs no second resize");
  sizes = {};
  sizes.Posted(frame, 960, 540, 4);
  sizes.UnityScreen(Screen{5, 960, 540, 1600, 900}, reduced_source);
  Check(sizes.Owns(frame) && sizes.original.width == 1600, "Unity can keep its swap chain at the window's size");
  auto native4k = frame;
  native4k.width = native4k.output_width = 3840;
  native4k.height = native4k.output_height = 2160;
  auto rounded4k = native4k;
  rounded4k.width = 2560;
  rounded4k.height = 1440;
  sizes = {};
  sizes.Posted(native4k, 2573, 1447, 5);
  sizes.UnityScreen(Screen{6, 2573, 1447, 3840, 2160, "", 3840, 2160}, native4k);
  Check(!sizes.Current(rounded4k), "the successful request alone does not identify a rounded GPU extent");
  sizes.UnityScreen(Screen{6, 0, 0, 3840, 2160, "", 2560, 1440}, rounded4k);
  Check(sizes.Current(rounded4k) && sizes.Owns(rounded4k) && sizes.original.width == 3840,
        "Unity and the actual current source agree on a rounded size; restore the original");
  uint32_t listed[]{sizes.applied.width, sizes.applied.height};
  ::scene_feed::live_policy::ResolutionInputs accepted_size{
      .mode = ::scene_feed::live_policy::DlssModeForScale(.67), .scale = .67, .bridged = true,
      .atWindow = true, .dlss = true, .engine = true, .gameWidth = 2560, .gameHeight = 1440,
      .windowWidth = 3840, .windowHeight = 2160, .listed = listed, .listedCount = 1};
  const auto accepted_step = ::scene_feed::live_policy::PlanResolution(accepted_size);
  Check(!accepted_step.ask && accepted_step.width == 2560 && accepted_step.height == 1440,
        "keep Unity's actual supported size rather than retry the ideal extent");
  rounded4k.width = 1920;
  rounded4k.height = 1080;
  sizes.UnityScreen(Screen{6, 0, 0, 3840, 2160, "", 1920, 1080}, rounded4k);
  Check(!sizes.Owns(rounded4k), "a subsequent user or game resize is not ours");
  native4k.native_frontend = rounded4k.native_frontend = true;
  rounded4k.width = 2560;
  rounded4k.height = 1440;
  sizes = {};
  sizes.Posted(native4k, 2573, 1447, 7);
  sizes.UnityScreen(Screen{8, 2573, 1447, 3840, 2160, "", 3840, 2160}, native4k);
  Check(!sizes.Current(rounded4k), "an accepted request is not yet an application resize");
  sizes.UnityScreen(Screen{8, 2573, 1447, 3840, 2160, "", 3840, 2160}, rounded4k);
  Check(sizes.Current(rounded4k) && sizes.Owns(rounded4k),
        "the actual independent application buffer supplies its rounded extent even if Unity reports the display size");
  sizes.Posted(rounded4k, 3840, 2160, 8);
  Check(sizes.Owns(rounded4k), "the pending native-size request preserves the currently owned lower size");
  sizes.Observe(native4k);
  Check(!sizes.Owns(native4k), "a real native-size application resize finishes restoration");
  probe::UnityScale urp;
  Check(urp.Update(frame, .58f, true, 0.f, false, true) == 0.f,
        "no camera reduction when only final color can be relayed");
  auto camera = frame;
  camera.independent = false;
  camera.scale_draw = true;
  Check(urp.Update(camera, .58f, true, 0.f, false, true) == .58f && !urp.draw_width,
        "ask URP before successful SR, do not advertise unverified draw size");
  camera.scene_width = 1113;
  camera.scene_height = 626;
  Check(urp.Update(camera, .58f, true, .58f, true, true) == .58f && urp.draw_width == 1113 && urp.draw_height == 626,
        "URP uses the real truncated camera extent");
  for (uint32_t i = 0; i < urp.recovery.kMissingFrames; ++i) urp.Update(camera, .58f, true, .58f, true, true);
  Check(urp.recovery.blocked && !urp.draw_width && urp.Update(camera, .58f, true, 0.f, false, true) == 0.f,
        "URP restores and does not reapply an unsupported extent");
  Check(urp.Update(camera, .5f, true, 0.f, false, true) == .5f, "another ratio can recover");
  auto existing = probe::UnityScale{};
  for (uint32_t n = 0; n <= existing.own.kSteady; ++n) {
    Check(existing.Update(camera, .5f, true, 0.f, false, true) == 0.f, "respect the existing lower camera");
  }
  Check(existing.draw_width == 1113 && existing.draw_height == 626, "use the game's real smaller extent");
  frame.automatic = false;
  frame.ratio = 10000;
  Check(!frame.StartSourceScale(), "DLAA leaves a native-sized source alone");
  frame.width = 1280;
  frame.height = 720;
  Check(frame.StartSourceScale() && !frame.delivered, "DLAA can return from a lower source before its first delivery");
  frame.automatic = true;
  Check(!frame.StartSourceScale(), "an automatic quality request leaves the game's ratio alone");
  frame.automatic = false;
  frame.width = frame.output_width;
  frame.height = frame.output_height;
  frame.ratio = 6667;
  frame.independent = false;
  const auto check_preparation = [&](auto latch) {
    auto stage = frame;
    bool preparing = false;
    Check(!probe::UpdateScale(latch, stage, false, true, preparing) && !preparing, "no available scale controller");
    Check(!probe::UpdateScale(latch, stage, true, true, preparing) && preparing, "start at the game's size");
    stage.delivered = true;
    for (uint32_t i = 1; i < latch.kTaken; ++i) {
      Check(!probe::UpdateScale(latch, stage, true, true, preparing) && preparing, "wait for actual TAA replacements");
    }
    Check(probe::UpdateScale(latch, stage, true, true, preparing) && !preparing, "switch to the requested size");
    stage.delivered = false;
    for (uint32_t i = 0; i <= latch.kIdle; ++i) probe::UpdateScale(latch, stage, true, true, preparing);
    Check(!latch.on, "unavailable upscaling gives the game its size back");
    stage.automatic = true;
    Check(!probe::UpdateScale(latch, stage, true, true, preparing) && !preparing, "auto uses normal input policy");
  };
  check_preparation(::scene_feed::live_policy::ScaleWhileTaken{});
  check_preparation(::scene_feed::dunia_policy::ScaleLatch{});
  probe::UnrealOutput output;
  auto reduced = frame;
  reduced.width = 1480;
  reduced.height = 832;
  reduced.d3d12 = reduced.automatic = reduced.scene_depth = reduced.taa_at_scene_size = true;
  for (uint32_t i = 0; i < output.activation.kSeen; ++i) output.Update(reduced, 77.f);
  Check(output.activation.on && reduced.GameScale(), "UE asks for a window-sized pass at the game's own ratio");
  reduced.taa_at_scene_size = false;
  reduced.scene_depth = false;
  for (uint32_t i = 0; i < output.activation.kMissed; ++i) output.Update(reduced, 77.f);
  Check(output.activation.on, "menus do not consume the recovery budget");
  reduced.scene_depth = true;
  for (uint32_t i = 0; i < output.activation.kMissed; ++i) output.Update(reduced, 77.f);
  Check(!output.activation.on, "restore the game's TAA setting when no replacement follows");
  probe::UnrealRatio lease;
  auto unreal11 = frame;
  unreal11.d3d12 = false;
  unreal11.width = unreal11.output_width = 3840;
  unreal11.height = unreal11.output_height = 2160;
  unreal11.ratio = 6700;
  unreal11.sequence = 72;
  namespace unreal_policy = ::scene_feed::live_policy;
  unreal_policy::ConsoleOverride percentage;
  constexpr uint32_t native = std::bit_cast<uint32_t>(100.f);
  constexpr uint32_t wanted = std::bit_cast<uint32_t>(67.f);
  constexpr uint32_t changed = std::bit_cast<uint32_t>(82.f);
  uint32_t value = native;
  const auto exchange = [&](uint32_t expected, uint32_t desired) {
    if (value != expected) return false;
    value = desired;
    return true;
  };
  const auto request = [&](bool asked) {
    const float percent = std::bit_cast<float>(value);
    return percentage.Update(lease.Update(unreal11, asked, unreal_policy::ScreenPercentageFits(
        percent, unreal11.width, unreal11.output_width)), value, wanted, exchange);
  };
  Check(request(true) && value == wanted && percentage.owned, "DX11 requests the selected size before the first replacement");
  unreal11.width = 2573;
  unreal11.height = 1448;
  unreal11.delivered = true;
  for (uint32_t i = 0; i < 239; ++i) {
    ++unreal11.sequence;
    Check(request(true), "maintain the recognized render size on successful frames");
  }
  Check(unreal11.sequence == 311, "matching last successful render sequence");
  unreal11.delivered = false;
  unreal11.width = unreal11.height = 0;
  unreal11.sequence += unreal_policy::UnrealScale::kHold + 1;
  Check(request(true) && value == wanted, "loading without SR does not release the requested DX11 size");
  value = native;  // The game wrote its own size as the next scene loaded.
  unreal11.width = unreal11.output_width;
  unreal11.height = unreal11.output_height;
  ++unreal11.sequence;
  Check(request(true) && value == wanted && percentage.owned, "reapply after a game write without requiring SR at the wrong extent");
  Check(request(false) && value == native && !percentage.owned, "release restores the real game setting");
  value = wanted;
  Check(request(true) && !percentage.owned && request(false) && value == wanted, "the game's same percentage is never claimed");
  value = native;
  Check(request(true) && percentage.owned, "explicit mode may retake its selected size");
  value = changed;
  Check(request(true) && value == wanted && request(false) && value == changed, "restore the new game setting rather than the old one");

  probe::UnrealRatio lease12;
  auto unreal12 = frame;
  unreal12.d3d12 = unreal12.delivered = true;
  for (uint32_t i = 1; i <= lease12.hold.kTaken; ++i) {
    unreal12.sequence = i;
    Check(lease12.Update(unreal12, true, true) == (i == lease12.hold.kTaken),
          "DX12 waits for actual replacements before changing the size");
  }
  unreal12.delivered = false;
  unreal12.sequence += lease12.hold.kHold + 1;
  Check(!lease12.Update(unreal12, true, true), "a failed DX12 pass gives the game's size back");
  ++unreal12.sequence;
  Check(!lease12.Update(unreal12, true, true), "a failed DX12 trial does not restart each Present");
  unreal12.delivered = true;
  for (uint32_t n = 0; n < lease12.hold.kTaken; ++n) {
    ++unreal12.sequence;
    lease12.Update(unreal12, true, true);
  }
  Check(lease12.hold.on && !lease12.Update(unreal12, false, true), "DX12 deliveries recover and disabling releases");
  frame.automatic = frame.delivered = true;
  namespace policy = ::scene_feed::live_policy;
  using Event = policy::SceneEventStep;
  engine::internal::SceneEvent event;
  Check(event.Plan(true, false, 1, 0, 0) == Event::eNothing, "hold a Unity event while the game loads");
  Check(event.Plan(true, false, 3000, 3000, 0) == Event::eOn, "ask the main camera after steady presents");
  event.Asked(true);
  Check(event.Plan(true, false, 6000, 6000, 1) == Event::eNothing, "a live event keeps its existing buffer");
  Check(event.Plan(true, false, 8100, 8100, 1) == Event::eOn, "reattach after the camera changes");
  event.Asked(true);
  Check(event.Plan(false, false, 8101, 0, 1) == Event::eOff, "withdraw even during a hitch");
  event.Asked(false);
  Check(event.Plan(false, false, 8102, 0, 1) == Event::eNothing, "no repeated detach");
  Check(frame.NeedsUnityVectors(), "an active Unity pass keeps its vector producer");
  frame.width = 1280;
  frame.height = 720;
  Check(frame.GameScale(), "existing game scale survives automatic mode");
  frame.delivered = false;
  Check(!frame.NeedsUnityVectors() && !lease.Update(frame, !frame.GameScale(), true), "keep the game's automatic size");
  frame.width = frame.output_width;
  frame.height = frame.output_height;
  Check(lease.Update(frame, true, true), "an eligible UE4 pass can request the preset before an SR receipt");
  for (const auto& entry : engine::fingerprint::kEngineNames) {
    const auto id = probe::Token(entry.key);
    Check(id != Id::UNKNOWN && std::string_view(engine::Name(id)) == entry.key, "stable engine token");
  }
  Check(probe::Token("arbitrary") == Id::UNKNOWN && std::string_view(engine::Name(static_cast<Id>(255))) == "unknown",
        "unclassified names stay private");
  CheckVersionResource();
  CheckDirectories();
  Observation game;
  game.fileVersion = "5.4.4.0";
  probe::AddExecutable(game, LR"(Q:\Synthetic\Binaries\NotTheParent\Bin\Example.exe)");
  Check(probe::Classify(game, true).id == Id::UNKNOWN, "file version alone cannot identify an engine");
  game = {};
  probe::AddExecutable(game, LR"(Q:\Synthetic\BinaRIES\Win64\Example-Win64-Shipping.exe)");
  game.fileVersion = "4.27.2.0";
  const auto ue4 = probe::Classify(game, true);
  Check(ue4.id == Id::UNREAL && ue4.confidence == Confidence::eKnown && ue4.family == Family::eUnreal4
        && ue4.major == 4 && ue4.minor == 27 && ue4.score == 4 && ue4.strong == 2 && !ue4.weak
        && !ue4.ambiguous && !ue4.ContradictsUe4(), "UE4 layout, executable and version");
  game.fileVersion = "5.0.0.0";
  const auto generic = probe::Classify(game, true);
  Check(generic.family == Family::eUnreal && !generic.major && !generic.ContradictsUe4(), "unknown Unreal generation");
  game.fileVersion = "5.4.4.0";
  const auto ue5 = probe::Classify(game, true);
  Check(ue5.family == Family::eUnreal5 && ue5.major == 5 && ue5.minor == 4 && ue5.ContradictsUe4()
        && !probe::Classify(game, false).ContradictsUe4(), "known UE5 and incomplete module snapshot");
  game[Place::eModule] = {"unityplayer.dll"};
  const auto mixed = probe::Classify(game, true);
  Check(mixed.id == Id::UNREAL && mixed.runner_up == Id::UNITY && mixed.runner_up_score == 2
        && mixed.ambiguous && !mixed.ContradictsUe4(), "strong competing signal survives a lower score");
  game = {};
  game[Place::eModule] = {"unityplayer.dll", "gameassembly.dll", "unityplayer.dll"};
  const auto unity = probe::Classify(game, true);
  Check(unity.id == Id::UNITY && unity.confidence == Confidence::eLikely && unity.score == 2 && unity.strong == 1
        && unity.family == Family::eNone && !unity.ContradictsUe4(), "Unity module does not prove a pipeline");
  game[Place::eWindow] = {"unrealwindow"};
  const auto tie = probe::Classify(game, true);
  Check(tie.ambiguous && tie.score == tie.runner_up_score && !tie.ContradictsUe4(), "equal engine scores");
  game = {};
  game[Place::eModule] = {"tier0.dll"};
  Check(probe::Classify(game, true).confidence == Confidence::eNone, "weak evidence alone");
  game[Place::eModule].push_back("engine.dll");
  game[Place::eModule].push_back("materialsystem_dx11.dll");
  const auto source = probe::Classify(game, true);
  Check(source.id == Id::SOURCE && source.strong == 1 && source.weak == 1 && source.score == 3
        && source.family == Family::eRespawn && source.ContradictsUe4(), "upstream family selection");
  CheckWindowCache();
  CheckUnityClient();
  std::printf("NR_RELEASE_PARITY scene-engine identify ue4=%u.%u ue5=%u.%u unity=%s competing=%d veto=%d\n",
              static_cast<unsigned>(ue4.major), static_cast<unsigned>(ue4.minor),
              static_cast<unsigned>(ue5.major), static_cast<unsigned>(ue5.minor),
              engine::ConfidenceName(unity.confidence), mixed.ambiguous, ue5.ContradictsUe4());
  std::puts("PASS scene-engine");
#if defined(NR_NEXUS_DEV_CONTROL)
  std::puts("PASS scene-engine dev=1");
#else
  std::puts("PASS scene-engine dev=0");
#endif
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "FAIL scene-engine: %s\n", error.what());
  return 1;
}
