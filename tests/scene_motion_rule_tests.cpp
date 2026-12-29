/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../bridge/scene_audit_dx12.hpp"
#include "../temporal/scene_audit_dx11.hpp"
#include "d3d12_test_gpu.hpp"
#include "dx11_scene_test_gpu.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace nexus = renodx::addons::dlss5;
namespace feed = nexus::scene_feed;
namespace db = feed::database;
namespace policy = ::scene_feed::live_policy;
using d3d12_test::Check;
using Route = feed::ReadingLayout::Route;

constexpr feed::ReadingLayout FOREST{.route = Route::DX11, .pass = 0x6cdca4914916d80full};
constexpr uint64_t SCREEN = 0x3d9e8eea2a948e84ull;
constexpr auto FORMAT = DXGI_FORMAT_R16G16_FLOAT;
constexpr UINT WIDTH = 640, HEIGHT = 360;
constexpr uint32_t VECTOR = 0xb4003000u;  // RG16F (+1/8, -1/4).
constexpr uint32_t DECODED = 0x3400b000u;
constexpr const char* NAME = "plain/uv/x-/y-";

struct Store {
  db::Reading reading;
  db::Key last;
  uint32_t lookups = 0, proofs = 0, conflicts = 0;
  uint32_t missing = 0, available = 0;
  bool promote = false, bad = false;
} store;

void __stdcall Exchange(uint32_t size, const db::Key* key, db::Evidence event,
                        const db::Recipe* recipe, db::Reading* out) noexcept {
  if (size != sizeof(db::Reading) || !key || key->field != db::Field::MOTION || !key->layout
      || !key->method || std::string_view(key->method) != "motion.decode") {
    store.bad = true;
    return;
  }
  store.last = *key;
  if (event == db::Evidence::LOOKUP && out && !recipe) {
    ++store.lookups;
    if (key->format == FORMAT) {
      *out = store.reading;
    }
  } else if (event == db::Evidence::PROVEN && recipe && !out) {
    ++store.proofs;
    store.reading.recipe = *recipe;
    if (store.promote) {
      store.reading.state = db::State::CONFIRMED;
    }
  } else if (event == db::Evidence::CONTRADICTION && recipe && !out) {
    ++store.conflicts;
    if (std::string_view(recipe->value) != store.reading.recipe.value) {
      store.bad = true;
    }
  } else if ((event == db::Evidence::MISSING || event == db::Evidence::AVAILABLE) && recipe && !out) {
    if (key->layout != SCREEN || key->format != FORMAT || recipe->value[0] || recipe->count) {
      store.bad = true;
    }
    ++(event == db::Evidence::MISSING ? store.missing : store.available);
  } else {
    store.bad = true;
  }
}

void Reset(db::State state) {
  store = {};
  store.reading.state = state;
  store.reading.source = db::Source::SHARED;
  Check(store.reading.recipe.Set(NAME), "recipe");
  db::exchange.store(Exchange);
}

void CheckAvailability(const feed::MotionProfile& profile) {
  feed::MotionAudits<> cache;
  uint64_t frame = 0;
  const auto select = [&](feed::ReadingLayout layout = FOREST) -> auto& {
    return cache.Select(++frame, 19, 0, WIDTH, HEIGHT, FORMAT, FORMAT, layout, profile);
  };
  policy::AuditPair pair{.samples = 4000, .still = 40000};
  std::ranges::fill(pair.warped, pair.still * 2);
  const auto reject = [&](auto& trial, uint32_t pairs = policy::kRejectAuditPairs) {
    for (uint32_t n = 0; n < pairs; ++n) cache.Add(trial, pair, ++frame, policy::kCameraMovedPixels);
  };
  const auto retry = [](auto& trial) {
    for (uint32_t n = 0; n < policy::kRetryFramesMax && !trial.audit.Rest(); ++n) {}
    Check(trial.Learning(), "existing retry window");
  };
  Reset(db::State::LEARNING);
  auto& trial = select();
  for (uint32_t n = 0; n < policy::kRejectAuditPairs; ++n) cache.Add(trial, pair, ++frame, 0.);
  Check(!trial.audit.Pairs() && trial.Learning() && !store.missing, "insufficient movement recounts");
  reject(trial, policy::kRejectAuditPairs - 1);
  Check(!store.missing && trial.Learning(), "no premature absence");
  reject(trial, 1);
  Check(trial.audit.State() == policy::AuditState::eRejected && store.missing == 1, "rejection reports absence");
  reject(trial);
  retry(trial);
  reject(trial);
  Check(store.missing == 1 && !store.available && !store.conflicts && !store.proofs, "no repeat or score change");
  retry(trial);
  auto valid = pair;
  valid.warped[1] = 1000;
  for (uint32_t n = 0; n < policy::kMinAuditPairs; ++n) cache.Add(trial, valid, ++frame, policy::kCameraMovedPixels);
  Check(trial.audit.FlipKnown() && store.available == 1 && store.proofs == 1 && !store.bad, "actual recovery clears");

  cache = {};
  Reset(db::State::LEARNING);
  reject(select());
  auto changed = FOREST;
  changed.offset = true;
  select(changed);
  Check(store.missing == 1 && store.available == 1 && !store.bad, "layout exit clears the original key");
  cache = {};
  auto& pending = select();
  select(changed);
  reject(pending);
  Check(store.missing == 1 && store.available == 1, "late rejection for an inactive layout");
  cache = {};
  reject(select());
  cache = {};
  Check(store.missing == 2 && store.available == 2 && !store.bad, "stream reset clears");
  reject(select());
  {
    auto retired = std::move(cache);
    Check(retired.Current().audit.State() == policy::AuditState::eRejected && store.available == 2,
          "moving a live stream retains its notice");
  }
  Check(store.missing == 3 && store.available == 3 && !store.bad, "stream exit clears once");
  cache = {};
  for (auto state : {db::State::UNKNOWN, db::State::CONFIRMED}) {
    Reset(state);
    reject(select());
    cache = {};
    Check(!store.missing && !store.available && !store.bad, "miss and direct are not audited hints");
  }
}
}  // namespace

