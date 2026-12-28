/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// CPU-only x64 fixture. COM addresses are opaque identity tokens. No device,
// window, shared texture or real queue is created by this test.
#define NR_NEXUS_CARRIER_HOST 1
#include "../../bridge/depth_delivery.hpp"
#include "../../bridge/depth_import.hpp"
#include "parity_receipt.hpp"

#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
using namespace renodx::addons::dlss5::bridge;

void Check(bool condition, const char* reason) {
  if (!condition) {
    std::fprintf(stderr, "depth_delivery: %s\n", reason);
    std::exit(1);
  }
}

template <class T>
T* Token(uintptr_t id) {
  return reinterpret_cast<T*>(id);
}

constexpr auto SAME = [](auto* a, auto* b) { return a && a == b; };

void CheckImports() {
  // Real, harmless kernel objects exercise duplicate-handle alias detection.
  // Format queries and D3D12 opens are the only simulated operations here.
  OwnedHandle first(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  OwnedHandle second(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  OwnedHandle third(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  HANDLE duplicate = nullptr;
  Check(first && second && third && DuplicateHandle(GetCurrentProcess(), first.get(), GetCurrentProcess(),
                                                   &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS), "fixture handles");
  OwnedHandle alias(duplicate);
  const auto frame = [](const OwnedHandle& handle, DXGI_FORMAT format) {
    return DepthFrame{.texture = reinterpret_cast<uintptr_t>(handle.get()), .resource_generation = 4, .format = format};
  };
  const auto half = frame(first, DXGI_FORMAT_R16_FLOAT);
  const auto full = frame(third, DXGI_FORMAT_R32_FLOAT);
  uint64_t now = 1000;
  uint32_t probes = 0, opens = 0, warnings = 0;
  HRESULT half_support = S_OK, full_support = S_OK;
  const auto probe = [&](DXGI_FORMAT format) {
    ++probes;
    return format == DXGI_FORMAT_R16_FLOAT ? half_support : full_support;
  };
  const auto report = [&](uint32_t, DXGI_FORMAT, DepthImportResult failed, DepthDemand next, uint32_t delay) {
    Check(FAILED(failed.hr) && failed.stage && ((next == DepthDemand::NONE && delay)
          || (next == DepthDemand::FLOAT32 && !delay)), "diagnostic distinguishes retry from upgrade");
    ++warnings;
  };
  DepthImportPlan plan;
  const auto demand = [&](bool active = true) { return plan.Demand(active, now, probe, report); };
  const auto offer = [&](uint32_t slot, const DepthFrame& source, HRESULT hr = S_OK, bool reading = false) {
    return plan.Offer(slot, source, reading, now, probe, [&] {
      ++opens;
      return DepthImportResult{hr, "open"};
    }, report);
  };

  Check(demand(false) == DepthDemand::NONE && !probes, "no probe while idle");
  Check(demand() == DepthDemand::AUTO && demand() == DepthDemand::AUTO && probes == 1, "cached support");
  Check(offer(0, half) && offer(0, half) && opens == 1, "one open per usable binding");
  Check(!offer(1, half) && opens == 1, "same number cannot span slots");
  now += 250;
  Check(!offer(1, frame(alias, DXGI_FORMAT_R16_FLOAT)) && opens == 1, "duplicate object cannot span slots");
  now += 500;
  Check(!offer(1, frame(second, DXGI_FORMAT_R16_FLOAT), DXGI_ERROR_UNSUPPORTED)
            && demand() == DepthDemand::FLOAT32 && opens == 2, "permanent R16 open rejection");
  Check(!offer(0, half) && !offer(0, full, S_OK, true) && opens == 2, "stale half and outstanding read");
  Check(offer(0, full) && offer(0, full) && opens == 3 && !offer(0, half), "one replacement after receipt");
  Check(!offer(0, frame(second, DXGI_FORMAT_R32_FLOAT)) && opens == 3, "cannot replace the R32 handle");
  now += 250;
  Check(!offer(2, frame(alias, DXGI_FORMAT_R32_FLOAT)) && opens == 3, "retired half remains reserved");
  now += 250;
  Check(demand(false) == DepthDemand::NONE && demand() == DepthDemand::FLOAT32, "hot enable keeps precision");

  plan = {};
  opens = 0;
  Check(demand() == DepthDemand::AUTO && !offer(0, half, E_OUTOFMEMORY), "new generation, transient R16");
  now += 249;
  Check(demand() == DepthDemand::NONE && !offer(0, half) && opens == 1, "no conversion or import during backoff");
  ++now;
  Check(demand() == DepthDemand::AUTO && offer(0, half) && opens == 2, "retry same R16 without upgrade");

  plan = {};
  half_support = E_OUTOFMEMORY;
  Check(demand() == DepthDemand::NONE, "unavailable R16 probe");
  half_support = S_OK;
  now += 249;
  Check(demand() == DepthDemand::NONE, "transient probe pauses producer");
  ++now;
  Check(demand() == DepthDemand::AUTO, "retry half probe without forcing R32");

  plan = {};
  half_support = DXGI_ERROR_UNSUPPORTED;
  full_support = E_OUTOFMEMORY;
  Check(demand() == DepthDemand::NONE, "unsupported half and temporarily unavailable full");
  full_support = S_OK;
  now += 250;
  Check(demand() == DepthDemand::FLOAT32 && !offer(0, half), "retry capability without downgrade");
  warnings = opens = 0;
  for (const auto delay : {250u, 500u, 1000u, 2000u, 4000u, 4000u}) {
    Check(!offer(0, full, E_INVALIDARG), "failed full import");
    now += delay - 1;
    Check(demand() == DepthDemand::NONE && !offer(0, full), "bounded silence");
    ++now;
    Check(demand() == DepthDemand::FLOAT32, "retry enabled");
    Check(offer(1, frame(second, DXGI_FORMAT_R32_FLOAT)), "neighbor can recover independently");
  }
  Check(opens == 7 && warnings > 0 && warnings < 6 && offer(0, full) && opens == 8, "bounded retries and warnings");

  DepthImportPlan raw, decoded, layer;
  const auto motion = frame(first, DXGI_FORMAT_R16G16_FLOAT);
  Check(!raw.Offer(0, motion, false, now, probe, [] { return DepthImportResult{E_INVALIDARG, "raw"}; }, report)
            && !raw.PlaneDemand(now, probe, report) && decoded.PlaneDemand(now, probe, report)
            && layer.PlaneDemand(now, probe, report, DXGI_FORMAT_R8G8B8A8_UNORM) && demand() == DepthDemand::FLOAT32,
        "raw motion backoff does not throttle decoded motion, HUD or depth");
}
}  // namespace

int main() {
  CheckImports();
  const DepthKey key{13, 45, 7};
  const SourceIdentity source{.generation = key.generation, .sequence = key.sequence,
                              .display_epoch = key.display_epoch, .publisher_thread = GetCurrentThreadId()};
  const DepthDelivery offer{
      .key = key, .application = Token<IUnknown>(1), .application_color = Token<IUnknown>(2),
      .queue = Token<ID3D12CommandQueue>(3), .device = Token<ID3D12Device>(4),
      .width = 1920, .height = 1080};
  const auto request = [&](DepthDelivery& view, const SourceIdentity& identity) {
    return view.Request(identity, offer.application, offer.application_color, offer.queue, offer.device,
                        offer.width, offer.height, SAME);
  };
  Check(!CurrentDepth(key), "outside Present");
  {
    Route route{.api = Api::D3D10, .width = 1920, .height = 1080, .scene_channel = Route::SCENE};
    Frame frame;
    frame.depth.camera.world_to_clip[15] = 1.;
    frame.scene.jitter_known = 2;
    frame.scene.jitter_u = .25f / route.width;
    frame.scene.depth_width = frame.scene.depth_height = 65535;
    SceneDelivery independent{};
    independent.Source(route, frame);
    Check(independent.camera && !independent.fields.has_depth && !independent.fields.depth_width
              && !independent.fields.depth_height && independent.fields.jitter_known == 2
              && independent.fields.jitter_u == frame.scene.jitter_u,
          "absolute camera and applied phase survive without M/D, ignoring previous wire padding");
    frame.scene.width = 1280;
    frame.scene.height = 720;
    frame.scene.has_depth = 1;
    frame.scene.jitter_known = 1;
    independent.Source(route, frame);
    independent.Decoded(Token<ID3D12Resource>(9), {.reference = 12, .width = 640, .height = 360});
    Check(independent.motion && independent.fields.width == 640 && independent.fields.height == 360
              && independent.fields.reference == 12 && independent.fields.kind == MotionKind::DISCOVERED
              && independent.fields.has_depth == SceneFrame::SEPARATE_DEPTH && independent.fields.depth_width == 1280
              && independent.fields.depth_height == 720 && independent.fields.jitter_known == 1,
          "decoded candidate preserves the independent depth region and source phase");
    SceneDelivery pair{.depth = offer};
    pair.camera.world_to_clip[12] = .25;
    const DepthScope scope(pair);
    SceneDelivery* scene = nullptr;
    Check(CurrentDepth(key, &scene) == &pair.depth && scene == &pair && scene->camera.world_to_clip[12] == .25
              && CurrentDepth(key) == &pair.depth, "camera extension and depth-only reader share the exact offer");
    Check(request(scene->depth, source) && !request(pair.depth, source), "one request across both ABI sizes");
    Check(!CurrentSceneEx(key), "an older publisher never exposes unallocated fields");
  }
  {
    SceneDeliveryEx extra{};
    extra.scene.depth = offer;
    extra.hudless = Token<ID3D12Resource>(5);
    extra.scene.motion = Token<ID3D12Resource>(6);
    extra.sparse = {Token<ID3D12Resource>(7), DXGI_FORMAT_R16G16_UNORM, 960, 540};
    const DepthScope scope(extra);
    SceneDelivery* scene = nullptr;
    Check(!CurrentSceneFacts(key) && CurrentSceneEx(key) == &extra && CurrentDepth(key) == &extra.scene.depth
              && CurrentDepth(key, &scene) == &extra.scene.depth && scene == &extra.scene,
          "all carrier query sizes borrow the same frame");
    const auto& packed = CurrentSceneEx(key)->sparse;
    Check(packed.packed == Token<ID3D12Resource>(7) && packed.width == 960 && packed.height == 540
              && scene->motion == Token<ID3D12Resource>(6) && !CurrentSceneEx({key.generation, key.sequence + 1, key.display_epoch}),
          "the raw marker belongs to the decoded slot, never a different source frame");
    CurrentSceneEx(key)->hudless_requested = true;
    Check(extra.hudless_requested && !scene->depth.requested && request(scene->depth, source),
          "a layer reader leaves the guide reader independent");
  }
  {
    SceneDeliverySample sample{};
    sample.coverage = reinterpret_cast<ID3D12Resource*>(uintptr_t{0x109});
    sample.delivery.scene.depth = offer;
    sample.facts = {.reference = 44, .bottom_up = true, .jitter_known = true, .reset = true};
    const DepthScope scope(sample);
    SceneDelivery* scene = nullptr;
    const auto phase = [&] { return ResolveCarrierPhase(sample.delivery.scene.fields, CurrentSceneFacts(key)); };
    Check(phase().known && !phase().shifted, "known zero phase without a raster offset");
    sample.facts.jitter_known = false;
    sample.facts.jitter_declared = true;
    Check(phase().game && !phase().known, "a declaration protects the game but does not fabricate a measured phase");
    sample.facts.jitter_declared = false;
    auto& fields = sample.delivery.scene.fields;
    fields.jitter_known = 2;
    fields.jitter_u = .0001f;
    Check(phase().known && phase().shifted && !phase().game, "Nexus raster is not a game jitter declaration");
    sample.facts.jitter_mixed = true;
    Check(!phase().known && !phase().shifted, "a mixed raster has no whole-frame offset");
    fields.jitter_known = 1;
    Check(ResolveCarrierPhase(fields, nullptr).game, "old measured game phase remains available");
    Check(CurrentSceneSample(key) == &sample && CurrentSceneSample(key)->coverage == sample.coverage
              && CurrentSceneFacts(key) == &sample.facts && CurrentSceneEx(key) == &sample.delivery
              && CurrentDepth(key, &scene) == &sample.delivery.scene.depth && scene == &sample.delivery.scene
              && CurrentDepth(key) == &scene->depth, "new source facts preserve every existing delivery prefix");
    Check(!CurrentSceneFacts({key.generation, key.sequence + 1, key.display_epoch})
              && !NexusQueryCarrierDepthV1(sizeof(SceneDeliverySample) - 1, &key), "facts require their own frame and size");
    {
      SceneDeliveryEx legacy{};
      legacy.scene.depth = offer;
      const DepthScope inner(legacy);
      Check(!CurrentSceneSample(key) && !CurrentSceneFacts(key) && CurrentSceneEx(key) == &legacy,
            "nested old publisher hides outer facts and coverage");
    }
    Check(CurrentSceneFacts(key)->reference == 44 && request(scene->depth, source) && !request(sample.delivery.scene.depth, source),
          "restored source facts leave the original read owner intact");
  }
  Check(!CurrentSceneFacts(key), "facts expire with their Present");
  auto view = offer;
  {
    const DepthScope scope(view);
    SceneDelivery* scene = nullptr;
    Check(CurrentDepth(key) == &view && CurrentDepth(key, &scene) == &view && !scene,
          "a depth-only publisher remains usable without a camera");
    Check(!NexusQueryCarrierDepthV1(sizeof(DepthDelivery) - 1, &key), "ABI size");
    Check(!CurrentDepth({14, 45, 7}) && !CurrentDepth({13, 46, 7}) && !CurrentDepth({13, 45, 8}),
          "source generation, sequence and display epoch");
    std::thread other([&] { Check(!CurrentDepth(key), "wrong thread"); });
    other.join();
    auto nested = offer;
    ++nested.key.sequence;
    {
      const DepthScope repeat(nested);
      Check(!CurrentDepth(key) && CurrentDepth(nested.key) == &nested, "nested Present isolation");
    }
    Check(CurrentDepth(key) == &view, "restored scope");
    auto other_source = source;
    other_source.redraw = 1;
    Check(!request(view, other_source), "editor redraw");
    other_source = source;
    other_source.editing = 1;
    Check(!request(view, other_source), "editing");
    other_source = source;
    ++other_source.publisher_thread;
    Check(!request(view, other_source), "publisher identity");
    other_source = source;
    ++other_source.sequence;
    Check(!request(view, other_source) && !view.requested, "stale source");
    Check(request(view, source) && view.requested && !view.BeginRead(), "request before first allocation");
  }
  Check(!CurrentDepth(key), "expired scope");
  for (unsigned i = 0; i < 6; ++i) {
    view = offer;
    switch (i) {
      case 0: view.application = Token<IUnknown>(5); break;
      case 1: view.application_color = Token<IUnknown>(6); break;
      case 2: view.queue = Token<ID3D12CommandQueue>(7); break;
      case 3: view.device = Token<ID3D12Device>(8); break;
      case 4: ++view.width; break;
      case 5: ++view.height; break;
    }
    Check(!request(view, source) && !view.requested, "foreign application, buffer, queue, device or size");
  }
  const DepthHistory native{6, DXGI_FORMAT_R16_FLOAT, 0};
  for (bool discard : {true, false}) {
    view = offer;
    view.image = Token<ID3D12Resource>(9);
    view.history = native;
    Check(!view.BeginRead() && request(view, source) && view.BeginRead(), "only a requested image can be read");
    Check(!view.BeginRead() && !request(view, source) && view.value == UINT64_MAX, "one reader per image");
    Check(view.Resolve(nullptr, discard ? 0 : UINT64_MAX, SAME) == discard, "discard versus failed Signal");
    Check(view.value == (discard ? 0 : UINT64_MAX) && !view.Resolve(nullptr, 0, SAME), "one resolution");
  }
  Check(native == DepthHistory{6, DXGI_FORMAT_R16_FLOAT, 0}
            && native != DepthHistory{7, DXGI_FORMAT_R16_FLOAT, 0}
            && native != DepthHistory{6, DXGI_FORMAT_R16_FLOAT, 1}
            && native != DepthHistory{6, DXGI_FORMAT_R16_FLOAT, 0, 1}
            && native != DepthHistory{6, DXGI_FORMAT_R32_FLOAT, 0}
            && native != DepthHistory{}, "history ignores slot rotation, tracks generation, capture point, direction and format");
  std::puts("NR_RELEASE_PARITY carrier-present-sr depth frame=matched demand=explicit foreign=refused "
            "read=once discard=allowed failed-signal=pending history=source");
  nr::test::cross_api::Receipt("carrier-present-sr");
  return 0;
}
