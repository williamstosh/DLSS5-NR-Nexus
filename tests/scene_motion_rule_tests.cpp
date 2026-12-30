/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../bridge/scene_audit_dx12.hpp"
#include "../temporal/scene_audit_dx11.hpp"
#include "d3d12_test_gpu.hpp"
#include "dx11_scene_test_gpu.hpp"
#include "scene_motion_rule_cost.hpp"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace nexus = renodx::addons::dlss5;
namespace feed = nexus::scene_feed;
namespace dx11 = feed::dx11;
namespace db = feed::database;
namespace policy = ::scene_feed::live_policy;
using d3d12_test::Check;
using DirectX::PackedVector::XMConvertHalfToFloat;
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

dx11::Pass BindMotion(ID3D11Device* device, ID3D11DeviceContext* context, UINT width, UINT height,
                      const std::vector<uint32_t>& pixels, dx11::Resources& resources) {
  dx11::Pass pass{.frame = {.epoch = 1, .width = width, .height = height}, .input_count = 2};
  pass.shader.generation = 1;
  pass.graph = {.temporal = true, .accepted = true, .layout = FOREST.pass, .color = 0,
                .motion = 1, .width = width, .height = height};
  for (UINT i = 0; i < 2; ++i) {
    const auto format = (i ? FORMAT : DXGI_FORMAT_R8G8B8A8_UNORM);
    D3D11_TEXTURE2D_DESC desc{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
                             .Format = format, .SampleDesc = {1}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    const D3D11_SUBRESOURCE_DATA init{.pSysMem = pixels.data(), .SysMemPitch = width * 4};
    auto& texture = resources.inputs[i];
    dx11::ComPtr<ID3D11ShaderResourceView> view;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, &init, &texture))
              && SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)), "DX11 source");
    context->PSSetShaderResources(i, 1, view.GetAddressOf());
    pass.inputs[i] = {.id = dx11::internal::SurfaceId(texture.Get()), .slot = i, .width = width,
                      .height = height, .format = format};
  }
  return pass;
}

