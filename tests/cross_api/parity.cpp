/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <cstdio>
#include <cstdlib>

#include "../../bridge/carrier_environment.hpp"
#include "../../bridge/carrier_latency.hpp"
#include "../../bridge/display.hpp"
#include "../../bridge/dx9.hpp"
#include "../../bridge/dx10.hpp"
#include "../../bridge/gl.hpp"
#include "../../bridge/output_ready.hpp"
#include "../../bridge/output_request.hpp"
#include "../../bridge/vulkan.hpp"
#include "parity_receipt.hpp"

namespace {
// The real carrier export and consumer run in this fixture. Only the HWND
// owner lookup is synthetic, so no source window or desktop is required.
DWORD FixtureWindowThread(HWND window, DWORD* pid) {
  switch (reinterpret_cast<uintptr_t>(window)) {
    case 41: *pid = 17; return 1;
    case 42:
    case 43: *pid = GetCurrentProcessId(); return 2;
    default: return 0;
  }
}
}  // namespace

#define GetWindowThreadProcessId FixtureWindowThread
#include "../../bridge/identity.hpp"
#undef GetWindowThreadProcessId
#include "../../bridge/depth_delivery.hpp"

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
using bridge::Owner;
using reshade::api::device_api;

void Check(bool valid, const char* reason) {
  if (!valid) {
    std::fprintf(stderr, "Bridge verification failed: %s\n", reason);
    std::exit(1);
  }
}

void CheckOutputReveal() {
  using namespace renodx::addons::dlss5::temporal_backend;
  bridge::PresentedImage image;
  Check(!image.Fresh(1) && !image.Hold(1, 0), "never hold an uninitialized image");
  image = {.time = 10, .sequence = 0x100000001};
  Check(image.Fresh(259) && !image.Fresh(260), "ordinary frame freshness");
  Check(!image.Hold(260, 1) && !image.Hold(265, 0x100000002), "all sequence bits must match before idle");
  image = {.time = 10, .sequence = 41};
  Check(image.Hold(210, 41) && image.Hold(265, 42), "new source wakes just after frame expiry");
  image = {.time = 10, .sequence = 43};
  Check(image.Hold(260, image.sequence) && image.Hold(1600, image.sequence), "keep output across a loading pause");
  Check(image.Hold(1700, image.sequence + 1) && !image.Hold(1850, image.sequence + 2),
        "new work can resume, not renew a stalled output");
  Check(!image.Hold(2010, image.sequence), "an idle source cannot mask the game indefinitely");
  image = {.time = 2100};
  Check(!image.Hold(2350, 0), "redraw or resize cannot renew an old game frame");
  struct Chain {
    dlss_mfg::LiveRateStatus rate{};
    VfgStatusDxgi model{};
    bool has_model = false;
    HRESULT status = S_OK;
    unsigned reads = 0;
    HRESULT GetPrivateData(REFGUID key, UINT* size, void* value) {
      ++reads;
      if (key == NVIDIA_VFG_STATUS_DXGI) {
        Check(*size == sizeof(model), "read the physical VFG status");
        if (!has_model) return DXGI_ERROR_NOT_FOUND;
        *static_cast<VfgStatusDxgi*>(value) = model;
        return S_OK;
      }
      Check(key == dlss_mfg::LIVE_RATE_DXGI && *size == sizeof(rate), "read the new chain's live rate");
      *static_cast<decltype(rate)*>(value) = rate;
      return status;
    }
  } chain;
  bridge::OutputReveal reveal;
  chain.status = DXGI_ERROR_NOT_FOUND;
  Check(reveal.Ready(&chain, 1, 9) && reveal.Ready(&chain, 10, 18) && chain.reads == 1,
        "ordinary output has no steady state read");
  reveal = {};
  chain.status = S_OK;
  chain.rate.submitted = 2;
  Check(!reveal.Ready(&chain, 100, 460) && !reveal.Ready(&chain, 480, 495),
        "cold base and submission do not expose the chain");
  chain.rate.delivered = 2;
  Check(!reveal.Ready(&chain, 500, 3900) && reveal.Ready(&chain, 3901, 3917),
        "replace a stale image after the first evaluation");
  reveal = {};
  chain.rate.delivered = 1;
  Check(reveal.Ready(&chain, 4000, 4010), "dynamic base-only delivery can start");
  reveal = {};
  chain.rate = {.refused = 1};
  Check(reveal.Ready(&chain, 4020, 4021), "a refused request does not stall fallback");
  reveal = {};
  chain.rate = {};
  Check(!reveal.Ready(&chain, 5000, 5001) && reveal.Ready(&chain, 5300, 5301), "startup deadline");
  reveal = {};
  for (unsigned frame = 1; frame <= 8; ++frame) {
    Check(reveal.Ready(&chain, frame, frame) == (frame == 8), "startup frame bound");
  }
  reveal = {};
  chain.has_model = true;
  chain.model.availability = VfgAvailability::WARMING;
  for (unsigned frame = 0; frame < 125; ++frame) {
    chain.model.generation = 1 + frame / 50;
    Check(!reveal.Ready(&chain, frame * 16, frame * 16 + 2), "show the source while VFG loads");
  }
  chain.model.availability = VfgAvailability::READY;
  Check(!reveal.Ready(&chain, 2000, 2002), "ready is not a delivered group");
  chain.rate.delivered = 2;
  Check(reveal.Ready(&chain, 2016, 2085), "show first confirmed VFG group");
  const auto reads = chain.reads;
  Check(reveal.Ready(&chain, 2100, 2102) && chain.reads == reads, "no steady VFG polling");
  reveal = {};
  chain.rate = {};
  chain.model.availability = VfgAvailability::WARMING;
  Check(!reveal.Ready(&chain, 1, 2), "cold VFG deadline starts on first success");
  ++chain.model.generation;
  Check(!reveal.Ready(&chain, 2997, 2999) && reveal.Ready(&chain, 3000, 3002),
        "new VFG generations do not extend startup indefinitely");
  reveal = {};
  Check(!reveal.Ready(&chain, 1, 2), "observe warming before failure");
  chain.model.availability = VfgAvailability::MODEL_LOAD_FAILED;
  Check(reveal.Ready(&chain, 10, 12), "failed VFG falls back immediately");
  reveal = {};
  chain.model.availability = VfgAvailability::WARMING;
  chain.rate.delivered = 1;
  Check(reveal.Ready(&chain, 12, 13), "a confirmed 1x group ends warmup");
}

