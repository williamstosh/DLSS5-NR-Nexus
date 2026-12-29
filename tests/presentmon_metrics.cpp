/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include "../presentmon_metrics.hpp"
#include "../presentmon_hardware.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace pm = renodx::addons::dlss5::presentmon;
using std::to_string;

namespace {
unsigned checks = 0;
void Check(bool condition, const char* text) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", text);
    std::exit(1);
  }
}

bool Near(std::optional<double> value, double expected) { return value && std::abs(*value - expected) < .00001; }

void Start(pm::Aggregator* a, uint64_t chain = 42, uint64_t hwnd = 700) {
  a->Reset(123, chain, hwnd);
  Check(a->SubmitLine("NPM1 HELLO 1000000 123\r"), "pid + QPC contract");
  Check(a->SubmitLine("NPM1 STATUS ready 0"), "ready");
}

void Present(pm::Aggregator* a, uint64_t start, char outcome, unsigned count,
             uint64_t chain = 42, uint64_t hwnd = 700) {
  Check(a->SubmitLine("NPM1 P " + to_string(chain) + " " + to_string(start) + " " + outcome + " "
                      + to_string(count) + " " + to_string(hwnd) + " 1"), "present receipt");
}

void Display(pm::Aggregator* a, uint64_t start, uint64_t display, char kind,
             const char* receipt = "O -1 -1 -1", uint64_t input = 0, uint64_t chain = 42, std::string group = {}) {
  unsigned raw = (kind == 'B' ? 2 : kind == 'G' ? 50 : kind == 'R' ? 3 : 0);
  Check(a->SubmitLine("NPM1 D " + to_string(chain) + " " + to_string(start) + " " + to_string(display)
                     + " " + kind + " " + to_string(input) + " " + to_string(raw) + " " + receipt + group), "display receipt");
}

void HardwareCadence() {
  pm::Aggregator a;
  const auto scan = [&](uint64_t start, uint64_t stamp, char kind, const char* receipt, uint64_t os) {
    Present(&a, start, 'S', 1);
    Display(&a, start, stamp, kind, receipt, 0, 42, " 0 0 0 " + to_string(os));
  };
  Start(&a);
  scan(100, 200, 'B', "H 0 1 5", 150);
  scan(210, 260, 'R', "H 0 1 5", 240);
  Present(&a, 270, 'S', 1);
  Display(&a, 270, 300, 'G');
  auto m = a.Snapshot(305);
  Check(m.fps && !m.hardware_fps && m.hardware_base == 1 && m.hardware_repeated == 1 && !m.hardware_generated,
        "repeat and OS-only generated image cannot complete a scan interval");
  scan(320, 400, 'G', "H 0 1 8", 360);
  scan(430, 600, 'U', "H 0 1 9", 500);
  m = a.Snapshot(610, false, false);
  Check(!m.hardware_only && Near(m.fps, 3000000. / 350) && Near(m.hardware_fps, 5000)
            && m.hardware_displays == 4 && m.hardware_generated == 1 && m.hardware_base == 1
            && m.hardware_repeated == 1 && m.hardware_unknown == 1 && !m.effective_multiplier,
        "mixed OS cadence and scan-only cadence retain distinct endpoints, counts and clocks on the basic HUD");
  scan(630, 800, 'B', "H 0 1 10", 450);
  Check(!a.Snapshot(810).fps && Near(a.Snapshot(810).hardware_fps, 5000),
        "a reversed OS clock does not contaminate increasing physical scan stamps");
  scan(840, 1000, 'G', "H 0 1 11", 0);
  Check(!a.Snapshot(1010).fps && Near(a.Snapshot(1010).hardware_fps, 5000),
        "missing OS clock cannot remove independent hardware evidence");
  scan(1'600'000, 1'600'100, 'R', "H 0 1 11", 1'600'050);
  Present(&a, 1'610'000, 'S', 1);
  Display(&a, 1'610'000, 1'610'100, 'B');
  Check(a.Snapshot(1'610'200).fresh && !a.Snapshot(1'610'200).hardware_fps,
        "fresh repeats and OS receipts cannot renew stale hardware content");

  for (const char gap : {'S', 'U', 'D'}) {
    Start(&a);
    scan(100, 200, 'B', "H 0 1 1", 180);
    Present(&a, 210, gap, 0);
    scan(300, 400, 'G', "H 0 1 3", 370);
    Check(a.Snapshot(410).hardware_fps.has_value() == (gap == 'D'),
          "known discard preserves elapsed time, every missing display breaks scan continuity");
    scan(450, 500, 'B', "H 0 1 4", 470);
    Check(Near(a.Snapshot(510).hardware_fps, gap == 'D' ? 2000000. / 300 : 10000.),
          "a damaged run needs two new whole-refresh endpoints");
  }
  for (const char* id : {"H 0 1 0", "H 0 1 1", "H 0 1 2"}) {
    Start(&a);
    scan(100, 200, 'B', "H 0 1 2", 180);
    scan(300, 400, 'G', id, 370);
    Check(a.Snapshot(410).fps && !a.Snapshot(410).hardware_fps, "zero, inverted or reused physical ID");
  }
  for (const uint64_t bad : {149, 199, 200}) {
    Start(&a);
    scan(100, 200, 'B', "H 0 1 1", 120);
    scan(150, bad, 'R', "H 0 1 1", 160);
    Present(&a, 230, 'S', 1);
    Display(&a, 230, 250, 'U');
    scan(300, 400, 'G', "H 0 1 3", 360);
    Check(a.Snapshot(410).fps && !a.Snapshot(410).hardware_fps,
          "a repeat with an inverted or tied hardware stamp invalidates scan timing only");
  }
  Start(&a);
  scan(100, 200, 'B', "H 0 1 1", 150);
  scan(300, 290, 'G', "H 0 1 2", 350);
  Check(!a.Snapshot(360).hardware_fps, "scan cannot precede its own submission");
  scan(4'000'300, 4'000'400, 'B', "H 0 1 3", 4'000'380);
  Check(!a.Snapshot(4'000'410).hardware_fps, "one new hardware sample after window eviction");
  scan(4'000'500, 4'000'600, 'B', "H 0 1 4", 4'000'580);
  Check(Near(a.Snapshot(4'000'610).hardware_fps, 5000), "bad hardware evidence ages out of the rolling window");
  Present(&a, 4'000'620, 'S', 1, 42, 888);
  Display(&a, 4'000'620, 4'000'650, 'B', "H 0 1 5");
  Check(a.Snapshot(4'000'660).ambiguous && !a.Snapshot(4'000'660).hardware_fps,
        "a conflicting output HWND invalidates the hardware rate");

  Start(&a);
  scan(100, 200, 'B', "H 0 1 1", 220);
  Present(&a, 2'000'000, 'S', 1);
  Display(&a, 2'000'000, 2'000'050, 'G');
  scan(4'000'010, 4'000'110, 'U', "H 0 1 3", 4'000'090);
  m = a.Snapshot(4'000'200);
  Check(m.fps && m.displayed == 3 && !m.hardware_fps && m.hardware_displays == 1 && m.hardware_unknown == 1
            && !m.hardware_base, "a newer OS estimate cannot retain an expired scan in the hardware window");
  scan(4'000'220, 4'000'310, 'B', "H 0 1 4", 4'000'300);
  Check(Near(a.Snapshot(4'000'320).hardware_fps, 5000) && a.SubmitLine("NPM1 STATUS lost 1")
            && !a.Snapshot(4'000'330).hardware_fps && !a.Snapshot(4'000'330).hardware_displays,
        "collector loss clears active hardware evidence");
  scan(4'000'350, 4'000'410, 'B', "H 0 1 5", 4'000'400);
  a.Retarget(42, 700, 4'000'420);
  scan(4'000'415, 4'000'440, 'G', "H 0 1 6", 4'000'430);
  scan(4'000'450, 4'000'520, 'B', "H 0 1 7", 4'000'510);
  m = a.Snapshot(4'000'530);
  Check(!m.hardware_fps && m.hardware_displays == 1 && m.hardware_base == 1,
        "a delayed scan from the preceding output epoch cannot complete an interval");
}
}  // namespace