int MeasureCost(int argc, char** argv) {
  using DirectX::PackedVector::XMConvertFloatToHalf;
  constexpr UINT W = 3840, H = 2160, HOLES = W / 8, PIXELS = W * H;
  dx11::ComPtr<ID3D11Device> device;
  dx11::ComPtr<ID3D11DeviceContext> context;
  const bool hardware = dx11_scene_test::CreateDevice(argc, argv, 0, &device, &context);
  const char* evidence = hardware ? "NATIVE_GPU" : "WARP";
  std::printf("%s source=synthetic extent=%ux%u format=RG16F screen=%016llx reading=%s "
              "native=%u unknown=%u camera=0\n", evidence, W, H, SCREEN, NAME, PIXELS - HOLES * H, HOLES * H);
  std::puts("timing gpu=Observe_including_queued_copies cpu=QPC poll=after_completion wait=excluded "
            "through_delivery=includes_initialization steady_order=AB_BA");
  // Two separately translating bands make the signs and row order
  // observable. The left strip contains only unwritten velocity.
  std::vector<uint32_t> velocity(PIXELS), color(PIXELS);
  const auto shift = [](UINT y) { return y < H / 2 ? std::array{4, 2} : std::array{-6, 4}; };
  for (UINT y = 0; y < H; ++y) {
    const auto [x_step, y_step] = shift(y);
    const uint32_t vector = XMConvertFloatToHalf(-float(x_step) / W)
                            | uint32_t(XMConvertFloatToHalf(-float(y_step) / H)) << 16;
    std::fill_n(velocity.begin() + y * W + HOLES, W - HOLES, vector);
  }
  dx11::Resources resources{};
  auto pass = BindMotion(device.Get(), context.Get(), W, H, velocity, resources);
  const auto picture = [&] {
    const auto frame = static_cast<int>(pass.frame.sequence);
    for (UINT y = 0; y < H; ++y) {
      const auto [x_step, y_step] = shift(y);
      const auto b = (y + frame * y_step) >> 1;
      for (UINT x = 0; x < W; ++x) {
        const auto a = (x + frame * x_step) >> 1;
        UINT noise = a * 0x219C8975u ^ b * 0xF32119DBu;
        noise ^= noise >> 13;
        noise *= 0x85EBCA6Bu;
        color[y * W + x] = noise >> 31 ? 0xffffffffu : 0xff000000u;
      }
    }
    context->UpdateSubresource(resources.inputs[0].Get(), 0, nullptr, color.data(), W * 4, 0);
  };
  motion_cost::Timer timer(device.Get(), context.Get());
  motion_cost::Arm counted(device.Get()), direct(device.Get());
  const auto poll = [&] {
    const auto start = motion_cost::Now();
    const auto receipt = counted.audit.Poll(context.Get(), pass.frame.sequence, pass.frame.epoch);
    counted.sample.poll = static_cast<double>(motion_cost::Now() - start) * timer.us;
    Check(receipt && receipt->native_pixels == PIXELS - HOLES * H && receipt->unknown_pixels == HOLES * H
              && !receipt->reconstructed_pixels && receipt->motion == counted.result.motion
              && receipt->coverage == counted.result.coverage, "same-frame counted coverage");
  };
  // Start with no reading. Count actual comparisons rather than seeding
  // PROVEN, and keep the cold GPU work out of the paired steady samples.
  Reset(db::State::UNKNOWN);
  store.reading.recipe = {};
  UINT audits = 0;
  UINT64 cold_threads = 0;
  double cold_gpu = 0., cold_submit = 0., cold_read = 0.;
  while (!counted.delivered) {
    Check(++pass.frame.sequence <= policy::kRejectAuditPairs + 2, "cold DX11 reading did not converge");
    picture();
    timer.Measure(pass, resources, {&counted});
    cold_threads += counted.sample.threads;
    cold_gpu += counted.sample.gpu;
    cold_submit += counted.sample.submit;
    const auto start = motion_cost::Now();
    if (counted.audit.CollectPending(context.Get())) {
      cold_read += static_cast<double>(motion_cost::Now() - start) * timer.us;
      ++audits;
    }
  }
  Check(counted.audit.Measured(pass.inputs[1].id) && counted.result.receipt_queued
            && !store.bad && store.last.layout == SCREEN && store.proofs == 1
            && std::string_view(store.reading.recipe.value) == NAME, "image proof matches the signed UV reading");
  poll();
  std::printf("cold through_delivery=%llu pairs=%u audit_reads=%u cs_invocations=%llu "
              "gpu_total_us=%.4f submit_total_us=%.4f audit_read_total_us=%.4f poll_ready_us=%.4f\n",
              pass.frame.sequence, counted.audit.Pairs(), audits, cold_threads,
              cold_gpu, cold_submit, cold_read, counted.sample.poll);

  // The other instance sees the same bound images and a confirmed rule.
  // Changing the store does not reconfigure the already measured instance.
  Reset(db::State::CONFIRMED);
  timer.Measure(pass, resources, {&direct});
  Check(direct.delivered && direct.result.motion && direct.result.coverage
            && direct.sample.threads == PIXELS && !direct.result.receipt_queued
            && !direct.audit.CollectPending(context.Get()) && !direct.audit.Pairs(), "first direct decode");
  std::printf("direct through_delivery=1 pairs=0 audit_reads=0 cs_invocations=%llu "
              "gpu_total_us=%.4f submit_total_us=%.4f\n", direct.sample.threads, direct.sample.gpu, direct.sample.submit);

  std::vector<double> counted_gpu, direct_gpu, counted_cpu, direct_cpu, ready, gpu_delta, cpu_delta;
  constexpr size_t PAIRS = 48;
  constexpr UINT WARM = 2;
  UINT warm = 0, probes = 0;
  while (direct_gpu.size() < PAIRS) {
    ++pass.frame.sequence;
    const bool probe = pass.frame.sequence % policy::kWatchEveryFrames < 2;
    if (probe) picture();
    const bool first = direct_gpu.size() % 2 == 0;
    if (first) timer.Measure(pass, resources, {&counted, &direct});
    else timer.Measure(pass, resources, {&direct, &counted});
    Check(counted.delivered && direct.delivered && counted.result.receipt_queued && !direct.result.receipt_queued
              && counted.result.motion && direct.result.motion && counted.result.coverage && direct.result.coverage
              && direct.sample.threads == PIXELS && !direct.audit.CollectPending(context.Get()), "paired DX11 decode");
    poll();
    if (probe) {
      Check(counted.sample.threads > PIXELS, "scheduled luma or comparison missing");
      counted.audit.CollectPending(context.Get());
      ++probes;
      continue;
    }
    Check(counted.sample.threads == PIXELS, "extra compute in timed coverage arm");
    if (warm < WARM) {
      ++warm;
      continue;
    }
    counted_gpu.push_back(counted.sample.gpu);
    direct_gpu.push_back(direct.sample.gpu);
    counted_cpu.push_back(counted.sample.submit);
    direct_cpu.push_back(direct.sample.submit);
    ready.push_back(counted.sample.poll);
    // The first submission after a flush can cost more on either arm.
    // Average each AB and BA block before reporting the difference.
    if (!first) {
      const auto previous = direct_gpu.size() - 2;
      gpu_delta.push_back(.5 * (counted_gpu[previous] - direct_gpu[previous] + counted.sample.gpu - direct.sample.gpu));
      cpu_delta.push_back(.5 * (counted_cpu[previous] - direct_cpu[previous] + counted.sample.submit - direct.sample.submit));
    }
    std::printf("pair=%zu sequence=%llu first=%s gpu_counted_us=%.4f gpu_direct_us=%.4f "
                "submit_counted_us=%.4f submit_direct_us=%.4f poll_ready_us=%.4f\n", direct_gpu.size(),
                pass.frame.sequence, first ? "counted" : "direct", counted.sample.gpu, direct.sample.gpu,
                counted.sample.submit, direct.sample.submit, counted.sample.poll);
  }
  Check(!store.bad && !store.conflicts && !store.proofs && store.lookups == 1 && store.last.layout == SCREEN
            && !direct.audit.Pairs() && !direct.audit.WatchWindows()
            && !direct.audit.Poll(context.Get(), pass.frame.sequence, pass.frame.epoch), "no direct re-audit or receipt");
  for (auto* arm : {&counted, &direct}) {
    motion_cost::CheckPlane<uint8_t>(device.Get(), context.Get(), arm->result.coverage.Get(), W, H,
                                    [&](UINT i) { return velocity[i] ? 2 : 0; });
    motion_cost::CheckPlane<uint32_t>(device.Get(), context.Get(), arm->result.motion.Get(), W, H,
                                     [&](UINT i) { return velocity[i] ? velocity[i] ^ 0x80008000u : 0u; });
  }
  motion_cost::Report("gpu.counted", std::move(counted_gpu));
  motion_cost::Report("gpu.direct", std::move(direct_gpu));
  motion_cost::Report("gpu.ab_ba_counted_minus_direct", std::move(gpu_delta));
  motion_cost::Report("cpu.submit.counted", std::move(counted_cpu));
  motion_cost::Report("cpu.submit.direct", std::move(direct_cpu));
  motion_cost::Report("cpu.submit.ab_ba_counted_minus_direct", std::move(cpu_delta));
  motion_cost::Report("cpu.counted.poll_ready", std::move(ready));
  std::printf("PASS %s synthetic DX11 motion cost pairs=%zu excluded_warm=%u excluded_probe=%u "
              "cs_invocations_per_arm=%u full_plane_uv_errors=0 full_plane_mask_errors=0\n",
              evidence, PAIRS, warm, probes, PIXELS);
  db::exchange.store(nullptr);
  return 0;
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc >= 2 && std::string_view(argv[1]) == "--measure-cost") return MeasureCost(argc - 1, argv + 1);
  Check(argc == 1, "Usage: fixture [--measure-cost [--hardware]]");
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
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto decoder = item.learned.Decoder();
    Check(decoder.direct && decoder.layout == SCREEN && decoder.format == FORMAT
              && decoder.method == db::RuleUse::Method::DECODE && decoder.source == db::Source::SHARED,
          "The Forest retains the selected shared decoder without repeating a lookup");