void CheckOutputChanges() {
  struct Chain {
    UINT value = 1, writes = 0;
    bool writable = true, readable = true;
    uint64_t owner = bridge::CARRIER_PHYSICAL_LATENCY;
    bool valid_owner = true;
    HRESULT GetPrivateData(REFGUID name, UINT* size, void* data) {
      if (name != bridge::CARRIER_LATENCY_OWNER_DXGI || !valid_owner) return E_NOINTERFACE;
      if (*size != sizeof(owner)) return E_INVALIDARG;
      std::memcpy(data, &owner, sizeof(owner));
      return S_OK;
    }
    HRESULT SetMaximumFrameLatency(UINT limit) {
      ++writes;
      if (!writable) return E_ACCESSDENIED;
      value = limit;
      return S_OK;
    }
    HRESULT GetMaximumFrameLatency(UINT* result) {
      if (!readable) return E_FAIL;
      *result = value;
      return S_OK;
    }
  } queue;
  bridge::CarrierLatencyBinding binding;
  Check(binding.Rebind(bridge::CARRIER_PHYSICAL_LATENCY) && binding.UsesWaitable()
            && !binding.Rebind(bridge::CARRIER_PHYSICAL_LATENCY), "bind ordinary application capacity only once");
  queue.owner = 1;
  Check(binding.Rebind(bridge::ReadCarrierLatencyOwner(&queue)) && binding.UsesWaitable()
            && !binding.Rebind(bridge::ReadCarrierLatencyOwner(&queue)), "direct SDK application capacity owns a separate generation");
  queue.owner = bridge::CARRIER_LATENCY_HANDOFF;
  Check(binding.Rebind(bridge::ReadCarrierLatencyOwner(&queue)) && !binding.UsesWaitable()
            && !binding.Rebind(bridge::CARRIER_LATENCY_HANDOFF), "handoff must not reserve the previous application's waitable");
  queue.owner = 2;
  Check(binding.Rebind(bridge::ReadCarrierLatencyOwner(&queue)) && binding.UsesWaitable() && binding.Rebind(2, true),
        "fresh SDK generations and resize replace admission");
  queue.valid_owner = false;
  Check(binding.Rebind(bridge::ReadCarrierLatencyOwner(&queue)) && binding.UsesWaitable()
            && binding.owner == bridge::CARRIER_PHYSICAL_LATENCY, "an ordinary output has no SDK routing property");
  bridge::OutputQueueLimit limit;
  Check(!limit.Apply(&queue, 3) && !queue.writes, "refuse an unsupported queue depth");
  Check(limit.Apply(&queue, 1) == 1 && limit.Apply(&queue, 2) == 2 && limit.Apply(&queue, 2) == 2
            && queue.writes == 2, "live application queue change without a steady-state DXGI write");
  queue.writable = false;
  Check(limit.Apply(&queue, 1) == 2 && limit.Apply(&queue, 1) == 2 && queue.writes == 3,
        "a refusal keeps the actual value and does not retry on every frame");
  Check(limit.CanPresent(true, 1), "refusal does not consume a permit");
  queue.writable = true;
  Check(limit.Apply(&queue, 2) == 2 && limit.Apply(&queue, 1) == 1 && !limit.CanPresent(false, 4)
            && !limit.CanPresent(true, 5) && !limit.CanPresent(false, 7) && limit.WaitTimeout(8, 50) == 47
            && limit.Apply(&queue, 2) == 1 && limit.CanPresent(true, 14) && limit.CanPresent(true, 15),
        "retire just one outstanding signal, including across a rapid toggle");
  Check(limit.Apply(&queue, 2) == 2 && limit.Apply(&queue, 1) == 1 && !limit.CanPresent(true, 21)
            && limit.Apply(&queue, 1, true) == 1 && !limit.CanPresent(false, 70)
            && limit.CanPresent(false, 71) && !limit.CanPresent(false, 72),
        "recover the held permit once when DXGI already reclaimed the excess");
  limit = {};
  queue.readable = false;
  const auto writes = queue.writes;
  Check(!limit.Apply(&queue, 1) && queue.writes == writes + 1 && limit.CanPresent(true, 90),
        "fresh output with unavailable readback");
  bridge::OutputChanges changes;
  bridge::OutputRequest video{.video = 3};
  auto hdr = video;
  hdr.hdr = 1;
  auto fg = hdr;
  fg.fg = 4;
  fg.model = 2;
  changes.Bound({});
  Check(!changes.Ready(video, 100) && !changes.Ready(hdr, 205) && !changes.Ready(hdr, 324)
            && changes.Ready(hdr, 325), "coalesce related output changes");
  changes.Bound(hdr);
  Check(!changes.Ready(fg, 350) && !changes.Ready({}, 445) && !changes.Ready(fg, 480)
            && changes.Ready(fg, 600), "cancel pending attachment then request again");
  changes.Bound(fg);
  Check(!changes.Ready(hdr, 630) && !changes.Ready({}, 750) && !changes.Ready(fg, 900)
            && !changes.Ready(fg, 1050), "off/on keeps matching output owner");
  auto other = fg;
  ++other.model;
  Check(fg.RequiresNewChain(other) && fg.Flags() != other.Flags(), "startup provider changed");
  other = fg;
  other.video = 1;
  Check(fg.RequiresNewChain(other), "change attached video kind");
  Check(!fg.RequiresNewChain({.hdr = 1, .fg = 4, .model = 2}), "disabling video retains the provider");

  const bridge::StreamlineOutput old{
      .window = reinterpret_cast<HWND>(uintptr_t{42}),
      .queue = reinterpret_cast<IUnknown*>(uintptr_t{43}),
      .device = reinterpret_cast<ID3D12Device*>(uintptr_t{44}),
      .generation = 8, .epoch = 3};
  auto next = old;
  next.epoch = 6;
  Check(next.Replaces(old) && !old.Replaces(next) && !next.Replaces(next), "only a newer output epoch can take over");
  for (int mismatch = 0; mismatch < 5; ++mismatch) {
    auto previous = old;
    switch (mismatch) {
      case 0: previous.window = reinterpret_cast<HWND>(uintptr_t{45}); break;
      case 1: previous.queue = reinterpret_cast<IUnknown*>(uintptr_t{46}); break;
      case 2: previous.device = reinterpret_cast<ID3D12Device*>(uintptr_t{47}); break;
      case 3: ++previous.generation; break;
      case 4: previous.epoch = 0; break;
    }
    Check(!next.Replaces(previous), "handoff cannot cross application output ownership");
  }
  auto invalid = old;
  invalid.queue = nullptr;
  auto replacement = invalid;
  ++replacement.epoch;
  Check(!replacement.Replaces(invalid), "missing queue identity is not a match");

  static unsigned completed = 0, canceled = 0;
  const auto begin = +[](uint32_t size, const bridge::OutputRequest* request, IDXGISwapChain3*,
                         ID3D12CommandQueue*) noexcept -> BOOL {
    return size == sizeof(*request) && request->fg == 4;
  };
  const auto end = +[](IDXGISwapChain3* created) noexcept -> BOOL {
    ++completed;
    if (!created) {
      ++canceled;
    }
    return reinterpret_cast<uintptr_t>(created) == 52;
  };
  auto* installed = reinterpret_cast<IDXGISwapChain3*>(uintptr_t{52});
  auto* fallback = reinterpret_cast<IDXGISwapChain3*>(uintptr_t{53});
  auto xess = fg;
  xess.model = 1;
  auto dlss = fg;
  dlss.model = 0;
  {
    bridge::OutputTransfer refused(begin, end, hdr, nullptr, nullptr);
    Check(!refused.Complete(installed) && !completed, "unaccepted transfer has no completion");
    bridge::OutputTransfer unavailable(begin, nullptr, dlss, nullptr, nullptr);
    Check(!unavailable.Complete(installed), "a missing completion contract cannot confirm an installation");
    bridge::OutputTransfer abandoned(begin, end, dlss, nullptr, nullptr);
  }
  Check(completed == 1 && canceled == 1, "abandoned reservation canceled once");
  {
    bridge::OutputTransfer applied(begin, end, xess, nullptr, nullptr);
    changes.Completed(xess, applied.Complete(installed));
    Check(!applied.Complete(installed) && completed == 2 && !changes.Ready(xess, 1100)
              && !changes.Ready(dlss, 1200) && changes.Ready(dlss, 1320), "external to native provider requested");
    bridge::OutputTransfer failed(begin, end, dlss, nullptr, nullptr);
    const bool accepted = failed.Complete(fallback);
    Check(!accepted && completed == 3, "a created fallback is not an installed provider");
    changes.Completed(dlss, accepted);
  }
  Check(!changes.Ready(dlss, 1450) && !changes.Ready(dlss, 2600)
            && !changes.Ready(xess, 2700) && changes.Ready(xess, 2820), "no retry loop or stale previous owner");
  changes.Completed(xess, false);
  Check(!changes.Ready({}, 2900) && !changes.Ready(xess, 3000) && changes.Ready(xess, 3120),
        "explicit off and on retries a refused provider");
  changes.Completed(xess, true);
  Check(!changes.Ready({}, 3300) && !changes.Ready(xess, 3500) && !changes.Ready(xess, 3700)
            && completed == 3 && canceled == 1, "accepted provider retained through off and on");
  {
    bridge::OutputTransfer failed_open(begin, end, dlss, nullptr, nullptr);
    Check(!failed_open.Complete(nullptr), "failed factory call cannot confirm an installation");
  }
  Check(completed == 4 && canceled == 2, "explicit cancellation is not repeated on destruction");
  std::puts("NR_RELEASE_PARITY cross-api-bridge hot debounce=120 off=retained provider=rebind");
}