int main() try {
  Check(FOREST.ScreenSignature() == SCREEN, "existing DX11 screen signature");
  constexpr feed::MotionProfile profile{.family = feed::motion_policy::Family::eNone, .valid = true};
  CheckAvailability(profile);
  Reset(db::State::CONFIRMED);
  feed::MotionAudits<> cache;
  const auto select = [&](uint64_t frame, feed::ReadingLayout layout, DXGI_FORMAT view = FORMAT) -> auto& {
    return cache.Select(frame, 19, 0, WIDTH, HEIGHT, view, view, layout, profile);
  };
  db::exchange.store(nullptr);
  Check(select(1, FOREST).Learning(), "database unavailable");
  db::exchange.store(Exchange);
  for (UINT n = 2; n < 300; ++n) {
    auto& item = select(n, FOREST);
    const auto probe = cache.Probe(n);
    Check(item.learned.Direct() && item.audit.Best() == 1 && item.audit.FlipKnown()
              && !item.audit.Pairs() && !probe.seed && !probe.watch && !cache.NeedsAlternate(n),
          "direct rule bypasses both watch and candidate comparison");
    nexus::bridge::MotionFeedback feedback;
    uint64_t direct_motion = 0;
    Check(cache.TakeFeedback(feedback, n, &direct_motion) && feedback.standing_motion == 19
              && feedback.accepted_motion == 19 && direct_motion == 19,
          "maintain the actual direct selection without reporting a fresh measurement");
  }
  Check(store.lookups == 1 && !store.proofs && !store.conflicts && !store.bad
            && store.last.api == db::Api::DX11 && store.last.layout == SCREEN, "single lookup after late initialization");
  {
    policy::Hypothesis declared[policy::kMaxHypotheses]{};
    const auto count = policy::BuildDeclaredHypotheses(FORMAT, 1.f, 1.f, declared);
    policy::Audit audit;
    feed::LearnedMotion learned;
    learned.Start(profile, audit, FORMAT, count, declared, FOREST);
    Check(count && !learned.Direct() && !audit.Hinted() && store.lookups == 1, "no override for SDK declarations");
  }
  cache.Select(300, 20, 0, WIDTH, HEIGHT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, FOREST, profile);
  const auto& direct = select(301, FOREST);
  const auto mixed = cache.Probe(301);
  Check(direct.learned.Direct() && mixed.rotating && mixed.seed && !mixed.watch && !cache.NeedsAlternate(301),
        "only seed the frame needed by a different rotating attachment");
  db::exchange.store(nullptr);
  Check(select(302, FOREST).Learning(), "teardown drops a loaded rule");
  db::exchange.store(Exchange);
  auto changed = FOREST;
  changed.offset = true;
  store.reading.state = db::State::UNKNOWN;
  Check(select(303, changed).Learning() && store.last.layout != SCREEN, "new origin retires direct selection");
  Check(select(304, FOREST, DXGI_FORMAT_R32G32_FLOAT).Learning() && store.last.format == DXGI_FORMAT_R32G32_FLOAT,
        "typed view must match");
  const auto before = store.lookups;
  Check(select(305, {.route = Route::VULKAN}).Learning() && store.lookups == before, "unidentified pass");
  Reset(db::State::CONFIRMED);
  store.reading.recipe.Set("unavailable");
  Check(select(306, FOREST).Learning(), "unsupported name");
  cache = {};
  Reset(db::State::CONFIRMED);
  store.reading.recipe.count = 1;
  Check(select(307, changed).Learning(), "unexpected parameters");
  Reset(db::State::LEARNING);
  store.promote = true;
  auto& trial = select(308, FOREST);
  Check(trial.audit.Hinted() && trial.audit.Measured() == 1 && trial.Learning(), "hint has no proof");
  for (UINT n = 0; n < policy::kRejectAuditPairs; ++n) cache.Add(trial, {}, n, {});
  Check(!store.conflicts && !store.proofs, "uninformative frames cannot contradict a hint");
  policy::AuditPair pair{.samples = 4000, .still = 40000};
  std::fill_n(pair.warped, trial.count, pair.still);
  pair.warped[3] = 1000;
  for (UINT n = 0; n < policy::kMinAuditPairs; ++n) cache.Add(trial, pair, n, {});
  Check(!store.bad && store.conflicts == 1 && store.proofs == 1 && store.lookups == 2
            && trial.audit.Best() == 3 && trial.learned.Direct(), "independent correction and local promotion");
  uint64_t measured = 19;
  nexus::bridge::MotionFeedback feedback;
  Check(cache.TakeFeedback(feedback, 308, &measured) && feedback.accepted_motion == 19 && !measured,
        "promotion cannot reclassify the prior measured result");
  for (UINT n = 0; n < policy::kWatchEveryFrames; ++n) cache.Add(trial, pair, n, {});
  Check(!trial.audit.Windows() && store.proofs == 1, "no stale receipt or self-proof");
  cache = {};
  Reset(db::State::CONFIRMED);
  for (UINT n = 310; n < 400; ++n) {
    const bool known = n % 2 == 0;
    store.reading.state = known ? db::State::CONFIRMED : db::State::UNKNOWN;
    auto& item = select(n, known ? FOREST : changed);
    Check(item.learned.Direct() == known && item.Learning() != known, "independent rotating layouts");
  }
  Check(store.lookups == 2, "one lookup per layout on the same rotating texture");
  for (auto route : {Route::DX12, Route::TAA_DX12, Route::VULKAN, Route::CARRIER}) {
    Reset(db::State::CONFIRMED);
    store.reading.source = db::Source::LOCAL;
    auto& item = select(400, {.route = route, .upside_down = true, .source_layout = 18});
    Check(item.learned.Direct() && item.audit.Best() == feed::TurnedReading(1, item.count, item.readings, true),
          "screen-relative sign and row conversion");
    if (route == Route::CARRIER) {
      Check(store.last.api == db::Api::SOURCE && store.last.route == db::Route::CARRIER, "carrier retains real source API");
    } else {
      Check(store.last.api == (route == Route::VULKAN ? db::Api::VULKAN : db::Api::DX12), "native graphics API");
    }
  }
  std::puts("MOCK motion.decode late-load, keyed layouts, invalid recipe, learning, correction and promotion passed");

  std::vector<uint32_t> pixels(WIDTH * HEIGHT, VECTOR);
  pixels[1] = 0;
  {
    namespace dx11 = feed::dx11;
    Reset(db::State::CONFIRMED);
    dx11::ComPtr<ID3D11Device> device;
    dx11::ComPtr<ID3D11DeviceContext> context;
    dx11_scene_test::CreateDevice(0, nullptr, 0, &device, &context);
    dx11::Pass pass{.frame = {.epoch = 1, .width = WIDTH, .height = HEIGHT}, .input_count = 2};
    pass.shader.generation = 1;
    pass.graph = {.temporal = true, .accepted = true, .layout = FOREST.pass, .color = 0,
                  .motion = 1, .width = WIDTH, .height = HEIGHT};
    dx11::Resources resources{};
    for (UINT i = 0; i < 2; ++i) {
      const auto format = (i ? FORMAT : DXGI_FORMAT_R8G8B8A8_UNORM);
      D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                               .Format = format, .SampleDesc = {1}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
      const D3D11_SUBRESOURCE_DATA init{.pSysMem = pixels.data(), .SysMemPitch = WIDTH * 4};
      auto& texture = resources.inputs[i];
      dx11::ComPtr<ID3D11ShaderResourceView> view;
      Check(SUCCEEDED(device->CreateTexture2D(&desc, &init, &texture))
                && SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)), "DX11 source");
      context->PSSetShaderResources(i, 1, view.GetAddressOf());
      pass.inputs[i] = {.id = dx11::internal::SurfaceId(texture.Get()), .slot = i, .width = WIDTH,
                        .height = HEIGHT, .format = format};
    }
    dx11::MotionAudit audit;
    dx11::AuditedMotion sample;
    for (UINT n = 1; n <= 2 * policy::kWatchEveryFrames + 2; ++n) {
      pass.frame.sequence = n;
      Check(audit.Observe(context.Get(), pass, resources, &sample) && !audit.Measured(pass.inputs[1].id)
                && sample.motion && sample.coverage
                && sample.receipt_queued && !audit.ByMovers(), "DX11 direct decode and live coverage");
    }
    const auto read = [&](ID3D11Texture2D* texture, void* bytes, UINT length) {
      D3D11_TEXTURE2D_DESC desc{};
      texture->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.BindFlags = 0;
      dx11::ComPtr<ID3D11Texture2D> staging;
      Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "DX11 staging");
      context->CopyResource(staging.Get(), texture);
      D3D11_MAPPED_SUBRESOURCE mapped{};
      Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "DX11 completion");
      std::memcpy(bytes, mapped.pData, length);
      context->Unmap(staging.Get(), 0);
    };
    std::array<uint8_t, 2> coverage{};
    uint32_t first{};
    read(sample.motion.Get(), &first, sizeof(first));
    read(sample.coverage.Get(), coverage.data(), 2);
    Check(first == DECODED && coverage[0] == 2 && coverage[1] == 0, "DX11 actual vector and sparse mask");
    Check(!audit.Pairs() && !audit.Skipped() && !audit.WatchWindows() && !audit.CollectPending(context.Get())
              && !store.bad && !store.proofs && store.lookups == 1, "DX11 no GPU audit or self-proof");
    context->ClearState();
    ++pass.frame.sequence;
    Check(!audit.Observe(context.Get(), pass, resources, &sample) && !sample.motion && !store.conflicts,
          "DX11 missing binding suppresses delivery without invalidating the rule");
    std::puts("WARP DX11 motion.decode RG16F signed UV, sparse mask, missing binding and zero audit passed");
  }
  {
    Reset(db::State::CONFIRMED);
    d3d12_test::Gpu gpu(false, WIDTH, HEIGHT);
    auto color = gpu.Texture(WIDTH, HEIGHT);
    auto motion = gpu.Texture(WIDTH, HEIGHT, FORMAT);
    auto transfer = gpu.CreateTextureTransfer(motion.Get());
    constexpr auto COMMON = D3D12_RESOURCE_STATE_COMMON;
    gpu.Transition(motion.Get(), COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(motion.Get(), transfer, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * 4, WIDTH * 4);
    gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, COMMON);
    nexus::bridge::MotionAudit12 audit;
    audit.SetReadingLayout({.route = Route::VULKAN, .source_layout = 18});
    nexus::temporal_backend::SparseMotionDx12 sparse;
    for (UINT n = 1; n <= policy::kWatchEveryFrames + 2; ++n) {
      auto* out = audit.Record(gpu.device.Get(), gpu.list.Get(), color.Get(), motion.Get(), 21, n, n - 1,
                               0, gpu.serial, gpu.serial + 1, WIDTH, HEIGHT, COMMON, COMMON, FORMAT,
                               feed::motion_policy::Family::eNone, &sparse);
      Check((out != nullptr) == (n > 1) && !audit.HasPending() && !audit.PendingCosts(0), "DX12 real history only");
      if (n > 1) {
        Check(sparse.packed == motion.Get() && sparse.scale_x < 0 && sparse.scale_y < 0, "DX12 sparse source preserved");
      }
      if (n == 2) {
        auto readback = gpu.CreateTextureTransfer(out);
        gpu.Transition(out, COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(out, readback);
        gpu.Transition(out, D3D12_RESOURCE_STATE_COPY_SOURCE, COMMON);
        gpu.Submit();
        const auto bytes = gpu.ReadTexture(readback);
        uint32_t first{};
        std::memcpy(&first, bytes.data(), sizeof(first));
        Check(first == DECODED, "DX12 actual signed UV");
      } else {
        gpu.Submit();
      }
    }
    Check(!store.bad && store.lookups == 1 && !store.proofs && !audit.WatchWindows() && !audit.Pairs(),
          "DX12 zero GPU audit or self-proof");
    std::puts("WARP DX12 Vulkan route, signed UV, sparse source, linked history and zero audit passed");
  }
  db::exchange.store(nullptr);
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "FAIL %s\n", error.what());
  return 1;
}