#endif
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
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(bool(item.learned.Decoder().layout) == known && item.learned.Decoder().start_qpc,
          "rotating layouts keep the reading clock without retaining a stale database decoder");
#endif
  }
  Check(store.lookups == 2, "one lookup per layout on the same rotating texture");
  for (auto route : {Route::DX12, Route::TAA_DX12, Route::VULKAN, Route::CARRIER}) {
    Reset(db::State::CONFIRMED);
    store.reading.source = db::Source::LOCAL;
    auto& item = select(400, {.route = route, .upside_down = true, .source_layout = 18});
    Check(item.learned.Direct() && item.audit.Best() == feed::TurnedReading(1, item.count, item.readings, true),
          "screen-relative sign and row conversion");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(item.learned.Decoder().source == db::Source::LOCAL && item.learned.Decoder().layout == store.last.layout,
          "local decoder belongs to the current API");
#endif
    if (route == Route::CARRIER) {
      Check(store.last.api == db::Api::SOURCE && store.last.route == db::Route::CARRIER, "carrier retains real source API");
    } else {
      Check(store.last.api == (route == Route::VULKAN ? db::Api::VULKAN : db::Api::DX12), "native graphics API");
    }
  }
  std::puts("MOCK motion.decode late-load, keyed layouts, invalid recipe, learning, correction and promotion passed");

  {
    constexpr feed::MotionProfile unity{.family = feed::motion_policy::Family::eUnityBuiltIn, .valid = true};
    constexpr feed::ReadingLayout unbound{.route = Route::DX11, .upside_down = true};
    Reset(db::State::CONFIRMED);
    cache = {};
    Check(!select(401, unbound).audit.Hinted() && !store.lookups, "unknown engine has no family lookup");
    for (UINT n = 402; n < 450; ++n) {
      const auto& item = cache.Select(n, 19, 0, WIDTH, HEIGHT, FORMAT, FORMAT, unbound, unity);
      Check(item.Learning() && !item.learned.Direct() && !item.audit.FlipKnown()
                && item.audit.Measured() == feed::TurnedReading(1, item.count, item.readings, true),
            "late family override is a screen-relative hint even with confirmed metadata");
    }
    Check(store.lookups == 1 && store.last.layout == 0x004d464753454505ull && store.last.api == db::Api::DX11
              && !store.proofs && !store.conflicts && !store.bad, "one family lookup without self-proof");
    auto& exact = cache.Select(450, 20, 0, WIDTH, HEIGHT, FORMAT, FORMAT, FOREST, unity);
    Check(exact.learned.Direct() && store.lookups == 2 && store.last.layout == SCREEN, "producer wins over family");
    Check(store.reading.recipe.Set("unsupported"), "unknown family reading");
    const auto& fallback = cache.Select(451, 21, 0, WIDTH, HEIGHT, FORMAT, FORMAT, unbound, unity);
    policy::Hypothesis usual;
    Check(feed::motion_policy::UsualReading(unity.family, FORMAT, usual) && fallback.audit.Hinted()
              && fallback.audit.Measured() == feed::TurnedReading(
                  feed::motion_policy::IndexOf(fallback.readings, fallback.count, usual), fallback.count, fallback.readings, true),
          "incompatible prior retains the existing engine default");
    cache = {};
  }
  std::puts("MOCK motion-family override, late selection and producer priority passed");

  constexpr auto PACKED = DXGI_FORMAT_R16G16B16A16_SNORM;
  const auto yz = feed::ParseMotionEncoding("srv.yz.ndc+-.current", true);
  const auto xy = feed::ParseMotionEncoding("srv.xy.ndc+-.current", true);
  Check(yz.Supported(PACKED) && !yz.Supported(FORMAT) && !yz.Supported(DXGI_FORMAT_R16G16B16A16_UNORM)
            && yz.yz && !xy.yz && xy.CurrentJitter() && xy.UvScale(WIDTH, HEIGHT) == std::array{.5f, -.5f},
        "packed view and NDC signs");
  Check(!feed::ParseMotionEncoding("srv.yz", true).Direct()
            && FOREST.RuleSignature(true) != FOREST.RuleSignature()
            && !feed::ParseMotionEncoding("srv.xy.ndc+-", false).Direct()
            && !feed::ParseMotionEncoding("srv.zw", true).Supported(PACKED)
            && feed::ParseMotionEncoding("srv.xy.uv--", true).UvScale(WIDTH, HEIGHT) == std::array{-1.f, -1.f}
            && feed::ParseMotionEncoding("srv.xy.height--", true).UvScale(WIDTH, HEIGHT)
                == std::array{-float(HEIGHT) / WIDTH, -1.f},
        "location alone has no proof and height uses the active image");
  const auto objects = feed::ParseMotionEncoding("srv.xy.ue4", true);
  const auto squared = feed::ParseMotionEncoding("srv.xy.ue5", true);
  Check(objects.Supported(DXGI_FORMAT_R16G16_UNORM) && !objects.Supported(PACKED) && !objects.Linear()
            && policy::DecodeOf(objects.Reading(), WIDTH, HEIGHT).marker
            && policy::DecodeOf(squared.Reading(), WIDTH, HEIGHT).curve == 1, "engine bias and sparse marker");
  std::vector<std::array<int16_t, 4>> packed(WIDTH * HEIGHT, {-4096, 8192, -16384, 0});
  packed[1] = {};
  constexpr float JITTER_X = .3125f, JITTER_Y = -.3515625f;
  const auto check_uv = [](const std::array<uint16_t, 2>& actual, float u, float v) {
    Check(std::abs(XMConvertHalfToFloat(actual[0]) - u) < .00014f
              && std::abs(XMConvertHalfToFloat(actual[1]) - v) < .00014f, "actual channel, sign and current phase");
  };

  std::vector<uint32_t> pixels(WIDTH * HEIGHT, VECTOR);
  pixels[1] = 0;
  pixels[2] = 0x7e00u;  // Invalid half-float, not a stationary vector.
  {
    Reset(db::State::CONFIRMED);
    dx11::ComPtr<ID3D11Device> device;
    dx11::ComPtr<ID3D11DeviceContext> context;
    dx11_scene_test::CreateDevice(0, nullptr, 0, &device, &context);
    dx11::Resources resources{};
    auto pass = BindMotion(device.Get(), context.Get(), WIDTH, HEIGHT, pixels, resources);
    dx11::MotionAudit audit;
    dx11::AuditedMotion sample;
    for (UINT n = 1; n <= 2 * policy::kWatchEveryFrames + 2; ++n) {
      pass.frame.sequence = n;
      Check(audit.Observe(context.Get(), pass, resources, &sample) && !audit.Measured(pass.inputs[1].id)
                && sample.motion && sample.coverage
                && !sample.receipt_queued && !audit.ByMovers(), "DX11 direct decode needs no coverage readback");
#if defined(NR_NEXUS_DEV_CONTROL)
      Check(sample.motion_id == pass.inputs[1].id && sample.decoder.layout == store.last.layout && sample.decoder.direct,
            "DX11 publication retains the selected resource and decoder");
#endif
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
    std::array<uint8_t, 3> coverage{};
    uint32_t first{};
    read(sample.motion.Get(), &first, sizeof(first));
    read(sample.coverage.Get(), coverage.data(), sizeof(coverage));
    Check(first == DECODED && coverage == std::array<uint8_t, 3>{2, 0, 0}, "DX11 native, sparse and invalid mask");
    bool pending = true;
    Check(!audit.Poll(context.Get(), pass.frame.sequence, pass.frame.epoch, &pending) && !pending,
          "direct decode has no pending or completed receipt");
    Check(!audit.Pairs() && !audit.Skipped() && !audit.WatchWindows() && !audit.CollectPending(context.Get())
              && !store.bad && !store.proofs && store.lookups == 1, "DX11 no GPU audit or self-proof");
    auto& texture = resources.inputs[1];
    const std::vector<uint32_t> empty(pixels.size());
    context->UpdateSubresource(texture.Get(), 0, nullptr, empty.data(), WIDTH * 4, 0);
    ++pass.frame.sequence;
    Check(audit.Observe(context.Get(), pass, resources, &sample) && sample.motion && sample.coverage
              && !sample.receipt_queued && !sample.camera_fill, "all-empty frame still supplies the current mask");
    read(sample.motion.Get(), &first, sizeof(first));
    read(sample.coverage.Get(), coverage.data(), sizeof(coverage));
    Check(!first && coverage == std::array<uint8_t, 3>{}, "empty mask cannot certify zero or reuse a prior vector");
    D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                             .Format = PACKED, .SampleDesc = {1}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    const D3D11_SUBRESOURCE_DATA init{.pSysMem = packed.data(), .SysMemPitch = WIDTH * 8};
    dx11::ComPtr<ID3D11ShaderResourceView> velocity;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, &init, &texture))
              && SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &velocity)), "packed DX11 source");
    context->PSSetShaderResources(1, 1, velocity.GetAddressOf());
    pass.inputs[1] = {.id = dx11::internal::SurfaceId(texture.Get()), .slot = 1, .width = WIDTH,
                      .height = HEIGHT, .format = PACKED, .motion_encoding = yz};
    ++pass.frame.sequence;
    Check(audit.Observe(context.Get(), pass, resources, &sample) && !sample.motion,
          "do not publish jittered vectors without their current phase");
    const auto camera = [](bool, bool) {
      dx11::SceneCameraEvidence evidence;
      evidence.current_phase_known = true;
      evidence.jitter_x = JITTER_X;
      evidence.jitter_y = JITTER_Y;
      return evidence;
    };
    for (UINT n = 0; n <= policy::kWatchEveryFrames; ++n) {
      ++pass.frame.sequence;
      Check(audit.Observe(context.Get(), pass, resources, &sample, {}, false, camera)
                && sample.motion && !sample.receipt_queued && sample.convention_known && sample.raw_includes_jitter
                && !audit.WatchWindows() && !audit.Pairs() && !audit.CollectPending(context.Get()),
            "known YZ velocity needs no luma or prior jitter");
    }
    std::array<uint16_t, 2> uv{};
    read(sample.motion.Get(), uv.data(), sizeof(uv));
    check_uv(uv, .125f + JITTER_X / WIDTH, .25f + JITTER_Y / HEIGHT);
    read(sample.coverage.Get(), coverage.data(), sizeof(coverage));
    Check(coverage[1] == 2, "dense zero is still a game vector");
    Check(store.lookups == 1 && !store.proofs, "shader proof avoids a competing image recipe");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(!sample.decoder.layout, "shader-declared motion does not consume a motion.decode lookup");