void CheckCarrierEnvironment() {
  const auto filtered = [](std::wstring_view line) {
    return bridge::CarrierVariable(line, L"D:\\Demo\\layer", L"D:\\Demo\\WSI");
  };
  Check(filtered(L"VK_ADD_LAYER_PATH=D:\\Demo\\WSI;D:\\Other") == L"VK_ADD_LAYER_PATH=D:\\Other"
            && filtered(L"VK_ADD_IMPLICIT_LAYER_PATH=D:\\DEMO\\layer").empty(), "remove local game layers");
  Check(filtered(L"VK_LOADER_LAYERS_ENABLE=Other,VK_LAYER_NR_Nexus_WSI,Last") == L"VK_LOADER_LAYERS_ENABLE=Other,Last"
            && filtered(L"VK_LOADER_LAYERS_ENABLE=VK_LAYER_NR_Nexus_WSI_extra") == L"VK_LOADER_LAYERS_ENABLE=VK_LAYER_NR_Nexus_WSI_extra"
            && filtered(L"=D:=D:\\Demo") == L"=D:=D:\\Demo", "preserve other layers and per-drive working directories");
  Check(bridge::CarrierVariable(L"VK_LOADER_LAYERS_ENABLE=VK_LAYER_NR_Nexus_WSI", {}, {})
            == L"VK_LOADER_LAYERS_ENABLE=VK_LAYER_NR_Nexus_WSI", "no local WSI loaded");
  std::puts("NR_RELEASE_PARITY cross-api-bridge environment source-layers=removed unrelated=preserved");
}

