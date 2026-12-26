// SPDX-License-Identifier: MIT
#include "writer_match.hpp"
#include "native_receipt.hpp"
#include <cstdio>
#include <map>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../../temporal/ffx_present_writer.hpp"
#include "../../bridge/identity.hpp"

static bool CheckCarrierStamp() {
  namespace bridge = renodx::addons::dlss5::bridge;
  bridge::SourceIdentity frame{.generation = 3, .sequence = 55, .visible = 1, .display_epoch = 7};
  bridge::DirectStamp stamp{.physical = 99, .registration = 12, .fg_revision = 9,
                            .generation = 3, .display_epoch = 7, .sequence = 55};
  if (!stamp.Matches(frame)) return false;
  for (auto* flag : {&frame.visible, &frame.redraw, &frame.editing}) {
    *flag ^= 1;
    if (stamp.Matches(frame)) return false;
    *flag ^= 1;
  }
  for (auto* field : {&frame.generation, &frame.sequence, &frame.display_epoch}) {
    ++*field;
    if (stamp.Matches(frame)) return false;
    --*field;
  }
  const auto before = stamp;
  for (auto* field : {&stamp.physical, &stamp.registration, &stamp.fg_revision,
                      &stamp.generation, &stamp.display_epoch, &stamp.sequence}) {
    ++*field;
    if (stamp == before) return false;
    *field = 0;
    if (stamp.Matches(frame)) return false;
    stamp = before;
  }
  using renodx::addons::dlss5::temporal_backend::presentmon_writer::CarrierTemporalBinding;
  CarrierTemporalBinding owner;
  if (owner.Accepts(99, 3, 55)) return false;
  owner = {.application = 81, .physical = 99, .generation = 3};
  if (!owner.Accepts(99, 3, 55) || owner.Accepts(98, 3, 55) || owner.Accepts(99, 4, 55)) return false;
  owner.last_sequence = 55;
  if (owner.Accepts(99, 3, 55) || owner.Accepts(99, 3, 54) || !owner.Accepts(99, 3, 56)) return false;
  owner = {};
  if (owner.Accepts(99, 3, 56)) return false;
  owner = {.application = 81, .physical = 99, .generation = 4};
  if (owner.Accepts(99, 3, 56) || !owner.Accepts(99, 4, 1)) return false;
  return true;
}
#endif

static bool CheckFlipOwnership() {
  using namespace nexus;
  NativeReceipt pending{};
  pending.hwnd = 7;
  pending.seq = 165;
  pending.source = 1;
  pending.packet_type = 7;
  pending.packet_context = 100;
  pending.packet_qpc = 10;
  pending.window_qpc = 11;
  pending.end = 12;
  pending.flip_qpc = 16;
  pending.whole = 17;
  pending.ok = pending.kernel_ok = true;
  pending.n_packets = pending.n_windows = pending.n_flips = 1;
  pending.plane = {42, 1, 0};
  // A different process can reuse 165 for a real scan, even on this display.
  if (!Submitted(pending) || Verified(pending)) return false;
  auto foreign = pending;
  ObserveIndependent(foreign, 101, 1, 14);
  if (!foreign.context_conflict || Verified(foreign)) return false;
  auto other_display = pending;
  ObserveIndependent(other_display, 100, 2, 14);
  if (Verified(other_display)) return false;
  auto promoted = pending;
  ObserveIndependent(promoted, 100, 1, 14);
  if (!Verified(promoted)) return false;
  ObserveIndependent(promoted, 100, 1, 15);
  if (Verified(promoted)) return false;
  auto late = pending;
  ObserveIndependent(late, 100, 1, 18);
  if (Verified(late)) return false;
  pending.packet_type = 3;
  if (Verified(pending)) return false;
  pending.direct = true;
  pending.direct_source = 1;
  if (!Verified(pending)) return false;
  pending.call_ambiguous = true;
  return !Verified(pending);
}