#endif
    std::puts("WARP DX11 packed YZ signed NDC with current-only jitter and zero audit passed");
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
#if defined(NR_NEXUS_DEV_CONTROL)
        Check(audit.Decoder().source == db::Source::SHARED && audit.Decoder().layout == store.last.layout,
              "decoded image retains its database source");
#endif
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
    audit.SetReadingLayout({.route = Route::TAA_DX12, .pass = 36});
    const auto upload = [&](ID3D12Resource* texture, const auto& values) {
      auto copy = gpu.CreateTextureTransfer(texture);
      gpu.Transition(texture, COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.UploadTexture(texture, copy, reinterpret_cast<const uint8_t*>(values.data()),
                        values.size() * sizeof(values[0]), WIDTH * sizeof(values[0]));
      gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_DEST, COMMON);
    };
    auto input = gpu.Texture(WIDTH, HEIGHT, PACKED);
    upload(input.Get(), packed);
    uint64_t frame = 0;
    const auto record = [&](const nexus::bridge::MotionAlternates12& inputs) {
      ++frame;
      return audit.Record(gpu.device.Get(), gpu.list.Get(), nullptr, input.Get(), 44, frame, frame - 1,
                          0, gpu.serial, gpu.serial + 1, WIDTH, HEIGHT, COMMON, COMMON, input->GetDesc().Format,
                          feed::motion_policy::Family::eNone, nullptr, &inputs);
    };
    const auto read = [&](const nexus::bridge::MotionAlternates12& inputs) {
      auto* out = record(inputs);
      Check(out && !audit.HasPending() && !audit.PendingCosts(0) && !audit.Pairs(), "immediate shader motion");
      auto copy = gpu.CreateTextureTransfer(out);
      gpu.Transition(out, COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(out, copy);
      gpu.Transition(out, D3D12_RESOURCE_STATE_COPY_SOURCE, COMMON);
      gpu.Submit();
      std::array<std::array<uint16_t, 2>, 2> first{};
      std::memcpy(first.data(), gpu.ReadTexture(copy).data(), sizeof(first));
      return first;
    };
    Check(!record({}), "motion-only pass cannot learn a reading without color");
    nexus::bridge::MotionAlternates12 inputs{.encoding = xy};
    Check(!record(inputs), "no previous picture");
    gpu.Submit();
    Check(!record(inputs), "no current jitter");
    gpu.Submit();
    inputs.phase = policy::JitterOffset{JITTER_X, JITTER_Y};
    const auto dense = read(inputs);
    check_uv(dense[0], -.0625f + JITTER_X / WIDTH, -.125f + JITTER_Y / HEIGHT);
    check_uv(dense[1], JITTER_X / WIDTH, JITTER_Y / HEIGHT);
    inputs.encoding = yz;
    check_uv(read(inputs)[0], .125f + JITTER_X / WIDTH, .25f + JITTER_Y / HEIGHT);
    input = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R16G16_UNORM);
    std::vector<uint32_t> object_pixels(WIDTH * HEIGHT, 0x7fff7fffu);
    object_pixels[1] = 0;
    upload(input.Get(), object_pixels);
    auto depth = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT);
    upload(depth.Get(), std::vector<float>(WIDTH * HEIGHT, .25f));
    nexus::temporal_backend::SceneMotionDx12 projection{.camera = {1, 0, 1, 0, 0, 1, 0, .5f}};
    inputs = {.depth = {.resource = depth.Get(), .format = DXGI_FORMAT_R32_FLOAT, .width = WIDTH, .height = HEIGHT},
              .camera = &projection, .encoding = objects};
    const auto filled = read(inputs);
    check_uv(filled[0], 0, 0);
    check_uv(filled[1], .125f, -.25f);
    Check(store.lookups == 1 && !store.proofs, "DX12 direct velocity avoids learning");
    std::puts("WARP DX12 colorless XY/YZ current NDC, sparse object zero and raw-depth camera fill passed");
  }
  db::exchange.store(nullptr);
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "FAIL %s\n", error.what());
  return 1;
}
