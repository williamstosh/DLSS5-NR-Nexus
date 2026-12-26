/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace renodx::addons::dlss5::presentmon {

enum class SourceState { WAITING, READY, LOST, DENIED, FAILED, ENDED };
enum class GroupSource { NONE, SDK_MARKERS, PRESENT_EVENT, VFG_WRITER_HARDWARE, VFG_WRITER_OS };

struct CollectorTiming {
  uint64_t callback_now_qpc = 0, event_watermark_qpc = 0, latest_emitted_display_qpc = 0;
  uint64_t oldest_blocked_start_qpc = 0, flush_count = 0;
  uint32_t flush_last_error = 0;
};

struct Metrics {
  SourceState state = SourceState::WAITING;
  uint32_t status_code = 0;
  bool attributed = false, fresh = false, ambiguous = false, hardware_only = false;
  uint64_t chain = 0, last_display_qpc = 0;
  uint32_t submitted = 0, presented = 0, discarded = 0, unresolved = 0;
  uint32_t displayed = 0, base = 0, generated = 0, repeated = 0, unknown = 0;
  uint32_t hardware_displays = 0, pcl_samples = 0, complete_groups = 0, intervals = 0, cadence_breaks = 0;
  uint32_t hardware_base = 0, hardware_generated = 0, hardware_repeated = 0, hardware_unknown = 0;
  uint32_t raw_role_displays = 0, writer_role_displays = 0, withdrawn_roles = 0;
  std::optional<double> fps, one_percent_low, interval_p50_ms, interval_p95_ms, interval_p99_ms;
  // Non-repeat whole-refresh receipts on the physical QPC timeline, including untyped content.
  std::optional<double> hardware_fps;
  // Cadence of typed, displayed base images, distinct from game-loop or simulation FPS.
  std::optional<double> displayed_base_fps, effective_multiplier, pcl_median_ms;
  // PC Latency Stats: mean unique ping-to-simulation delay plus mean
  // simulation-to-OS-display time for the selected output's actual frames.
  std::optional<double> pcl_ms;
  uint32_t pcl_input_samples = 0, pcl_output_samples = 0;
  // One real interval for a sampled trend, not a history reconstructed from repeated snapshots.
  uint64_t interval_begin_qpc = 0, interval_end_qpc = 0;
  std::optional<double> latest_interval_ms;
  // Actual displayed pictures in the most recent proven closed output group.
  // An independent VFG group can close with only its base, or skip a generated phase.
  std::optional<uint32_t> latest_complete_multiplier;
  GroupSource latest_complete_group_source = GroupSource::NONE;
  // Collector-wide diagnostics, independent of target attribution and display freshness.
  CollectorTiming collector_timing;
};

namespace internal {
template <typename T>
inline bool Decimal(std::string_view field, T* value) {
  if (field.empty()) return false;
  const auto* end = field.data() + field.size();
  auto result = std::from_chars(field.data(), end, *value);
  return result.ec == std::errc{} && result.ptr == end;
}

struct Display {
  uint64_t stamp = 0, os_stamp = 0, input = 0, token = 0;
  uint64_t writer_epoch = 0, writer_sequence = 0;
  uint32_t phase = 0, batch = 0;
  uint32_t writer_phase = 0, writer_backend = 0;
  int64_t source = -1, layer = -1;
  std::optional<uint64_t> present_id;
  char kind = 'U', raw_kind = 'U', writer_kind = 'U';
  bool hardware = false;
};

struct Packet {
  uint64_t chain = 0, start = 0, hwnd = 0, newest = 0;
  uint64_t pcl_token = 0, simulation = 0, input = 0;
  uint32_t expected = 0, received = 0;
  char outcome = 'U';
  Display first{};
  std::vector<Display> others;

  const Display& At(size_t i) const { return (i ? others[i - 1] : first); }
};
}  // namespace internal

// Owned by a single collector/reader thread. The render path only consumes a published Metrics value.
class Aggregator {
 public:
  static constexpr size_t MAX_ROWS = 4096;
  static constexpr uint32_t MAX_DISPLAYS_PER_PRESENT = 256;
  static constexpr uint64_t WINDOW_SECONDS = 4, STALE_MILLISECONDS = 1500;

  void Reset(uint32_t pid, uint64_t chain, uint64_t hwnd = 0, uint64_t target_begin_qpc = 0) {
    pending_ = {};
    pid_ = pid;
    frequency_ = 0;
    state_ = SourceState::WAITING;
    code_ = 0;
    timing_ = {};
    Retarget(chain, hwnd, target_begin_qpc);
  }

  void Retarget(uint64_t chain, uint64_t hwnd = 0, uint64_t target_begin_qpc = 0) {
    chain_ = chain;
    hwnd_ = hwnd;
    target_begin_qpc_ = target_begin_qpc;
    history_.clear();
    rows_ = 0;
    // Drain the rest of any wire packet before admitting data to the new output epoch.
    keep_pending_ = false;
  }

  bool SubmitLine(std::string_view line) {
    using internal::Decimal;
    const auto failed = [&]() {
      Discontinue(SourceState::FAILED, 0);
      frequency_ = 0;
      return false;
    };
    if (line.size() > 512) return failed();
    if (line.ends_with('\r')) line.remove_suffix(1);
    std::array<std::string_view, 21> fields{};
    size_t n = 0;
    while (!line.empty()) {
      if (n == fields.size()) return failed();
      const auto space = line.find(' ');
      fields[n++] = line.substr(0, space);
      if (space == std::string_view::npos) break;
      line.remove_prefix(space + 1);
    }
    if (n < 2 || fields[0] != "NPM1") return failed();
    const auto type = fields[1];
    if (type == "HELLO") {
      uint64_t frequency = 0;
      uint32_t pid = 0;
      if (n != 4 || !Decimal(fields[2], &frequency) || !Decimal(fields[3], &pid) || !pid || pid != pid_
          || !frequency || frequency > UINT32_MAX) return failed();
      Discontinue(SourceState::WAITING, 0);
      frequency_ = frequency;
      timing_ = {};
      return true;
    }
    if (type == "STATUS") {
      uint32_t code = 0;
      if (n != 4 || !Decimal(fields[3], &code)) return failed();
      if (fields[2] == "ready" && frequency_) {
        state_ = SourceState::READY;
        code_ = code;
      } else if (fields[2] == "lost") {
        Discontinue(SourceState::LOST, code);
      } else if (fields[2] == "denied") {
        Discontinue(SourceState::DENIED, code);
      } else if (fields[2] == "ended") {
        Discontinue(SourceState::ENDED, code);
      } else if (fields[2] == "failed") {
        Discontinue(SourceState::FAILED, code);
      } else {
        return failed();
      }
      return true;
    }
    if (!frequency_ || (state_ != SourceState::READY && state_ != SourceState::LOST)) return failed();

    if (type == "TIMING") {
      CollectorTiming timing{};
      if (n != 8 || !Decimal(fields[2], &timing.callback_now_qpc)
          || !Decimal(fields[3], &timing.event_watermark_qpc)
          || !Decimal(fields[4], &timing.latest_emitted_display_qpc)
          || !Decimal(fields[5], &timing.oldest_blocked_start_qpc)
          || !Decimal(fields[6], &timing.flush_count)
          || !Decimal(fields[7], &timing.flush_last_error)) return failed();
      timing_ = timing;
      return true;
    }

    if (type == "P") {
      uint32_t mode = 0;
      if ((n != 8 && n != 11) || pending_.expected != pending_.received || fields[4].size() != 1) return failed();
      pending_ = {};
      pending_.outcome = fields[4][0];
      if ((pending_.outcome != 'S' && pending_.outcome != 'D' && pending_.outcome != 'U')
          || !Decimal(fields[2], &pending_.chain) || !Decimal(fields[3], &pending_.start) || !pending_.start
          || !Decimal(fields[5], &pending_.expected) || pending_.expected > MAX_DISPLAYS_PER_PRESENT
          || !Decimal(fields[6], &pending_.hwnd) || !Decimal(fields[7], &mode)) return failed();
      if (n == 11 && (!Decimal(fields[8], &pending_.pcl_token) || !pending_.pcl_token
          || !Decimal(fields[9], &pending_.simulation) || !pending_.simulation || pending_.simulation > pending_.start
          || !Decimal(fields[10], &pending_.input) || pending_.input > pending_.start)) return failed();
      pending_.newest = pending_.start;
      // A registered COM identity can be a wrapper rather than the native ETW
      // swapchain. Retain window evidence (including conflicts), as well as the
      // exact address candidate even when ETW cannot supply its HWND.
      // Native display receipts can arrive after a target switch for submits
      // that belong to the preceding output epoch, even on the same HWND.
      // Consume the wire packet but never attach those old submissions here.
      keep_pending_ = pending_.start >= target_begin_qpc_ && pending_.chain
          && (chain_ == pending_.chain || (hwnd_ && pending_.hwnd));
    } else if (type == "D") {
      internal::Display frame{};
      uint64_t chain = 0, start = 0, present_id = 0;
      uint32_t raw_type = 0;
      if ((n != 12 && n != 15 && n != 16 && n != 21) || pending_.received >= pending_.expected || fields[5].size() != 1 || fields[8].size() != 1
          || !Decimal(fields[2], &chain) || chain != pending_.chain || !Decimal(fields[3], &start)
          || start != pending_.start || !Decimal(fields[4], &frame.stamp) || !frame.stamp
          || !Decimal(fields[6], &frame.input) || !Decimal(fields[7], &raw_type)
          || !Decimal(fields[9], &frame.source) || !Decimal(fields[10], &frame.layer)
          || frame.source < -2 || frame.layer < -2 || frame.source > UINT32_MAX || frame.layer > UINT32_MAX
          || ((frame.source < 0 || frame.layer < 0) && frame.source != frame.layer)
          || (fields[11] != "-1" && !Decimal(fields[11], &present_id))) return failed();
      frame.hardware = fields[8] == "H";
      if (fields[11] != "-1") frame.present_id = present_id;
      if ((!frame.hardware && fields[8] != "O") || (frame.hardware && (frame.layer < 0 || fields[11] == "-1"))) {
        return failed();
      }
      frame.kind = fields[5][0];
      frame.raw_kind = (raw_type == 2 ? 'B' : raw_type == 3 ? 'R'
          : (raw_type == 50 || raw_type == 100) ? 'G' : 'U');
      if (n >= 15 && (!Decimal(fields[12], &frame.token) || !Decimal(fields[13], &frame.phase)
          || !Decimal(fields[14], &frame.batch))) return failed();
      frame.os_stamp = (frame.hardware ? 0 : frame.stamp);
      if (n >= 16 && (!Decimal(fields[15], &frame.os_stamp) || (!frame.hardware && !frame.os_stamp)
          || (!frame.hardware && frame.os_stamp != frame.stamp))) return failed();
      if (n == 21) {
        uint32_t writer_role = 0;
        if (!Decimal(fields[16], &writer_role) || !Decimal(fields[17], &frame.writer_epoch)
            || !Decimal(fields[18], &frame.writer_sequence) || !Decimal(fields[19], &frame.writer_phase)
            || !Decimal(fields[20], &frame.writer_backend)) return failed();
        if (writer_role == 0) {
          if (frame.writer_epoch || frame.writer_sequence || frame.writer_phase || frame.writer_backend) return failed();
        } else {
          // One verified writer call can identify one displayed image, not
          // multiple display receipts or the cardinality of a generated batch.
          if (pending_.outcome != 'S' || pending_.expected != 1 || writer_role > 2
              || (writer_role == 1 && frame.writer_phase) || (writer_role == 2 && !frame.writer_phase)
              || !frame.writer_backend || frame.writer_backend > 6
              || (frame.writer_backend == 4 && (!frame.writer_epoch || !frame.writer_sequence || frame.writer_phase > 1))) return failed();
          if ((frame.writer_backend == 5 || frame.writer_backend == 6)
              && (writer_role != 1 || !frame.writer_epoch || !frame.writer_sequence
              || !pending_.hwnd || pending_.pcl_token || frame.token || frame.kind != 'B'
              || raw_type > 2 || frame.source == -2)) return failed();
          frame.writer_kind = (writer_role == 1 ? 'B' : 'G');
        }
      }
      if (frame.token) {
        // Marker 22 count plus exact, same-token 11/12 pairs identify generated phases and the final B.
        const char phase_kind = (frame.phase == frame.batch ? 'B' : 'G');
        if (!frame.phase || frame.phase > frame.batch || frame.batch > MAX_DISPLAYS_PER_PRESENT
            || frame.kind != phase_kind || (raw_type > 1 && frame.raw_kind != phase_kind)
            || (frame.writer_kind != 'U' && frame.writer_kind != phase_kind)) return failed();
      } else {
        if (frame.phase || frame.batch) return failed();
        // An independently matched software-writer role can refine untyped
        // PM data, but no known role may override contradictory raw evidence.
        if (frame.writer_kind != 'U') {
          if (frame.input || (frame.kind != 'U' && (frame.kind != frame.writer_kind
              || (frame.raw_kind != 'U' && frame.raw_kind != frame.writer_kind)))) return failed();
        } else if (frame.kind != 'U' && frame.kind != frame.raw_kind) {
          return failed();
        }
      }
      if (keep_pending_) {
        pending_.newest = (std::max)({pending_.newest, frame.stamp, frame.os_stamp});
        if (!pending_.received) {
          pending_.first = frame;
        } else {
          pending_.others.push_back(frame);
        }
      }
      ++pending_.received;
    } else {
      return failed();
    }

    if (pending_.received == pending_.expected && keep_pending_) {
      const auto cost = 1u + pending_.expected;
      const auto window = frequency_ * WINDOW_SECONDS;
      const auto cutoff = (pending_.start > window ? pending_.start - window : 0);
      while (!history_.empty() && (rows_ + cost > MAX_ROWS || history_.front().newest <= cutoff)) {
        rows_ -= 1u + history_.front().expected;
        history_.pop_front();
      }
      rows_ += cost;
      history_.push_back(std::move(pending_));
      pending_ = {};
      keep_pending_ = false;
      state_ = SourceState::READY;
    }
    return true;
  }
  Metrics Snapshot(uint64_t now_qpc, bool detailed = true, bool local_input = true) const {
    Metrics result{.state = state_, .status_code = code_};
    result.collector_timing = timing_;
    if (state_ != SourceState::READY || !frequency_ || !now_qpc || now_qpc < target_begin_qpc_) return result;
    const auto window = frequency_ * WINDOW_SECONDS;
    const auto cutoff = (std::max)(now_qpc > window ? now_qpc - window : 0,
                                  target_begin_qpc_ ? target_begin_qpc_ - 1 : 0);
    const auto stale = frequency_ * STALE_MILLISECONDS / 1000;
    for (const auto& p : history_) {
      if (p.chain == chain_ && p.newest > cutoff && p.newest <= now_qpc) {
        result.chain = chain_;
        break;
      }
    }
    if (!result.chain && hwnd_) {
      // Exact ETW identity takes precedence. If that address is absent, only
      // a uniquely displayed chain explicitly belonging to this HWND qualifies.
      for (const auto& p : history_) {
        if (p.hwnd != hwnd_ || p.newest <= cutoff || p.newest > now_qpc || p.outcome != 'S' || !p.received) continue;
        if (result.chain && result.chain != p.chain) {
          result.chain = 0;
          result.ambiguous = true;
          return result;
        }
        result.chain = p.chain;
      }
    }
    if (!result.chain) return result;

    // Physical scan and driver/OS display estimates can differ by a refresh. Compute each
    // rolling interval on one basis; keep qualified hardware endpoints for PCL independently.
    bool scans_only = true;
    for (const auto& p : history_) {
      if (p.chain != result.chain || p.newest <= cutoff || p.newest > now_qpc || p.outcome != 'S') continue;
      for (size_t i = 0; i < p.received; ++i) {
        const auto& d = p.At(i);
        if (d.stamp > cutoff && !d.hardware) {
          scans_only = false;
          break;
        }
      }
      if (!scans_only) break;
    }
    uint64_t previous_start = 0, previous_display = 0, previous_basis = 0, first_content = 0, last_content = 0;
    uint64_t last_group = 0, active_token = 0, first_base = 0, last_base = 0;
    uint32_t base_intervals = 0;
    uint32_t next_phase = 0, batch_size = 0;
    std::unordered_set<uint64_t> started_tokens;
    int64_t source = -1, layer = -1;
    bool incomplete_coverage = false;
    struct ScanCadence {
      uint64_t previous = 0, last_id = 0, first = 0, last = 0;
      uint32_t intervals = 0;
    } scans;
    bool scans_valid = true;
    GroupSource group_source = GroupSource::NONE;
    struct WriterBoundary {
      uint64_t epoch = 0, sequence = 0, last_id = 0, last_stamp = 0, last_native_stamp = 0;
      int64_t source = -1, layer = -1;
      uint32_t last_phase = 0, generated = 0;
      bool active = false, hardware_only = false, last_hardware = false;
    } writer;
    const auto writer_group_source = [&]() {
      return group_source == GroupSource::VFG_WRITER_HARDWARE || group_source == GroupSource::VFG_WRITER_OS;
    };
    const auto reset_writer = [&]() {
      if (writer.active) writer = {};
      if (writer_group_source()) {
        result.latest_complete_multiplier.reset();
        group_source = GroupSource::NONE;
      }
    };
    std::vector<uint64_t> intervals, latencies;
    uint64_t last_input = 0;
    std::vector<uint64_t> dropped_inputs;
    double input_ticks = 0., display_ticks = 0.;
    const auto note_input = [&](uint64_t sim, uint64_t input) {
      if (input && input != last_input && sim >= input && input >= target_begin_qpc_) {
        input_ticks += static_cast<double>(sim - input);
        ++result.pcl_input_samples;
        last_input = input;
      }
    };
    const auto begin_segment = [&]() {
      first_base = last_base = 0;
      base_intervals = 0;
      // Never sort inversions or join across a missing endpoint. Tail statistics
      // resume with the next two valid observations; unrelated token/PCL evidence survives.
      ++result.cadence_breaks;
      first_content = last_content = previous_basis = 0;
      result.intervals = 0;
      intervals.clear();
    };
    for (const auto& p : history_) {
      if (p.chain != result.chain || p.newest <= cutoff || p.newest > now_qpc) continue;
      if (hwnd_ && p.hwnd && p.hwnd != hwnd_) {
        result.ambiguous = true;
        break;
      }
      result.attributed = true;
      // PresentMon completes presents in presentation order. Never sort inverted or
      // duplicated display stamps into an apparently valid sequence.
      if (p.start <= previous_start) {
        result.ambiguous = true;
        break;
      }
      previous_start = p.start;
      if (p.start > cutoff) {
        ++result.submitted;
        if (p.outcome == 'S') ++result.presented;
        if (p.outcome == 'D') ++result.discarded;
        if (p.outcome == 'U') ++result.unresolved;
      }
      if (p.outcome != 'S' || !p.received) {
        if (detailed && local_input && p.outcome == 'D' && p.input && p.input != last_input
            && (dropped_inputs.empty() || dropped_inputs.back() != p.input)) {
          dropped_inputs.push_back(p.input);
        } else if (p.outcome != 'D') {
          dropped_inputs.clear();
        }
        reset_writer();
        if (p.outcome != 'D' || p.received) {
          incomplete_coverage = true;
          scans = {};
          begin_segment();
          active_token = 0;
          result.latest_complete_multiplier.reset();
        }
        continue;
      }
      uint32_t packet_base = 0, packet_generated = 0, packet_other = 0;
      bool token_packet = false, writer_packet = false;
      for (size_t i = 0; i < p.received; ++i) {
        const auto& d = p.At(i);
        const auto stamp = (scans_only ? d.stamp : d.os_stamp);
        if (target_begin_qpc_ && (d.stamp < target_begin_qpc_ || (stamp && stamp < target_begin_qpc_))) {
          // The submit belongs to this epoch, but the display endpoint claims
          // to precede it. This is missing current-output evidence, not an
          // ordinary old sample at the rolling window's left edge.
          incomplete_coverage = true;
          scans = {};
          begin_segment();
          active_token = 0;
          result.latest_complete_multiplier.reset();
          reset_writer();
          ++packet_other;
          continue;
        }
        if ((stamp ? stamp : d.stamp) <= cutoff) {
          reset_writer();
          continue;
        }
        if (d.layer == -2 || (d.layer >= 0 && layer >= 0 && (d.layer != layer || d.source != source))
            || (i && stamp && stamp <= previous_basis)) {
          result.ambiguous = true;
          break;
        }
        if (d.layer >= 0) {
          source = d.source;
          layer = d.layer;
        }
        previous_display = (std::max)(previous_display, (stamp ? stamp : d.stamp));
        if (!stamp || (previous_basis && stamp <= previous_basis)) {
          reset_writer();
          begin_segment();
          if (scans_only) {
            // Non-monotonic physical receipts cannot complete a group across this boundary.
            active_token = 0;
            result.latest_complete_multiplier.reset();
          }
        }
        previous_basis = stamp;
        if (d.writer_backend == 1 && !d.token) {
          writer_packet = true;
          if (!writer_group_source()) result.latest_complete_multiplier.reset();
          // VFG's successful phase-zero Present closes its interpolation. An
          // adjacent earlier base bounds the start of the next group. Unique
          // same-plane native present IDs rule out a missing display between
          // those boundaries; the source may intentionally skip a phase.
          const bool valid = d.writer_kind == d.kind && (d.kind == 'B' || d.kind == 'G')
              && d.writer_epoch && d.writer_sequence && d.present_id && d.source >= 0 && d.layer >= 0 && stamp;
          if (!valid) {
            reset_writer();
          } else {
            if (writer.active) {
              const bool contiguous = writer.epoch == d.writer_epoch && writer.sequence != UINT64_MAX
                  && d.writer_sequence == writer.sequence + 1 && writer.source == d.source && writer.layer == d.layer
                  && writer.last_id != UINT64_MAX && *d.present_id == writer.last_id + 1 && stamp > writer.last_stamp
                  && (!writer.last_hardware || !d.hardware || d.stamp > writer.last_native_stamp)
                  && (d.kind == 'B' || d.writer_phase > writer.last_phase);
              if (!contiguous) {
                reset_writer();
              } else {
                writer.last_id = *d.present_id;
                writer.last_stamp = stamp;
                writer.last_native_stamp = d.stamp;
                writer.last_hardware = d.hardware;
                writer.hardware_only = writer.hardware_only && d.hardware;
                if (d.kind == 'G') {
                  writer.last_phase = d.writer_phase;
                  ++writer.generated;
                } else {
                  result.latest_complete_multiplier = writer.generated + 1;
                  group_source = (writer.hardware_only ? GroupSource::VFG_WRITER_HARDWARE : GroupSource::VFG_WRITER_OS);
                  ++result.complete_groups;
                  last_group = d.stamp;
                }
              }
            }
            if (d.kind == 'B') {
              writer = {.epoch = d.writer_epoch, .sequence = d.writer_sequence, .last_id = *d.present_id,
                        .last_stamp = stamp, .last_native_stamp = d.stamp, .source = d.source, .layer = d.layer,
                        .active = true, .hardware_only = d.hardware, .last_hardware = d.hardware};
            }
          }
        } else {
          reset_writer();
        }
        if (d.token) {
          token_packet = true;
          if (d.phase == 1) {
            if (!started_tokens.insert(d.token).second) {
              result.ambiguous = true;
              break;
            }
            active_token = d.token;
            next_phase = 1;
            batch_size = d.batch;
          }
          if (d.token == active_token && d.phase == next_phase && d.batch == batch_size) {
            ++next_phase;
            if (d.phase == batch_size) {
              active_token = 0;
              result.latest_complete_multiplier = batch_size;
              group_source = GroupSource::SDK_MARKERS;
              ++result.complete_groups;
              last_group = d.stamp;
              if (detailed && local_input && d.hardware && d.input && d.input <= p.start && d.input < d.stamp) {
                latencies.push_back(d.stamp - d.input);
              }
            }
          } else {
            active_token = 0;
            result.latest_complete_multiplier.reset();
          }
        } else {
          active_token = 0;
        }
        // FrameView's P2D endpoint is the OS flip, not a later scan/DPC.
        // All correlated displayed phases use their originating simulation,
        // but a latency ping contributes I2FS once, never once per generated frame.
        if (detailed && local_input && p.simulation && d.token == p.pcl_token && d.os_stamp >= p.start
            && p.simulation >= target_begin_qpc_ && (d.kind == 'G' || d.kind == 'B')) {
          for (uint64_t input : dropped_inputs) {
            if (input != p.input) note_input(p.simulation, input);
          }
          dropped_inputs.clear();
          note_input(p.simulation, p.input);
          display_ticks += static_cast<double>(d.os_stamp - p.simulation);
          ++result.pcl_output_samples;
        } else if (!dropped_inputs.empty() && d.kind != 'R') {
          // This was the next shown content, but its simulation is unavailable.
          // Carrying the discarded ping farther would attribute it to a different frame.
          dropped_inputs.clear();
        }
        ++result.displayed;
        // OS-only observations carry no scan timestamp. A missing or reversed
        // auxiliary OS clock must not reset a valid hardware interval either.
        const bool hardware = d.hardware && d.stamp > cutoff;
        if (hardware) {
          ++result.hardware_displays;
          if (d.stamp < p.start || d.stamp <= scans.previous) scans_valid = false;
          scans.previous = d.stamp;
          if (d.kind != 'R') {
            // A gap in native IDs need not represent another visible image.
            // A reused ID cannot establish a second independent scan.
            if (!d.present_id || *d.present_id <= scans.last_id) scans_valid = false;
            scans.last_id = d.present_id.value_or(0);
            if (scans.first) ++scans.intervals;
            else scans.first = d.stamp;
            scans.last = d.stamp;
          }
        }
        if (d.raw_kind != 'U') ++result.raw_role_displays;
        if (d.writer_kind != 'U') ++result.writer_role_displays;
        if (d.kind == 'U' && (d.raw_kind != 'U' || d.writer_kind != 'U')) ++result.withdrawn_roles;
        switch (d.kind) {
          case 'B':
            ++packet_base;
            ++result.base;
            if (hardware) ++result.hardware_base;
            if (detailed && stamp) {
              if (first_base) ++base_intervals;
              else first_base = stamp;
              last_base = stamp;
            }
            break;
          case 'G':
            ++packet_generated;
            ++result.generated;
            if (hardware) ++result.hardware_generated;
            break;
          case 'R':
            ++packet_other;
            ++result.repeated;
            if (hardware) ++result.hardware_repeated;
            continue;
          default:
            ++packet_other;
            ++result.unknown;
            if (hardware) ++result.hardware_unknown;
            first_base = last_base = 0;
            base_intervals = 0;
            break;
        }
        if (!stamp) continue;
        if (last_content) {
          ++result.intervals;
          if (detailed) intervals.push_back(stamp - last_content);
        } else {
          first_content = stamp;
        }
        last_content = stamp;
      }
      if (result.ambiguous) break;
      // One PresentEvent's explicit base + generated displays are attributable
      // to that present. A standalone "B" cannot settle a multi-present SDK group.
      if (token_packet || writer_packet) continue;
      if (packet_base == 1 && packet_generated && !packet_other && packet_base + packet_generated == p.received) {
        result.latest_complete_multiplier = 1 + packet_generated;
        group_source = GroupSource::PRESENT_EVENT;
        ++result.complete_groups;
        last_group = previous_display;
      } else {
        result.latest_complete_multiplier.reset();
      }
    }
    result.last_display_qpc = previous_display;
    result.fresh = previous_display && now_qpc - previous_display <= stale;
    if (result.ambiguous || !result.fresh) {
      result.latest_complete_multiplier.reset();
      return result;
    }
    result.hardware_only = result.displayed && result.hardware_displays == result.displayed;
    if (scans_valid && scans.intervals && now_qpc - scans.last <= stale) {
      result.hardware_fps = static_cast<double>(frequency_) * scans.intervals / (scans.last - scans.first);
    }
    if (!last_group || now_qpc - last_group > stale) result.latest_complete_multiplier.reset();
    if (result.latest_complete_multiplier) result.latest_complete_group_source = group_source;
    result.pcl_samples = static_cast<uint32_t>(latencies.size());
    const auto ms = 1000.0 / static_cast<double>(frequency_);
    if (result.pcl_input_samples && result.pcl_output_samples) {
      result.pcl_ms = ms * (input_ticks / result.pcl_input_samples + display_ticks / result.pcl_output_samples);
    }
    if (result.pcl_samples) {
      std::sort(latencies.begin(), latencies.end());
      const auto mid = latencies.size() / 2;
      const auto lo = latencies[(latencies.size() - 1) / 2];
      result.pcl_median_ms = ms * (static_cast<double>(lo) + static_cast<double>(latencies[mid] - lo) / 2.0);
    }
    if (!last_content || now_qpc - last_content > stale || !result.intervals) return result;
    result.fps = static_cast<double>(frequency_) * result.intervals / (last_content - first_content);
    if (result.base >= 2 && !result.unknown && !incomplete_coverage) {
      result.effective_multiplier = static_cast<double>(result.base + result.generated) / result.base;
    }
    if (!detailed) return result;

    result.interval_begin_qpc = last_content - intervals.back();
    result.interval_end_qpc = last_content;
    result.latest_interval_ms = ms * intervals.back();
    std::sort(intervals.begin(), intervals.end());
    const size_t count = intervals.size();
    const auto rank = [&](size_t p) { return ms * intervals[(count * p + 99) / 100 - 1]; };
    result.interval_p50_ms = rank(50);
    result.interval_p95_ms = rank(95);
    result.interval_p99_ms = rank(99);
    if (base_intervals && now_qpc - last_base <= stale) {
      result.displayed_base_fps = static_cast<double>(frequency_) * base_intervals / (last_base - first_base);
    }
    if (count >= 100) {
      const size_t tail = (count + 99) / 100;
      double total = 0.0;
      for (size_t i = count - tail; i < count; ++i) total += static_cast<double>(intervals[i]);
      result.one_percent_low = static_cast<double>(frequency_) * tail / total;
    }
    return result;
  }

 private:
  void Discontinue(SourceState state, uint32_t code) {
    state_ = state;
    code_ = code;
    history_.clear();
    rows_ = 0;
    pending_ = {};
    keep_pending_ = false;
  }

  uint32_t pid_ = 0, code_ = 0;
  uint64_t chain_ = 0, hwnd_ = 0, target_begin_qpc_ = 0, frequency_ = 0;
  SourceState state_ = SourceState::WAITING;
  CollectorTiming timing_;
  std::deque<internal::Packet> history_;
  size_t rows_ = 0;
  internal::Packet pending_;
  bool keep_pending_ = false;
};

}  // namespace renodx::addons::dlss5::presentmon