void CheckRoute() {
  // Synthetic inherited handle values stay on the wire. No kernel object is opened.
  bridge::Route route;
  route.size = sizeof(bridge::Session);
  route.source_pid = 17;
  route.generation = 0x100000001;
  route.source_window = 41;
  route.frequency = 10000000;
  route.luid.LowPart = 42;
  route.width = 1280;
  route.height = 720;
  route.output_width = 1920;
  route.output_height = 1080;
  route.format = DXGI_FORMAT_B8G8R8A8_UNORM;
  route.color = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  route.source = 1;
  route.stop = 2;
  route.wake = 3;
  for (uint32_t i = 0; i < bridge::SLOT_COUNT; ++i) {
    route.textures[i] = 10 + i;
    route.fences[i] = 20 + i;
  }
  unsigned admitted = 0;
  for (const auto bits : {32, 64}) {
    route.source_space.pointer_bits = static_cast<uint16_t>(bits);
    for (const auto api : {device_api::d3d9, device_api::d3d10, device_api::d3d11, device_api::d3d12,
                           device_api::opengl, device_api::vulkan}) {
      route.api = static_cast<bridge::Api>(api);
      Check(bridge::ValidRoute(route), "SDK API and bitness");
      ++admitted;
    }
  }
  const auto refuse = [&](auto mutate, const char* reason) {
    auto invalid = route;
    mutate(invalid);
    Check(!bridge::ValidRoute(invalid), reason);
  };
  refuse([](auto& r) { ++r.version; }, "wire version");
  refuse([](auto& r) { r.version = 10; }, "previous wire lacks raw candidate");
  refuse([](auto& r) { r.version = 9; }, "previous wire has no decoded motion or active scene extent");
  refuse([](auto& r) { r.version = 8; }, "previous wire has no camera payload");
  refuse([](auto& r) { r.version = 7; }, "previous wire lacks source preferences and additional depth routes");
  refuse([](auto& r) { r.version = 6; }, "previous wire lacks DX10 depth negotiation");
  refuse([](auto& r) { r.version = 5; }, "previous wire lacks pre-clear and format renegotiation");
  refuse([](auto& r) { r.version = 4; }, "previous wire has no depth");
  refuse([](auto& r) { r.version = 3; }, "previous wire has no source activity marker");
  refuse([](auto& r) { --r.size; }, "wire size");
  refuse([](auto& r) { r.product[0] = 0; }, "product version");
  refuse([](auto& r) { r.source_space.pointer_bits = 16; }, "bitness");
  refuse([](auto& r) { r.api = {}; }, "unknown API");
  refuse([](auto& r) { r.generation = 0; }, "generation");
  refuse([](auto& r) { r.source_window = 0; }, "source window");
  refuse([](auto& r) { r.luid = {}; }, "adapter");
  refuse([](auto& r) { r.fences.back() = 0; }, "fence");
  refuse([](auto& r) { r.textures.front() = 0; }, "texture");
  refuse([](auto& r) { r.output_width = 0; }, "output extent");
  refuse([](auto& r) { r.format = DXGI_FORMAT_R16G16B16A16_FLOAT; }, "incompatible SDR format");
  route.api = bridge::Api::D3D11;
  refuse([](auto& r) { r.depth_enabled = 2; }, "unknown depth capability");
  bridge::DepthFrame depth{.texture = 100, .resource_generation = 0x200000001, .format = DXGI_FORMAT_R16_FLOAT};
  Check(bridge::SceneChannel(route) && !bridge::ValidDepth(route, depth),
        "DX11 temporal fields reserve handles without independent depth opt-in");
  Check(bridge::ValidDepth(route, depth, true), "decoded DX11 depth without a second DSV observer");
  bridge::SceneFrame scene{.motion = 101, .width = route.width / 2, .height = route.height / 2,
                           .kind = bridge::MotionKind::RECONSTRUCTED};
  Check(bridge::ValidMotion(route, scene), "active motion subregion without depth");
  scene.motion = route.textures[0];
  Check(!bridge::ValidMotion(route, scene) && bridge::ValidDepth(route, depth, true), "aliased motion retains depth");
  const bridge::MotionCandidate candidate{.texture = 102, .key = 1, .reference = 3, .width = route.width,
                                               .height = route.height, .format = DXGI_FORMAT_R32G32_FLOAT};
  for (const auto api : {bridge::Api::D3D12, bridge::Api::VULKAN}) {
    route.api = api;
    Check(bridge::ValidCandidate(route, candidate) && !bridge::ValidMotion(route, {}), "raw is not decoded motion");
  }
  route.api = bridge::Api::D3D11;
  route.depth_enabled = 1;
  Check(bridge::ValidRoute(route) && bridge::ValidDepth(route, depth), "FP16 depth");
  for (const auto api : {bridge::Api::D3D9, bridge::Api::OPENGL, bridge::Api::D3D12, bridge::Api::VULKAN}) {
    route.api = api;
    Check(bridge::ValidRoute(route) && bridge::ValidDepth(route, depth), "normalized source-native depth");
    Check(bridge::SceneCandidates(route) == (api == bridge::Api::D3D12 || api == bridge::Api::VULKAN),
          "older depth-only producers keep their original capabilities");
    depth.before_clear = 1;
    Check(bridge::ValidDepth(route, depth) == (api == bridge::Api::D3D9) && bridge::ValidRoute(route),
          "DX9 pre-clear and unsupported points retain color");
    depth.before_clear = 0;
  }
  route.api = bridge::Api::D3D10;
  Check(bridge::ValidRoute(route) && bridge::ValidDepth(route, depth), "DX10 context depth");
  route.depth_enabled = 0;
  Check(!bridge::SceneChannel(route), "color-only DX10 does not need late handle imports");
  for (const auto api : {bridge::Api::D3D9, bridge::Api::D3D10, bridge::Api::OPENGL}) {
    auto relay = route;
    relay.api = api;
    relay.scene_channel = bridge::Route::SCENE;
    Check(bridge::ValidRoute(relay) && bridge::SceneChannel(relay) && bridge::SceneCandidates(relay)
              && bridge::SceneLayers(relay) && bridge::ValidCandidate(relay, candidate)
              && !bridge::ValidDepth(relay, depth),
          "a relay may export raw M and before-UI color without a depth writer");
    relay.depth_enabled = 1;
    auto invalid = candidate;
    invalid.width = route.width + 1;
    Check(!bridge::ValidCandidate(relay, invalid) && bridge::ValidDepth(relay, depth)
              && bridge::ValidRoute(relay), "an invalid M rectangle preserves legacy D and color");
  }
  route.depth_enabled = 1;
  depth.before_clear = 1;
  Check(!bridge::ValidDepth(route, depth) && bridge::ValidRoute(route), "reject unsupported DX10 capture point without dropping color");
  depth.before_clear = 0;
  route.api = bridge::Api::D3D11;
  depth.format = DXGI_FORMAT_R32_FLOAT;
  depth.reversed = 1;
  Check(bridge::ValidDepth(route, depth), "FP32 reversed depth");
  depth.before_clear = 1;
  Check(bridge::ValidDepth(route, depth), "pre-clear depth");
  const auto skip_depth = [&](auto mutate) {
    auto invalid = depth;
    mutate(invalid);
    Check(!bridge::ValidDepth(route, invalid) && bridge::ValidRoute(route), "reject guide alone");
  };
  skip_depth([](auto& d) { d = {}; });
  skip_depth([](auto& d) { d.texture = 0; });
  skip_depth([](auto& d) { d.texture = UINT64_MAX; });
  skip_depth([&](auto& d) { d.texture = route.textures.back(); });
  skip_depth([&](auto& d) { d.texture = route.fences.front(); });
  skip_depth([&](auto& d) { d.texture = route.source; });
  skip_depth([](auto& d) { d.resource_generation = 0; });
  skip_depth([](auto& d) { d.reversed = 2; });
  skip_depth([](auto& d) { d.before_clear = 2; });
  skip_depth([](auto& d) { d.reserved = 1; });
  skip_depth([](auto& d) { d.format = DXGI_FORMAT_D24_UNORM_S8_UINT; });
  std::puts("NR_RELEASE_PARITY cross-api-bridge depth api=dx10,dx11 format=16,32 alias=refused invalid=color-only");
  std::printf("NR_RELEASE_PARITY cross-api-bridge route admitted=%u bits=32,64 version=matched malformed=refused\n", admitted);
}