int main() {
  if (!CheckFlipOwnership()) return 24;
  std::puts("Verified direct and promoted scan ownership across graphics contexts");
  using namespace nexus;
  using Key = std::pair<uint64_t, uint64_t>;
  struct Call {
    uint32_t call_tid{};
    uint64_t end{};
    bool ok{}, call_ambiguous{};
  };
  std::map<Key, Call> calls{
      {{99, 100}, {.call_tid = 7, .end = 120, .ok = true}},
      {{99, 101}, {.call_tid = 8, .end = 121, .ok = true}},
      {{100, 100}, {.call_tid = 7, .end = 120, .ok = true}},
  };
  WriterMarker marker{.chain = 99, .begin = 90, .end = 130, .tid = 7, .phase = 2, .role = 2, .backend = 1};
  if (MatchWriter(marker, calls) != Key{99, 100}) return 1;
  marker.chain = 98;
  if (MatchWriter(marker, calls)) return 2;
  marker.chain = 99;
  marker.tid = 9;
  if (MatchWriter(marker, calls)) return 3;
  marker.tid = 7;
  marker.begin = 101;
  if (MatchWriter(marker, calls)) return 4;
  marker.begin = 90;
  marker.end = 119;
  if (MatchWriter(marker, calls)) return 5;
  marker.end = 130;
  calls[{99, 105}] = {.call_tid = 7, .end = 125, .ok = true};
  if (MatchWriter(marker, calls)) return 6;
  calls[{99, 105}].ok = false;
  if (MatchWriter(marker, calls)) return 7;
  calls.erase({99, 105});
  calls[{99, 100}].end = 0;
  if (MatchWriter(marker, calls)) return 8;
  calls[{99, 100}] = {.call_tid = 7, .end = 120, .ok = true, .call_ambiguous = true};
  if (MatchWriter(marker, calls)) return 9;
  calls[{99, 100}].call_ambiguous = false;
  marker.phase = 0;
  if (MatchWriter(marker, calls)) return 10;
  marker.role = 1;
  marker.backend = 2;
  // A software writer without a source epoch/sequence can still prove the
  // role of this exact native call. It cannot prove a complete generation group.
  if (MatchWriter(marker, calls) != Key{99, 100}) return 11;
  marker.backend = 3;
  if (MatchWriter(marker, calls) != Key{99, 100}) return 12;
  marker.backend = 4;
  if (MatchWriter(marker, calls)) return 13;
  marker.epoch = 7;
  marker.sequence = 110;
  if (MatchWriter(marker, calls) != Key{99, 100}) return 14;
  marker.role = 2;
  marker.phase = 1;
  if (MatchWriter(marker, calls) != Key{99, 100}) return 15;
  marker.phase = 2;
  if (MatchWriter(marker, calls)) return 16;
  marker.phase = 1;
  marker.backend = 5;
  if (MatchWriter(marker, calls)) return 17;
  marker.role = 1;
  marker.phase = 0;
  if (MatchWriter(marker, calls)) return 25;  // Concurrent writer on this chain.
  calls.erase({99, 101});
  if (MatchWriter(marker, calls) != Key{99, 100}) return 26;
  calls[{99, 75}] = {.call_tid = 8, .end = 91, .ok = true};
  if (MatchWriter(marker, calls)) return 27;
  calls[{99, 75}].end = 0;
  if (MatchWriter(marker, calls)) return 28;
  calls[{99, 75}].end = 89;
  if (MatchWriter(marker, calls) != Key{99, 100}) return 29;
  WriterAssignment direct{.marker = marker};
  direct.Merge(marker);
  if (!direct.ambiguous) return 30;
  auto software = marker;
  software.backend = 1;
  direct.Merge(software);
  direct.Merge(marker);
  if (direct.ambiguous || direct.marker.backend != 1) return 31;
  direct.Merge(software);
  direct.Merge(marker);
  if (!direct.ambiguous || direct.marker.backend != 1) return 32;
  marker.epoch = 0;
  if (MatchWriter(marker, calls)) return 33;
  marker.epoch = 7;
  marker.sequence = 0;
  if (MatchWriter(marker, calls)) return 34;
  marker.sequence = 110;
  marker.backend = 6;
  if (MatchWriter(marker, calls) != Key{99, 100}) return 35;
  WriterAssignment filtered{.marker = marker};
  auto ordinary = marker;
  ordinary.backend = 5;
  filtered.Merge(ordinary);
  if (!filtered.ambiguous) return 37;
  filtered.Merge(software);
  if (filtered.ambiguous || filtered.marker.backend != 1) return 38;
  calls[{99, 104}] = {.call_tid = 11, .end = 110, .ok = true};
  if (MatchWriter(marker, calls)) return 39;
  calls.erase({99, 104});
  marker.role = 2;
  marker.phase = 1;
  if (MatchWriter(marker, calls)) return 40;
  marker.backend = 7;
  if (MatchWriter(marker, calls)) return 41;
  std::puts("Verified direct Carrier ownership, concurrency and physical provider precedence");
#ifdef _WIN32
  if (!CheckCarrierStamp()) return 36;
  namespace ffx = renodx::addons::dlss5::temporal_backend::ffx_present_writer;
  ffx::Pending pending;
  ffx::Composition generated{.destination = 81, .thread = 6, .epoch = 2, .sequence = 44, .generated = true};
  if (pending.Take().Matches(81, 6)) return 18;
  pending.Record(generated);
  const auto image = pending.Take();
  if (!image.Matches(81, 6) || !image.generated || image.epoch != 2 || image.sequence != 44) return 19;
  if (image.Matches(80, 6) || image.Matches(81, 7) || pending.Take().Matches(81, 6)) return 20;
  pending.Record(generated);
  generated.generated = false;
  pending.Record(generated);
  if (pending.Take().Matches(81, 6)) return 21;
  pending.Record(generated);
  const auto base = pending.Take();
  if (!base.Matches(81, 6) || base.generated) return 22;
  generated.sequence = 0;
  pending.Record(generated);
  if (pending.Take().Matches(81, 6)) return 23;
#endif
  std::puts("Verified physical writer role association and rejection of ambiguous native calls");
}
