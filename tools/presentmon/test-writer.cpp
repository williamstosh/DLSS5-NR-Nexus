// SPDX-License-Identifier: MIT
#include "writer_match.hpp"
#include <cstdio>
#include <map>

int main() {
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
  std::puts("Verified physical writer role association and rejection of ambiguous native calls");
}