void CheckSceneRestart() {
  bridge::Session session;
  bridge::SceneRequestWindow requests;
  bridge::LayoutSession tagged;
  auto& expanded = tagged.shared;
  auto& proof = expanded.base.slots[0];
  auto& extra = expanded.extra[0];
  Check(expanded.Extended() && proof.Claim(Owner::FREE, Owner::SOURCE), "one slot for both scene inputs");
  proof.frame.sequence = 0x100000052;
  proof.layer = bridge::Mailbox::HUDLESS;
  tagged.layouts[0] = {.motion_layout = 51, .other_motion_layout = 62, .layer = {.layout = 73}};
  extra.other.motion = {.texture = 8, .key = 0x10000002a};
  proof.Publish(Owner::POSTED);
  Check(proof.Claim(Owner::POSTED, Owner::RECEIVER) && extra.other.motion.key == 0x10000002a
            && !extra.feedback.key && proof.layer == bridge::Mailbox::HUDLESS, "primary and alternate share the claim");
  Check(tagged.Extended() && tagged.layouts[0].layer.layout == 73 && tagged.layouts[0].other_motion_layout == 62,
        "source bindings share the retired slot");
  tagged.stride = 0;
  Check(!tagged.Extended() && expanded.Extended() && proof.frame.sequence == 0x100000052,
        "a different layout stride leaves both old prefixes available");
  const bridge::DepthKey key{1, proof.frame.sequence, 3};
  bridge::SceneLayerDelivery packet;
  packet.sample.delivery.scene.depth.key = key;
  packet.layer = tagged.layouts[0].layer;
  {
    bridge::DepthScope current(packet);
    Check(bridge::DepthScope::Find(key, sizeof(bridge::SceneDeliverySample)) == &packet.sample.delivery.scene.depth
        && !bridge::DepthScope::Find({1, key.sequence - 1, 3}, sizeof(packet)), "old receiver and stale frame");
    {
      bridge::DepthScope previous(packet.sample);
      Check(!bridge::DepthScope::Find(key, sizeof(packet)) && bridge::DepthScope::Find(key, sizeof(bridge::SceneDeliveryEx)),
            "old carrier provides only the old layer view");
    }
    Check(bridge::DepthScope::Find(key, sizeof(packet)) == &packet.sample.delivery.scene.depth, "restore same-frame scope");
  }
  Check(!bridge::DepthScope::Find(key, sizeof(packet)), "layer view expired");
  extra.feedback = {.key = extra.other.motion.key, .sequence = 0x100000047};
  proof.Publish(Owner::FREE);
  Check(proof.Claim(Owner::FREE, Owner::SOURCE), "reclaim a retired motion slot");
  const auto rejected = std::exchange(extra.feedback, bridge::MotionFeedback{});
  Check(rejected.key == 0x10000002a && rejected.sequence == 0x100000047 && !extra.feedback.key,
        "return only the original audited key and base sequence once");
  expanded.magic = 0;
  Check(!expanded.Extended() && proof.frame.sequence == 0x100000052, "ordinary v11 slot remains readable");
  session.discover_requested = 1;
  const uint64_t turn = 0x100000001;
  auto& box = session.slots.front();
  Check(box.Claim(Owner::FREE, Owner::SOURCE), "reserve scene slot");
  box.frame = {.sequence = turn - 1, .ready_value = 7, .source_qpc = 100, .input_qpc = 99, .submitted_qpc = 101,
               .input_ping = 42, .motion_family = 1, .hdr = {.kind = bridge::HdrMetadataKind::CLEAR},
               .depth = {.texture = 10}, .scene = {.motion = 11, .jitter_known = 1, .camera_known = 1},
               .candidate = {.texture = 12}};
  box.frame.depth.camera.world_to_clip[15] = 1;
  session.discover_requested = TRUE | bridge::Session::HUDLESS;
  session.hudless[0] = 0x1234;
  Check(!requests.Hudless(session, 0), "legacy zero marker leaves the optional session bytes unread");
  Check(requests.Lens(session, 0).kind == bridge::SceneLens::Kind::UNKNOWN, "old wire has no lens");
  session.lenses[0] = bridge::SceneLens::From(1.25f, false);
  session.lenses[1] = bridge::SceneLens::From(0.f, true);
  Check(requests.Lens(session, 0).vertical_focal == 1.25f
            && session.lenses[1].kind == bridge::SceneLens::Kind::ORTHOGRAPHIC,
        "the projection belongs to the selected color slot");
  session.PublishHudless(0, 27);
  Check(!session.RequestedHudlessRedraw(), "an ordinary clean picture requires no source replay");
  InterlockedOr(&session.discover_requested, bridge::Session::HUDLESS_REDRAW);
  Check(session.RequestedHudlessRedraw(), "return display-curve feedback without replacing the layer");
  Check(requests.Hudless(session, 0) == 27 && !requests.Hudless(session, 1)
            && !session.RequestedMotion() && session.RequestedDepth() == bridge::DepthDemand::NONE,
        "an independent H request uses only the selected color slot");
  session.PublishHudless(0, 0);
  Check(!requests.Hudless(session, 0) && !requests.NothingOver(session, 0),
        "a missing layer does not repeat the previous surface or prove a clean picture");
  session.PublishHudless(0, 0, true);
  Check(requests.NothingOver(session, 0) && !requests.NothingOver(session, 1) && !requests.Hudless(session, 0),
        "an observed clean frame reuses only the selected colour without opening a stale layer");
  session.PublishHudless(0, 27);
  auto pending = box.frame;
  pending.sequence = turn;
  box.Publish(Owner::POSTED);
  InterlockedExchange64(&session.source_sequence, static_cast<LONG64>(turn));
  Check(requests.Withdraw(session) && !session.RequestedScene() && !session.RequestedHudlessRedraw(),
        "withdraw the layer and its display-curve feedback together");
  InterlockedExchange64(&session.source_sequence, static_cast<LONG64>(turn + 1));
  Check(!requests.Withdraw(session), "an idle poll cannot retire another frame");
  session.discover_requested = TRUE | bridge::Session::HUDLESS;
  Check(box.Claim(Owner::POSTED, Owner::RECEIVER), "late fence still supplies its color");
  Check(!requests.Hudless(session, 0), "a layer queued before OFF cannot enter a restarted request");
  session.PublishHudless(0, 0, true);
  Check(!requests.NothingOver(session, 0), "a quiet frame queued before OFF cannot enter a restarted request");
  auto selected = box.frame;
  requests.Filter(selected);
  requests.Filter(pending);
  Check(!selected.depth.texture && !selected.depth.camera && !selected.scene.motion && !selected.scene.jitter_known
            && !selected.scene.camera_known && !selected.candidate.texture && !selected.motion_family
            && !pending.depth.texture && !pending.scene.motion && !pending.candidate.texture,
        "posted and in-flight guides cannot enter a new request");
  Check(selected.sequence == turn - 1 && selected.ready_value == 7 && selected.source_qpc == 100
            && selected.input_qpc == 99 && selected.input_ping == 42 && selected.submitted_qpc == 101
            && selected.hdr.kind == bridge::HdrMetadataKind::CLEAR && box.frame.depth.texture == 10,
        "filter preserves the color envelope and original mailbox");
  auto fresh = box.frame;
  fresh.sequence = turn + 1;
  requests.Filter(fresh);
  Check(fresh.depth.texture && fresh.scene.motion && fresh.candidate.texture, "accept the first fresh source sequence");
  fresh.sequence = 1;
  bridge::SceneRequestWindow{}.Filter(fresh);
  Check(fresh.depth.texture && fresh.depth.camera, "a new session can restart at the first sequence");
  box.Publish(Owner::FREE);
}