int main() {
  namespace hw = pm::hardware;
  {
    hw::Subscription power;
    const hw::Request first{3, 0x123456789ULL, true};
    const auto control=hw::RequestLine(first);
    Check(hw::ParseRequest(std::string_view(control).substr(0,control.size()-1))==first,
          "board power request retains full LUID and revision");
    Check(!hw::ParseRequest("NPM1 HQ 0 0 1") && !hw::ParseRequest("NPM1 HQ 3 0 1"),
          "invalid optional request cannot start a board sampler");
    power.Retarget(first);
    power.ProtocolUnavailable();
    Check(power.Read(1,1000000).state==hw::State::PROTOCOL_UNAVAILABLE,
          "old collector frame protocol remains usable without hardware");
    hw::Sample sample{.revision=first.revision,.luid=first.luid,.qpc=2000000,.begin_qpc=1000000,
        .milliwatts=0,.state=hw::State::CURRENT,.provider=hw::Provider::NVML,.scope=hw::Scope::BOARD};
    sample.adapter_name[0]='G'; sample.adapter_name[1]='P'; sample.adapter_name[2]='U';
    const auto line=[&]{
      auto wire=hw::SampleLine(sample);wire.pop_back();return wire;
    };
    Check(hw::ParseSample(line())==sample && power.Submit(line())
              && hw::CurrentBoardPower(power.Read(2000001,1000000)),
          "genuine zero with actual board scope, source, interval and identity is a valid receipt");
    Check(power.Read(5000001,1000000).state==hw::State::STALE,"old power expires without falsifying a zero");
    auto mixed=sample;mixed.luid++;
    auto wire=hw::SampleLine(mixed);wire.pop_back();
    Check(power.Submit(wire) && power.Read(2000001,1000000).luid==first.luid,
          "another adapter's receipt cannot replace the selected board");
    power.Retarget({4,first.luid+1,true});
    Check(power.Submit(line()) && !hw::CurrentBoardPower(power.Read(2000000,1000000)),
          "retarget immediately invalidates the prior board");
    sample.revision=4;sample.luid++;sample.scope=hw::Scope::CHIP;
    Check(power.Submit(line()) && !hw::CurrentBoardPower(power.Read(2000000,1000000)),
          "a chip reading is not a board reading");
    pm::Aggregator frames;
    Start(&frames);
    Check(!power.Submit("NPM1 H malformed") && power.Read(2000000,1000000).state==hw::State::FAILED,
          "broken optional hardware record changes only hardware state");
    Present(&frames,100,'S',1); Display(&frames,100,120,'B');
    Present(&frames,200,'S',1); Display(&frames,200,220,'B');
    Check(frames.Snapshot(221).fps.has_value(),"existing frame records survive invalid optional hardware");
    power.Retarget({5,first.luid+1,false});
    Check(power.Submit(line()) && power.Read(2000000,1000000).state==hw::State::INACTIVE,
          "late hardware data after disabling the subscription is ignored");
  }
  HardwareCadence();
  pm::Aggregator a;
  Start(&a);
  Check(a.SubmitLine("NPM1 P 42 10000 S 1 700 1 4 8000 6000"), "tagged simulation captured for generated frame");
  Display(&a, 10000, 20000, 'G', "H 0 1 41", 0, 42, " 4 1 2 15000");
  Check(a.SubmitLine("NPM1 P 42 11000 S 1 700 1 4 8000 6000"), "same simulation for displayed base");
  Display(&a, 11000, 24000, 'B', "H 0 1 42", 6000, 42, " 4 2 2 19000");
  Check(a.SubmitLine("NPM1 P 42 25000 S 1 700 1 5 22000 0"), "subsequent simulation without input ping");
  Display(&a, 25000, 32000, 'B', "H 0 1 43", 0, 42, " 5 1 1 28000");
  const auto fg_pcl = a.Snapshot(33000);
  Check(fg_pcl.pcl_input_samples == 1 && fg_pcl.pcl_output_samples == 3 && Near(fg_pcl.pcl_ms, 10.)
            && Near(fg_pcl.pcl_median_ms, 18.),
        "PCL averages input once plus OS display times for every phase, preserving distinct physical base latency");
  Check(!a.Snapshot(33000, false).pcl_ms, "basic read skips PCL");
  Start(&a);
  Check(a.SubmitLine("NPM1 P 42 11000 D 0 700 1 1 8000 6000"), "ping landed on a discarded simulation");
  Check(a.SubmitLine("NPM1 P 42 22000 S 1 700 1 2 18000 0"), "next displayed simulation");
  Display(&a, 22000, 31000, 'B', "H 0 1 51", 0, 42, " 2 1 1 28000");
  Check(Near(a.Snapshot(33000).pcl_ms, 22.), "extend discarded ping to next displayed simulation");
  Start(&a);
  Check(a.SubmitLine("NPM1 P 42 11000 D 0 700 1 1 8000 6000"), "discard before unlinked shown content");
  Present(&a, 15000, 'S', 1);
  Display(&a, 15000, 17000, 'U');
  Check(a.SubmitLine("NPM1 P 42 22000 S 1 700 1 2 18000 0"), "later attributable simulation");
  Display(&a, 22000, 31000, 'B', "H 0 1 51", 0, 42, " 2 1 1 28000");
  Check(!a.Snapshot(33000).pcl_ms, "do not carry an input beyond its first real, unattributable output");
  a.Reset(123, 42);
  Check(!a.SubmitLine("NPM1 HELLO 1000000 999") && !a.Snapshot(10).attributed, "another filtered PID rejected");
  Start(&a);
  Present(&a, 100, 'D', 0);
  Check(a.Snapshot(102).discarded == 1 && !a.Snapshot(102).fps, "explicit discard does not manufacture a display");
  Present(&a, 1000, 'S', 2);
  Display(&a, 1000, 1100, 'G', "H 0 1 92", 5, 42, " 1000 1 2 1050");
  Check(a.Snapshot(1200).displayed == 0, "incomplete packet is not published");
  Display(&a, 1000, 2100, 'B', "H 0 1 93", 100, 42, " 1000 2 2 2050");
  Present(&a, 2500, 'S', 2);
  Display(&a, 2500, 3100, 'G', "H 0 1 94", 0, 42, " 2000 1 2 3050");
  Display(&a, 2500, 4100, 'B', "H 0 1 95", 1100, 42, " 2000 2 2 4050");
  auto m = a.Snapshot(4200);
  Check(m.attributed && m.fresh && m.hardware_only && m.submitted == 3 && m.presented == 2 && m.discarded == 1
            && m.displayed == 4 && m.base == 2 && m.generated == 2 && m.complete_groups == 2, "submit/display/type coverage");
  Check(m.latest_complete_multiplier == 2u && Near(m.effective_multiplier, 2) && Near(m.fps, 1000)
            && m.intervals == 3 && Near(m.interval_p50_ms, 1) && Near(m.interval_p95_ms, 1) && Near(m.interval_p99_ms, 1)
            && Near(m.displayed_base_fps, 500), "multi-display receipt, actual cadence and ratio");
  Check(m.pcl_samples == 2 && Near(m.pcl_median_ms, 2.5) && !m.one_percent_low, "only B token-to-scan PCL, no sparse 1% LOW");
  Check(Near(m.latest_interval_ms, 1) && m.interval_begin_qpc == 3100 && m.interval_end_qpc == 4100,
        "fully hardware trend exposes exactly one observed interval bounded by two scan QPCs");
  m = a.Snapshot(4200, false);
  Check(m.fps && !m.pcl_samples && !m.pcl_median_ms && !m.displayed_base_fps && !m.interval_p50_ms && !m.interval_p95_ms && !m.interval_p99_ms && !m.latest_interval_ms && !m.interval_end_qpc, "basic HUD skips extended statistics");
  Present(&a, 4500, 'S', 1);
  Display(&a, 4500, 5100, 'R', "H 0 1 96", 100, 42, " 0 0 0 5050");
  Present(&a, 5200, 'S', 1);
  Display(&a, 5200, 6100, 'U', "O -1 -1 -1", 100);
  m = a.Snapshot(6200);
  Check(m.displayed == 6 && m.repeated == 1 && m.unknown == 1 && !m.hardware_only && m.fps
            && Near(m.fps, 4000000.0 / 5050) && m.intervals == 4 && !m.latest_complete_multiplier
            && !m.effective_multiplier && m.pcl_samples == 2, "repeated scan excluded; unclassified counted only as OS receipt");
  Check(!a.Snapshot(2'000'000).fps && !a.Snapshot(2'000'000).fresh, "cached output expires");
  Check(Near(m.latest_interval_ms, 2.05) && m.interval_begin_qpc == 4050 && m.interval_end_qpc == 6100
            && a.Snapshot(6400).interval_end_qpc == m.interval_end_qpc && !a.Snapshot(2'000'000).latest_interval_ms,
        "mixed window samples exact OS time, excludes repeat scan, repeated polls do not synthesize newer data");
  Check(!a.Snapshot(5'000'000).submitted && !a.Snapshot(5'000'000).attributed, "empty window does not claim target");

  Start(&a);
  Present(&a, 10, 'S', 1);
  Display(&a, 10, 20, 'B', "O 0 0 10", 1);
  Present(&a, 30, 'S', 1);
  Display(&a, 30, 60, 'B', "O 0 0 20", 12);
  m = a.Snapshot(60);
  Check(Near(m.fps, 25000) && Near(m.effective_multiplier, 1) && !m.pcl_samples && !m.latest_complete_multiplier,
        "OS estimate cannot be physical PCL, standalone base frames do not establish a logical group");
  Present(&a, 70, 'S', 1);
  Display(&a, 70, 80, 'B', "H 0 1 22");
  Check(a.Snapshot(90).ambiguous && !a.Snapshot(90).fps && !a.Snapshot(90).hardware_fps && !a.Snapshot(90).pcl_median_ms,
        "overlapping physical layers are not interleaved");
  Check(a.SubmitLine("NPM1 STATUS lost 3") && !a.Snapshot(95).attributed
            && a.Snapshot(95).state == pm::SourceState::LOST, "loss barrier invalidates all previous samples");
  Present(&a, 100, 'S', 1);
  Display(&a, 100, 110, 'B');
  Check(a.Snapshot(110).displayed == 1 && !a.Snapshot(110).fps, "loss recovery requires a new interval");

  Start(&a);
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 G 0 0 H 0 1 8 77 1 3"), "unknown frame type refined by strict token/phase");
  Present(&a, 300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 300 380 G 0 1 H 0 1 9 77 2 3"), "explicit second phase");
  Present(&a, 400, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 400 500 B 100 0 H 0 1 10 77 3 3"), "strict final base frame");
  m = a.Snapshot(505);
  Check(m.latest_complete_multiplier == 3u && m.complete_groups == 1 && m.generated == 2 && m.base == 1
            && Near(m.pcl_median_ms, .4), "physically observed token group across native presents, not an estimate");
  Present(&a, 600, 'S', 1);
  Display(&a, 600, 610, 'G', "H 0 1 11", 0, 42, " 88 1 3 0");
  Present(&a, 650, 'S', 1);
  Display(&a, 650, 660, 'B', "H 0 1 12", 20, 42, " 88 3 3 0");
  m = a.Snapshot(680);
  Check(m.complete_groups == 1 && !m.latest_complete_multiplier && m.pcl_samples == 1,
        "missing phase never yields a complete SDK group or physical base PCL");
  Present(&a, 700, 'S', 1);
  Display(&a, 700, 710, 'G', "H 0 1 13", 0, 42, " 77 1 3");
  Check(a.Snapshot(715).ambiguous && !a.Snapshot(715).pcl_median_ms, "SDK token reuse invalidates duplicate group");
  Start(&a);
  Present(&a, 100, 'S', 2);
  Display(&a, 100, 120, 'G');
  Display(&a, 100, 130, 'B');
  Check(a.Snapshot(135).latest_complete_multiplier == 2u && a.Snapshot(135).complete_groups == 1,
        "one present with explicit typed base/generated remains observable without vendor tokens");

  Start(&a);
  Present(&a, 200, 'S', 1);
  Display(&a, 200, 5000, 'B', "H 0 1 21", 0, 42, " 0 0 0 1000");
  Present(&a, 1100, 'S', 1);
  Display(&a, 1100, 2000, 'B');
  m = a.Snapshot(5100);
  Check(Near(m.fps, 1000) && !m.ambiguous && !m.hardware_only,
        "mixed observations use the same OS timestamp basis, not backwards scan-vs-OS intervals");
  Start(&a);
  Present(&a, 200, 'S', 1);
  Display(&a, 200, 5000, 'B', "H 0 1 21");
  Present(&a, 1100, 'S', 1);
  Display(&a, 1100, 2000, 'B');
  Check(!a.Snapshot(5100).fps, "no mixed-basis FPS if older helper omitted OS timestamp");
  Start(&a);
  Present(&a, 200, 'S', 1);
  Display(&a, 200, 500, 'B', "H 0 1 21", 20, 42, " 11 1 1 800");
  Present(&a, 400, 'S', 1);
  Display(&a, 400, 550, 'U');
  m = a.Snapshot(850);
  Check(!m.ambiguous && m.cadence_breaks == 1 && !m.fps && Near(m.pcl_median_ms, .48),
        "cross-present OS reversal breaks cadence only, preserving independently proven hardware PCL");
  Present(&a, 600, 'S', 1);
  Display(&a, 600, 1000, 'B');
  m = a.Snapshot(1050);
  Check(!m.ambiguous && m.cadence_breaks == 1 && m.intervals == 1 && Near(m.fps, 1000000.0 / 450)
            && m.interval_begin_qpc == 550 && m.interval_end_qpc == 1000 && !m.one_percent_low,
        "FPS restarts on the first valid new segment, with honest tail coverage and endpoints");
  Present(&a, 1100, 'U', 0);
  Present(&a, 1200, 'S', 1);
  Display(&a, 1200, 1250, 'B');
  m = a.Snapshot(1260);
  Check(m.cadence_breaks == 2 && !m.fps && m.pcl_samples == 1, "an unresolved present also splits the interval series");
  Start(&a, 0);
  Present(&a, 100, 'S', 1, 11, 0);
  Display(&a, 100, 110, 'B', "O -1 -1 -1", 0, 11);
  Check(!a.Snapshot(115).attributed, "single PID-wide chain is insufficient without target window");
  Present(&a, 200, 'S', 1, 11, 700);
  Display(&a, 200, 210, 'B', "O -1 -1 -1", 0, 11);
  Present(&a, 300, 'S', 1, 33, 900);
  Display(&a, 300, 310, 'B', "O -1 -1 -1", 0, 33);
  Present(&a, 400, 'S', 1, 11, 700);
  Display(&a, 400, 410, 'B', "O -1 -1 -1", 0, 11);
  m = a.Snapshot(415);
  Check(m.chain == 11 && m.displayed == 2 && m.attributed && Near(m.fps, 5000), "other window is isolated");
  Present(&a, 500, 'S', 1, 33, 700);
  Display(&a, 500, 510, 'B', "O -1 -1 -1", 0, 33);
  Check(a.Snapshot(520).ambiguous && !a.Snapshot(520).fps, "competing chain on same HWND is unresolved");
  a.Retarget(33, 700);
  Check(!a.Snapshot(525).attributed, "reused target/epoch starts empty");
  Present(&a, 600, 'S', 2, 33);
  Display(&a, 600, 620, 'G', "O -1 -1 -1", 0, 33);
  a.Retarget(11, 700);
  Display(&a, 600, 630, 'B', "O -1 -1 -1", 0, 33);
  Check(!a.Snapshot(635).attributed, "retarget in mid-packet does not leak old observations");

  Start(&a);
  Present(&a, 100, 'S', 1);
  Display(&a, 100, 150, 'B');
  Present(&a, 200, 'S', 1);
  Display(&a, 200, 250, 'B');
  Check(a.Snapshot(255).fps.has_value(), "old epoch has a legitimate measurement before switching");
  a.Retarget(42, 700, 1000);
  Present(&a, 900, 'S', 2);
  Display(&a, 900, 1100, 'G', "O 0 1 100");
  Display(&a, 900, 1150, 'B', "O 0 1 101");
  Present(&a, 950, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 950 1200 B 800 0 H 0 1 102 71 1 1 1195"), "delayed prior-epoch hardware base and token drained");
  m = a.Snapshot(1250);
  Check(!m.attributed && !m.displayed && !m.latest_complete_multiplier && !m.pcl_median_ms && !m.fps,
        "same chain and HWND cannot import old submissions whose display timestamps fall after a target switch");
  Present(&a, 1000, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1000 1300 G 0 0 H 0 1 103 72 1 2 1300"), "new submit exactly at epoch start is accepted");
  Present(&a, 1400, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1400 1500 B 1000 0 H 0 1 104 72 2 2 1500"), "new complete same-token base");
  m = a.Snapshot(1505);
  Check(m.attributed && m.submitted == 2 && m.displayed == 2 && m.latest_complete_multiplier == 2u
            && Near(m.fps, 5000) && Near(m.hardware_fps, 5000) && m.hardware_displays == 2 && Near(m.pcl_median_ms, .5),
        "post-boundary submits rebuild only current output timing, group, and strict physical PCL");
  Present(&a, 1600, 'S', 2);
  Display(&a, 1600, 1610, 'G');
  a.Retarget(42, 700, 1700);
  Display(&a, 1600, 1750, 'B');
  Present(&a, 1690, 'S', 1);
  Display(&a, 1690, 1800, 'B');
  Check(!a.Snapshot(1810).attributed, "half a packet and a fully delayed older submission cannot survive an epoch change");
  Present(&a, 1710, 'S', 1);
  Display(&a, 1710, 1820, 'B');
  Present(&a, 1850, 'S', 1);
  Display(&a, 1850, 1900, 'B');
  Check(a.Snapshot(1905).submitted == 2 && a.Snapshot(1905).displayed == 2 && Near(a.Snapshot(1905).fps, 12500),
        "accepted fresh packets recover immediately after draining older wire records");
  a.Retarget(99, 700, 2000);
  Present(&a, 1990, 'S', 1, 11, 700);
  Display(&a, 1990, 2100, 'B', "O -1 -1 -1", 0, 11);
  Present(&a, 2010, 'S', 1, 33, 700);
  Display(&a, 2010, 2120, 'B', "O -1 -1 -1", 0, 33);
  Present(&a, 2200, 'S', 1, 33, 700);
  Display(&a, 2200, 2250, 'B', "O -1 -1 -1", 0, 33);
  m = a.Snapshot(2255);
  Check(m.chain == 33 && !m.ambiguous && m.displayed == 2 && m.fps,
        "delayed old-window swapchain cannot create false contention with a new uniquely attributed HWND output");
  Check(a.SubmitLine("NPM1 STATUS lost 1") && a.SubmitLine("NPM1 HELLO 1000000 123") && a.SubmitLine("NPM1 STATUS ready 0"),
        "source reset without target change retains its epoch boundary");
  Present(&a, 1995, 'S', 1, 11, 700);
  Display(&a, 1995, 2300, 'B', "O -1 -1 -1", 0, 11);
  Check(!a.Snapshot(2310).attributed, "loss and HELLO do not reopen a retired output epoch");
  a.Reset(123, 42, 0, 3000);
  Check(a.SubmitLine("NPM1 HELLO 1000000 123") && a.SubmitLine("NPM1 STATUS ready 0"), "new session inherits recorded target QPC");
  Present(&a, 2990, 'S', 1, 42, 0);
  Display(&a, 2990, 3100, 'B');
  Present(&a, 3000, 'S', 1, 42, 0);
  Display(&a, 3000, 3150, 'B');
  m = a.Snapshot(3155);
  Check(m.chain == 42 && m.submitted == 1 && m.displayed == 1 && !m.fps,
        "restarted collector still drops pre-boundary packets while explicit native identity with missing HWND works");

  Start(&a);
  a.Retarget(42, 700, 1000);
  Present(&a, 1000, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1000 1100 G 0 0 H 0 1 10 77 1 2 1100"), "new epoch first SDK phase");
  Present(&a, 1200, 'S', 1);
  Display(&a, 1200, 900, 'B', "O 0 1 11");
  Present(&a, 1300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1300 1400 B 1050 0 H 0 1 12 77 2 2 1400"), "post-boundary tail after contradictory pre-boundary display timestamp");
  m = a.Snapshot(1405);
  Check(m.cadence_breaks && !m.fps && !m.hardware_fps && !m.pcl_median_ms && !m.latest_complete_multiplier,
        "a new submit with a contradictory pre-epoch display endpoint cannot be silently bridged by FPS or a complete SDK token");

  Start(&a, 42);
  Present(&a, 100, 'S', 1, 11, 700);
  Display(&a, 100, 110, 'B', "O -1 -1 -1", 0, 11);
  Present(&a, 200, 'S', 1, 11, 700);
  Display(&a, 200, 210, 'B', "O -1 -1 -1", 0, 11);
  m = a.Snapshot(215);
  Check(m.chain == 11 && m.attributed && Near(m.fps, 10000),
        "registered wrapper identity absent from ETW may use the uniquely associated HWND chain");
  Present(&a, 300, 'S', 1, 33, 700);
  Display(&a, 300, 310, 'B', "O -1 -1 -1", 0, 33);
  Check(a.Snapshot(315).ambiguous && !a.Snapshot(315).fps, "wrapper fallback rejects competing HWND chains");
  Present(&a, 400, 'S', 1, 42, 0);
  Display(&a, 400, 410, 'B');
  Present(&a, 500, 'S', 1, 42, 0);
  Display(&a, 500, 510, 'B');
  m = a.Snapshot(515);
  Check(m.chain == 42 && !m.ambiguous && m.displayed == 2 && Near(m.fps, 10000),
        "an actual matching ETW chain wins, including explicit native identity without HWND");
  Present(&a, 600, 'U', 0, 42, 900);
  Check(a.Snapshot(615).ambiguous && !a.Snapshot(615).fps, "matching native address with conflicting HWND invalidates output");
  Start(&a, 42);
  Present(&a, 100, 'S', 1, 11, 700);
  Display(&a, 100, 110, 'B', "O -1 -1 -1", 0, 11);
  Present(&a, 200, 'S', 1, 11, 700);
  Display(&a, 200, 210, 'B', "O -1 -1 -1", 0, 11);
  Present(&a, 300, 'U', 0, 11, 900);
  Check(a.Snapshot(315).ambiguous && !a.Snapshot(315).fps,
        "an apparent unique HWND chain also seen on a different window is not a unique output");
  Start(&a, 42);
  Present(&a, 100, 'S', 1, 11, 0);
  Display(&a, 100, 110, 'B', "O -1 -1 -1", 0, 11);
  Check(!a.Snapshot(115).attributed, "a mismatching native hint does not turn a PID-only chain into attribution");

  Start(&a);
  Present(&a, 100, 'S', 2);
  Display(&a, 100, 130, 'G');
  Display(&a, 100, 120, 'B');
  Check(a.Snapshot(140).ambiguous && !a.Snapshot(140).fps, "inverted source observations are not sorted into plausible FPS");
  Start(&a);
  Present(&a, 10, 'S', 2);
  Display(&a, 10, 50, 'B', "O -2 -2 -1");
  Display(&a, 10, 55, 'G');
  Check(a.Snapshot(60).ambiguous && !a.Snapshot(60).latest_complete_multiplier, "collector-reported plane ambiguity");
  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 100 110 B 0 0 O -1 -1 -1") && !a.Snapshot(120).fps,
        "NotSet must remain unknown rather than inferred as application frame");
  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 U 80 2 H 0 1 10 0 0 0 150"),
        "collector can explicitly withdraw a contradictory known raw application role");
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 U 0 50 H 0 1 11 0 0 0 250"),
        "explicit unknown can preserve the contradictory raw FG evidence");
  Present(&a, 300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 300 350 U 0 3 O -1 -1 -1 0 0 0 350"),
        "a withdrawn repeated role is not promoted to base or generated");
  m = a.Snapshot(355);
  Check(m.displayed == 3 && m.unknown == 3 && !m.base && !m.generated && !m.repeated && m.fps
            && !m.latest_complete_multiplier && !m.effective_multiplier && !m.pcl_median_ms,
        "explicit uncertainty preserves display receipts but cannot certify multiplier or physical input latency");
  Present(&a, 400, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 400 450 G 0 2 O -1 -1 -1 0 0 0 450"),
        "a different known role without a matching SDK group is still invalid");
  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 B 0 0 H 0 1 10 0 0 0 150 1 7 55 0 1"),
        "writer-proven single native base can refine untyped raw data");
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 G 0 1 O -1 -1 -1 0 0 0 250 2 7 55 2 1"),
        "independently displayed writer phase is evidence of role, not of an entire batch");
  Present(&a, 300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 300 350 B 0 2 H 0 1 11 0 0 0 350 1 0 0 0 2"),
        "writer and upstream role agree even when writer source sequence is unavailable");
  Present(&a, 400, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 400 450 G 0 50 O -1 -1 -1 0 0 0 450 2 0 0 1 2"),
        "unknown writer source identity does not invalidate actual generated role");
  m = a.Snapshot(455);
  Check(m.displayed == 4 && m.base == 2 && m.generated == 2 && m.writer_role_displays == 4
            && m.raw_role_displays == 2 && !m.withdrawn_roles && Near(m.effective_multiplier, 2)
            && !m.complete_groups && !m.latest_complete_multiplier && !m.pcl_median_ms,
        "writer-only evidence measures actual roles/window ratio, never a configured or inferred group/PCL");
  Present(&a, 500, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 500 550 U 0 2 H 0 1 12 0 0 0 550 2 7 56 1 1"),
        "conflicting raw base and writer generated role must remain unknown");
  m = a.Snapshot(555);
  Check(m.unknown == 1 && m.withdrawn_roles == 1 && m.writer_role_displays == 5
            && m.raw_role_displays == 3 && !m.effective_multiplier && !m.latest_complete_multiplier,
        "conflicting writer evidence does not produce classification or a ratio");
  Present(&a, 600, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 600 650 G 0 2 H 0 1 13 0 0 0 650 2 7 57 1 1"),
        "raw/writer conflict cannot be emitted as a known role");
  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 G 0 0 H 0 1 10 77 1 2 150 2 7 55 1 1"),
        "corroborating writer role can coexist with independent exact SDK group evidence");
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 B 50 2 H 0 1 11 77 2 2 250 1 7 55 0 1"),
        "independent complete SDK group remains valid for physical PCL");
  Check(a.Snapshot(255).latest_complete_multiplier == 2u && Near(a.Snapshot(255).pcl_median_ms, .2),
        "only explicit SDK group and same-token base input can settle the multiplier and PCL");
  Present(&a, 300, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 300 350 G 0 0 H 0 1 12 78 1 2 350 1 7 56 0 1"),
        "writer/SDK group disagreement must withdraw the token, not certify the phase");
  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 B 0 2 H 0 1 10 0 0 0 150 0 0 0 0 0"),
        "21-column message may explicitly omit writer data");
  Present(&a, 200, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 200 250 B 40 0 H 0 1 11 0 0 0 250 1 7 55 0 1"),
        "writer-only role does not assert PCL input without an SDK group");
  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 G 0 0 H 0 1 10 0 0 0 150 2 7 55 1 3"),
        "strict Intel SDK receiver relay can identify the independently observed physical writer role");
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 B 0 0 H 0 1 11 0 0 0 250 1 7 55 0 3"),
        "SDK relay base role is not itself a confirmed output batch");
  m = a.Snapshot(255);
  Check(m.writer_role_displays == 2 && m.base == 1 && m.generated == 1 && !m.latest_complete_multiplier && !m.pcl_median_ms,
        "relay source provenance does not introduce an inferred multiplier or latency");
  Present(&a, 300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 300 350 G 0 0 H 0 1 12 0 0 0 350 2 7 56 1 4"),
        "FFX composition and physical writer can attest a generated frame");
  Present(&a, 400, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 400 450 B 0 0 H 0 1 13 0 0 0 450 1 7 56 0 4"),
        "FFX physical base with matching source");
  m = a.Snapshot(455);
  Check(m.writer_role_displays == 4 && m.base == 2 && m.generated == 2 && !m.latest_complete_multiplier && !m.pcl_median_ms,
        "FFX physical roles do not certify complete groups or input latency");
  Present(&a, 500, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 500 550 G 0 0 H 0 1 14 0 0 0 550 2 7 0 1 4"),
        "FFX role must identify the source");
  Start(&a);
  Present(&a, 300, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 300 350 G 0 0 H 0 1 12 0 0 0 350 2 7 56 1 7"),
        "unknown writer backend cannot attest a role");

  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 B 0 0 H 0 1 10 0 0 0 149 1 7 55 0 5"), "direct Carrier scan");
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 B 0 1 H 0 1 11 0 0 0 249 1 7 57 0 5"), "direct Carrier after source drop");
  m = a.Snapshot(255);
  Check(m.base == 2 && m.writer_role_displays == 2 && !m.raw_role_displays && !m.unknown && m.hardware_only
      && Near(m.displayed_base_fps, 10000.) && !m.latest_complete_multiplier && !m.pcl_ms && !m.pcl_median_ms,
      "direct Carrier can establish displayed bases without manufacturing SDK phases or latency");
  Present(&a, 300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 300 350 B 0 0 O -1 -1 -1 0 0 0 350 1 7 58 0 5"), "direct OS receipt");
  m = a.Snapshot(355);
  Check(!m.hardware_only && m.hardware_displays == 2 && m.base == 3, "direct OS does not upgrade to a scan");
  for (const auto* suffix : {
           "G 0 0 H 0 1 10 0 0 0 150 2 7 55 1 5", "B 0 0 H 0 1 10 0 0 0 150 1 0 55 0 5",
           "B 0 0 H 0 1 10 0 0 0 150 1 7 0 0 5", "B 0 0 H 0 1 10 9 1 1 150 1 7 55 0 5",
           "B 0 3 H 0 1 10 0 0 0 150 1 7 55 0 5", "B 0 0 O -2 -2 -1 0 0 0 150 1 7 55 0 5"}) {
    Start(&a);
    Present(&a, 100, 'S', 1);
    Check(!a.SubmitLine(std::string("NPM1 D 42 100 150 ") + suffix), "invalid direct Carrier role must be rejected");
  }
  Start(&a);
  Present(&a, 100, 'S', 1, 42, 0);
  Check(!a.SubmitLine("NPM1 D 42 100 150 B 0 0 H 0 1 10 0 0 0 150 1 7 55 0 5"),
        "direct Carrier needs a real output window");

  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 B 0 0 H 0 1 10 0 0 0 149 1 7 55 0 6"), "filtered Carrier scan");
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 B 0 1 H 0 1 11 0 0 0 249 1 7 56 0 6"), "filtered Carrier next source");
  m = a.Snapshot(255);
  Check(m.base == 2 && m.writer_role_displays == 2 && m.hardware_only && Near(m.displayed_base_fps, 10000.)
      && !m.generated && !m.latest_complete_multiplier && !m.pcl_ms, "filtered bases cannot attest an FG batch");
  Present(&a, 300, 'S', 1);
  Check(!a.SubmitLine("NPM1 D 42 300 350 G 0 0 H 0 1 12 0 0 0 350 2 7 56 1 6"),
        "filtered Carrier cannot mark generated frames");

  Start(&a);
  Present(&a, 100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 100 150 B 0 0 H 0 1 10 0 0 0 150 1 7 55 0 1"), "VFG left base boundary");
  Check(!a.Snapshot(155).latest_complete_multiplier, "first observed base cannot close an unobserved group");
  Present(&a, 200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 200 250 B 0 0 H 0 1 11 0 0 0 250 1 7 56 0 1"), "consecutive base-only group");
  m = a.Snapshot(255);
  Check(m.latest_complete_multiplier == 1u && m.latest_complete_group_source == pm::GroupSource::VFG_WRITER_HARDWARE,
        "two adjacent fully displayed base boundaries attest actual 1x, irrespective of configuration");
  Present(&a, 300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 300 350 G 0 0 H 0 1 12 0 0 0 350 2 7 57 2 1"), "VFG deliberately skips phase one");
  Check(a.Snapshot(355).latest_complete_multiplier == 1u, "open valid group retains the previous actual closed group");
  Present(&a, 400, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 400 450 B 0 0 H 0 1 13 0 0 0 450 1 7 57 0 1"), "VFG phase-two and base closes group");
  m = a.Snapshot(455);
  Check(m.latest_complete_multiplier == 2u && m.complete_groups == 2 && m.latest_complete_group_source == pm::GroupSource::VFG_WRITER_HARDWARE,
        "a displayed phase-two and base are 2x, never inferred 3x from highest phase");
  Present(&a, 500, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 500 550 G 0 0 O 0 1 14 0 0 0 550 2 7 58 1 1"), "same-plane continuous OS display receipt");
  Present(&a, 600, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 600 650 G 0 0 H 0 1 15 0 0 0 650 2 7 58 2 1"), "second generated displayed image");
  Present(&a, 700, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 700 750 B 0 0 H 0 1 16 0 0 0 750 1 7 58 0 1"), "VFG completed 3x with same-plane OS timeline");
  m = a.Snapshot(755);
  Check(m.latest_complete_multiplier == 3u && m.complete_groups == 3 && m.latest_complete_group_source == pm::GroupSource::VFG_WRITER_OS
            && !m.pcl_median_ms,
        "three independently shown images qualify OS group count, without converting estimates to physical scan or PCL");
  Present(&a, 800, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 800 850 G 0 0 H 0 1 18 0 0 0 850 2 7 59 1 1"), "missing native present ordinal");
  Check(!a.Snapshot(855).latest_complete_multiplier, "a native present ID gap clears the previous group immediately");
  Present(&a, 900, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 900 950 B 0 0 H 0 1 19 0 0 0 950 1 7 59 0 1"), "base establishes new boundary only");
  Check(!a.Snapshot(955).latest_complete_multiplier, "a later base cannot repair a damaged prior group");
  Present(&a, 1000, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1000 1050 G 0 0 H 0 1 20 0 0 0 1050 2 7 60 1 1"), "VFG first generated submission");
  Present(&a, 1100, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1100 1150 G 0 0 H 0 1 21 0 0 0 1150 2 7 60 1 1"), "duplicate phase even with different ID");
  Present(&a, 1200, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1200 1250 B 0 0 H 0 1 22 0 0 0 1250 1 7 60 0 1"), "tail base cannot settle duplicated phase group");
  Check(!a.Snapshot(1255).latest_complete_multiplier, "repeated writer phase cannot certify discrete group");
  Present(&a, 1300, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1300 1350 B 0 0 H 0 1 23 0 0 0 1350 1 7 61 0 1"), "recovered exact group");
  Check(a.Snapshot(1355).latest_complete_multiplier == 1u, "valid consecutive boundaries resume measurement after a gap");
  Present(&a, 1400, 'D', 0);
  m = a.Snapshot(1455);
  Check(!m.latest_complete_multiplier && m.latest_complete_group_source == pm::GroupSource::NONE,
        "an explicitly discarded packet invalidates writer group continuity, never carries the old multiplier");
  Present(&a, 1500, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1500 1550 B 0 0 H 0 1 24 0 0 0 1550 1 8 62 0 1"), "new source epoch boundary");
  Present(&a, 1600, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1600 1650 B 0 0 O 0 1 -1 0 0 0 1650 1 8 63 0 1"), "OS display without native ID");
  Check(!a.Snapshot(1655).latest_complete_multiplier, "OS receipt without continuous native identity cannot establish a writer group");
  Present(&a, 1700, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1700 1750 B 0 0 H 0 1 25 0 0 0 1750 1 8 64 0 1"), "new identity known boundary");
  Present(&a, 1800, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1800 1850 B 0 0 H 0 1 26 0 0 0 1850 1 8 66 0 1"), "source sequence gap");
  Check(!a.Snapshot(1855).latest_complete_multiplier, "missing source sequence cannot be a proven adjacent group");
  Present(&a, 1900, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 1900 1950 B 0 0 H 0 1 27 0 0 0 1950 1 8 67 0 1"), "next group after discontinuity");
  Check(a.Snapshot(1955).latest_complete_multiplier == 1u, "new exact adjacent sequence resumes group evidence");
  Present(&a, 2000, 'S', 1);
  Check(a.SubmitLine("NPM1 D 42 2000 2050 B 0 0 H 0 1 28 0 0 0 2050 1 8 68 0 2"), "different writer backend");
  Check(!a.Snapshot(2055).latest_complete_multiplier, "switching writer backend must not carry a completed VFG group");
  Check(a.SubmitLine("NPM1 STATUS lost 1") && !a.Snapshot(2060).latest_complete_multiplier,
        "loss invalidates all proven group history");

  Start(&a);
  Present(&a, 100, 'S', 2);
  Check(!a.SubmitLine("NPM1 D 42 100 150 B 0 0 H 0 1 10 0 0 0 150 1 7 55 0 1"),
        "single writer call cannot identify multiple independent display receipts");
  Start(&a);
  Present(&a, 100, 'S', 2);
  Display(&a, 100, 110, 'B');
  Check(!a.SubmitLine("NPM1 P 42 200 S 0 700 1") && !a.Snapshot(250).attributed,
        "truncated packet is explicit failure, never contaminates successor");
  Start(&a);
  Present(&a, 100, 'U', 0);
  Present(&a, 210, 'S', 0);
  m = a.Snapshot(220);
  Check(m.submitted == 2 && m.unresolved == 1 && m.presented == 1 && !m.displayed && !m.fps,
        "unresolved and upstream-presented without timestamps are not discards or display receipts");
  Check(a.SubmitLine("NPM1 STATUS denied 5") && a.Snapshot(225).state == pm::SourceState::DENIED
            && a.Snapshot(225).status_code == 5 && !a.Snapshot(225).submitted, "access denied invalidates old readings");

  Start(&a);
  Check(a.SubmitLine("NPM1 TIMING 1000 900 800 700 22 5"), "collector timing diagnostics parsed");
  m = a.Snapshot(1000);
  Check(m.collector_timing.callback_now_qpc == 1000 && m.collector_timing.event_watermark_qpc == 900
            && m.collector_timing.latest_emitted_display_qpc == 800 && m.collector_timing.oldest_blocked_start_qpc == 700
            && m.collector_timing.flush_count == 22 && m.collector_timing.flush_last_error == 5
            && !m.attributed && !m.last_display_qpc && !m.fresh && !m.fps,
        "collector watermark diagnostics cannot establish a displayed frame or alter source state");
  Present(&a, 100, 'S', 1);
  Display(&a, 100, 150, 'B');
  Present(&a, 200, 'S', 1);
  Display(&a, 200, 250, 'B');
  Check(a.SubmitLine("NPM1 TIMING 2000000 1900000 1800000 0 100 0"), "new diagnostic time independent of samples");
  m = a.Snapshot(2'000'000);
  Check(m.last_display_qpc == 250 && !m.fresh && !m.fps && m.collector_timing.latest_emitted_display_qpc == 1800000,
        "TIMING does not manufacture freshness or resample stale displays");
  Check(a.SubmitLine("NPM1 STATUS lost 2") && a.SubmitLine("NPM1 TIMING 2100000 2000000 0 0 101 0"),
        "timing is accepted while recovering a lost source");
  m = a.Snapshot(2'100'000);
  Check(m.state == pm::SourceState::LOST && m.status_code == 2 && !m.fps && m.collector_timing.flush_count == 101,
        "diagnostics do not recover a lost session or clear its error code");
  a.Retarget(11, 700);
  Check(a.Snapshot(2'100'001).collector_timing.flush_count == 101, "collector timing survives retarget, separately from output evidence");
  Start(&a);
  Check(!a.Snapshot(200).collector_timing.callback_now_qpc, "new session clears old collector timing");
  Check(!a.SubmitLine("NPM1 TIMING 200 190 180 0 101 bad"), "malformed diagnostic is not an accepted protocol receipt");

  Start(&a);
  uint64_t stamp = 1000;
  for (int i = 0; i < 101; ++i) {
    if (i) stamp += (i == 99 ? 9000 : 1000);
    Present(&a, stamp - 10, 'S', 1);
    Display(&a, stamp - 10, stamp, 'B');
  }
  m = a.Snapshot(stamp + 1);
  Check(m.intervals == 100 && Near(m.fps, 100000.0 / 108) && Near(m.one_percent_low, 1000.0 / 9)
            && Near(m.interval_p95_ms, 1), "average FPS, reciprocal mean worst 1% and nearest-rank P95 are distinct");

  // Much faster than a typical game: verify the fixed event cap, including when timestamps cannot age out.
  Start(&a);
  for (uint64_t i = 1; i <= 5000; ++i) {
    Present(&a, i * 10, 'S', 1);
    Display(&a, i * 10, i * 10 + 1, 'B');
  }
  m = a.Snapshot(50'002);
  Check(m.submitted == pm::Aggregator::MAX_ROWS / 2 && m.base == m.submitted
            && m.intervals == m.base - 1 && Near(m.fps, 100000), "cap evicts entire packets");

  for (bool detailed : {false, true}) {
    uint64_t checksum = 0;
    const auto begin = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < 512; ++i) {
      const auto observed = a.Snapshot(50'002 + i, detailed);
      checksum += observed.intervals + observed.one_percent_low.has_value();
    }
    const auto elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
    std::printf("CPU synthetic 2048 presents: %s %.2f us/snapshot (checksum %llu)\n",
                (detailed ? "detail" : "headline"), elapsed / 512.0, static_cast<unsigned long long>(checksum));
  }
  std::printf("PASS: %u checks\n", checks);
}