void CheckMailbox() {
  bridge::Session session;
  session.route.depth_enabled = 1;
  session.depth_requested = static_cast<LONG>(bridge::DepthDemand::FLOAT32);
  session.motion_requested = 1;
  session.camera_requested = 1;
  auto screen = bridge::ScreenRequest::For(3840, 2160, 6667, true);
  session.screen_request = screen.Pack();
  session.discover_requested = TRUE | bridge::Session::SCREEN | bridge::Session::MOVE_VIEWPORT;
  const auto request = session.RequestedScreen();
  Check(request.width == 3840 && request.height == 2160 && request.Ratio() == 6667
            && request.Automatic() && !request.Delivered() && session.RequestedRaster(), "independent SR request");
  screen.selection |= bridge::ScreenRequest::DELIVERED;
  session.screen_request = screen.Pack();
  Check(session.RequestedScreen().Delivered(), "Carrier SR accepted");
  for (const LONG discover : {0L, 1L, 0L, 1L}) {
    session.discover_requested = discover;
    Check(!session.RequestedScreen().Ratio(), "withdrawn and earlier peers ignore stale size");
    Check(session.RequestedDepth() == (discover ? bridge::DepthDemand::FLOAT32 : bridge::DepthDemand::NONE)
              && session.RequestedMotion() == (discover != 0) && session.RequestedCamera() == (discover != 0),
          "discovery controls every request even with legacy depth capability and pending field bits");
  }
  session.depth_requested = 0;
  session.camera_requested = 0;
  Check(session.RequestedMotion() && !session.RequestedCamera() && session.RequestedDepth() == bridge::DepthDemand::NONE,
        "motion can be requested independently");
  auto& box = session.slots.back();
  Check(box.Claim(Owner::FREE, Owner::SOURCE), "first lease");
  box.frame = {.sequence = 0x100000000, .ready_value = 0x200000000};
  box.Publish(Owner::POSTED);
  Check(!box.Claim(Owner::FREE, Owner::SOURCE) && box.Claim(Owner::POSTED, Owner::SOURCE), "replace unclaimed");
  Check(!box.Claim(Owner::POSTED, Owner::RECEIVER), "unpublished replacement");
  ++box.frame.sequence;
  ++box.frame.ready_value;
  box.frame.source_qpc = 0x300000002;
  box.frame.input_qpc = 0x300000001;
  box.frame.submitted_qpc = 0x300000003;
  box.frame.input_ping = 29;
  box.frame.depth = {.texture = 100, .resource_generation = 0x200000001, .format = DXGI_FORMAT_R16_FLOAT};
  box.Publish(Owner::POSTED);
  Check(box.Claim(Owner::POSTED, Owner::RECEIVER), "receive");
  Check(!box.Claim(Owner::POSTED, Owner::SOURCE) && !box.Claim(Owner::FREE, Owner::SOURCE), "receiver lease");
  const auto frame = box.frame;
  Check(frame.sequence == 0x100000001 && frame.ready_value == 0x200000001 && frame.input_qpc == 0x300000001
            && frame.source_qpc == 0x300000002 && frame.submitted_qpc == 0x300000003 && frame.input_ping == 29
            && frame.depth.texture == 100 && frame.depth.resource_generation == 0x200000001
            && frame.depth.format == DXGI_FORMAT_R16_FLOAT,
        "complete latest frame");
  box.Publish(Owner::FREE);
  Check(box.Claim(Owner::FREE, Owner::SOURCE), "returned lease");
  session.Report(bridge::Status::DEVICE_LOST, DXGI_ERROR_DEVICE_REMOVED);
  Check(session.status == static_cast<LONG>(bridge::Status::DEVICE_LOST) && session.error == DXGI_ERROR_DEVICE_REMOVED,
        "device loss report");
  std::puts("NR_RELEASE_PARITY cross-api-bridge mailbox posted=replaced receiver=exclusive "
            "payload=64bit released=reusable fault=device-lost");
}

struct Sink {
  unsigned calls = 0;
  bool Submit11(ID3D11DeviceContext*, ID3D11Texture2D*, int64_t = 0) { ++calls; return false; }
  bool Submit12(ID3D12CommandQueue*, ID3D12Resource*, D3D12_RESOURCE_STATES, int64_t) { ++calls; return false; }
  bool Acquire12(ID3D12Device*, uint32_t, uint32_t, DXGI_FORMAT, bridge::CaptureSlot*) { ++calls; return false; }
  bool Publish12(const bridge::CaptureSlot&) { ++calls; return false; }
  void Cancel12(const bridge::CaptureSlot&) { ++calls; }
};

void CheckDisconnected() {
  // Use the real admission paths with no game graphics objects or current WGL context.
  Sink sink;
  bridge::Dx9Source dx9;
  bridge::Dx10Source dx10;
  bridge::GlSource gl;
  bridge::VulkanSource vk;
  Check(!dx9.Present(nullptr, &sink) && !dx9.FinishPresent(&sink)
            && dx9.GetStatus().error == E_POINTER && dx9.GetStatus().path == bridge::Dx9Source::Path::NONE, "DX9");
  Check(!dx10.Present(nullptr, &sink) && dx10.Stats().last_result == E_POINTER
            && dx10.Stats().route == bridge::Dx10Source::Route::NONE, "DX10");
  Check(!gl.Present(1280, 720, &sink) && gl.GetRoute() == bridge::GlSource::Route::NONE, "GL");
  Check(!vk.Present(nullptr, nullptr, &sink) && !vk.FinishPresent(nullptr, nullptr, &sink)
            && vk.GetRoute() == bridge::VulkanSource::Route::NONE, "Vulkan");
  dx9.Reset();
  dx10.Reset();
  gl.Reset();
  vk.Reset();
  Check(sink.calls == 0, "no lease or publication without a source");
  std::printf("NR_RELEASE_PARITY cross-api-bridge disconnected refused=dx9,dx10,gl,vk sink-calls=%u\n", sink.calls);
}

void CheckIdentity() {
  bridge::CarrierDisplay display;
  Check(!display.Open(nullptr, 17) && !display.Update(false) && !display.Visible() && !display.Editing(),
        "no display without source");
  bridge::SourceIdentity source{.source_pid = 17, .source_bits = 32, .source_window = 41, .output_window = 42,
      .generation = 7, .sequence = 8, .source_qpc = 100, .input_qpc = 90, .visible = 1, .input_ping = 32};
  const auto first = bridge::PublishSourceIdentity(source);
  ++source.sequence;
  Check(first && bridge::PublishSourceIdentity(source) == first, "same display epoch");
  bridge::SourceIdentity read;
  Check(!bridge::NexusReadSourceIdentityV1(sizeof(read) - 1, &read)
            && bridge::NexusReadSourceIdentityV1(sizeof(read), &read) && read.source_pid == 17 && read.source_bits == 32
            && read.source_window == 41 && read.output_window == 42 && read.sequence == 9 && read.display_epoch == first
            && read.input_qpc == 90 && read.input_ping == 32, "published source and output");
  const auto received = bridge::ReadSourceIdentity();
  Check(received && received->input_qpc == 90 && received->input_ping == 32, "verified game input");
  source.input_qpc = source.source_qpc + 1;
  bridge::PublishSourceIdentity(source);
  const auto future = bridge::ReadSourceIdentity();
  Check(future && !future->input_qpc, "future input rejected");
  ++source.output_window;
  const auto next = bridge::PublishSourceIdentity(source);
  Check(next > first && bridge::PublishSourceIdentity(source, true) > next, "output rebind");
  source.output_window = source.source_window;
  bridge::PublishSourceIdentity(source);
  Check(!bridge::ReadSourceIdentity(), "output owned by the game");
  source.output_window = 42;
  ++source.source_pid;
  bridge::PublishSourceIdentity(source);
  Check(!bridge::ReadSourceIdentity(), "recycled window belongs to another PID");
  bridge::PublishSourceIdentity({});
  Check(!bridge::NexusReadSourceIdentityV1(sizeof(read), &read), "revoked publication");
  std::puts("NR_RELEASE_PARITY cross-api-bridge identity windows=distinct input=preserved "
            "future=discarded foreign=refused epoch=stable rebind=advanced detach=revoked");
}
}  // namespace

int main() {
  CheckOutputReveal();
  CheckOutputChanges();
  CheckCarrierEnvironment();
  CheckRoute();
  CheckMailbox();
  CheckSceneRestart();
  CheckDisconnected();
  CheckIdentity();
  nr::test::cross_api::Receipt("cross-api-bridge");
}
