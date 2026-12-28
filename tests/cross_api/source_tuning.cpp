/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <cstdio>
#include <cstdlib>
#include <stdexcept>

#define NR_NEXUS_CARRIER_HOST
#include "../../bridge/source_tuning.hpp"
#include "parity_receipt.hpp"

namespace {
using namespace renodx::addons::dlss5::bridge;
using Field = SourceTuningField;

void Check(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "FAIL source tuning: %s\n", message);
  std::exit(1);
}

SourceTuningValues Defaults() {
  SourceTuningValues result;
  for (size_t i = 0; i < result.size(); ++i) result[i] = SourceTuningDefault(static_cast<Field>(i));
  return result;
}
}  // namespace

int main() {
  auto active = Defaults();
  auto saved = active;
  SourceTuningControl source;
  for (const auto field : {Field::DEPTH_DX9, Field::DEPTH_DX10, Field::DEPTH_DX11, Field::DEPTH_GL}) {
    const auto index = static_cast<size_t>(field);
    Check(active[index] == 1 && !SourceTuningValueAllowed(field, 0), "default automatic precision, no off switch");
    active[index] = saved[index] = 0;
    source.Initialize(0xa000, active, saved);
    Check(source.Read().Get(field).active == 1 && source.Read().Get(field).saved == 1, "legacy zero maps to automatic");
    active[index] = 2;
    source.Initialize(0xa000, active, saved);
    Check(source.Read().Get(field).active == 2 && source.Read().Get(field).saved == 1, "preserve 32-bit preference");
    active[index] = saved[index] = 1;
  }
  source.Initialize(0xa000, active, saved);
  Check(source.Read().Get(Field::SYNC_INTERVAL).active == SOURCE_TUNING_INHERIT, "sync follows game by default");
  Check(source.Read().Get(Field::MAX_FRAME_LATENCY).active == 0, "latency default does not alter game");
  Check(source.Read().Supports(Field::DEPTH_DX10) && source.Read().Supports(Field::PRESERVE_SIZE)
        && source.Read().Supports(Field::MAX_FRAME_LATENCY) && source.Read().Supports(Field::SYNC_INTERVAL),
        "DX10 source settings available");
  Check(!source.Request(Field::DEPTH_DX11, 1) && !source.Request(Field::MAX_FRAME_LATENCY, 17)
        && !source.Request(Field::DEPTH_DX10, 3), "reject mismatched API or invalid values");

  SourceTuningSnapshot snapshot;
  Check(!SourceTuningBinding::Exchange(sizeof(snapshot), UINT32_MAX, 0, &snapshot), "unbound carrier cannot edit");
  {
    SourceTuningBinding binding(source);
    Check(!SourceTuningBinding::Exchange(sizeof(snapshot) - 1, UINT32_MAX, 0, &snapshot), "size mismatch rejected");
    Check(SourceTuningBinding::Exchange(sizeof(snapshot), static_cast<uint32_t>(Field::DEPTH_DX10), 2, &snapshot),
          "accepted source request");
    Check(snapshot.Get(Field::DEPTH_DX10).requested == 2 && snapshot.Get(Field::DEPTH_DX10).saved == 1
              && snapshot.Get(Field::DEPTH_DX10).active == 1,
          "request does not imply saved or active");
    Check(!SourceTuningBinding::Exchange(sizeof(snapshot), static_cast<uint32_t>(Field::DEPTH_DX10), 1, &snapshot),
          "pending request cannot be overwritten");
    unsigned calls = 0;
    source.Receive([&](Field field, uint32_t value) {
      ++calls;
      Check(field == Field::DEPTH_DX10 && value == 2, "one original request on source");
      saved[static_cast<size_t>(field)] = value;
      return true;
    });
    source.Receive([&](Field, uint32_t) {
      ++calls;
      return false;
    });
    Check(calls == 1 && source.Read().Get(Field::DEPTH_DX10).saved == 2
              && source.Read().Get(Field::DEPTH_DX10).active == 1,
          "save acknowledged, startup unchanged");
    Check(source.Request(Field::SYNC_INTERVAL, 1), "valid V-Sync request");
    source.Receive([](Field, uint32_t) { return false; });
    Check(source.Read().Get(Field::SYNC_INTERVAL).failed && source.Read().Get(Field::SYNC_INTERVAL).saved == SOURCE_TUNING_INHERIT,
          "failed save keeps previous preference");
    Check(source.Request(Field::SYNC_INTERVAL, 0), "retry after rejected write");
    source.Receive([](Field, uint32_t) -> bool { throw std::runtime_error("save failed"); });
    Check(source.Read().Get(Field::SYNC_INTERVAL).failed, "exception reported without leaving a permanently pending request");
    Check(source.Request(Field::SYNC_INTERVAL, SOURCE_TUNING_INHERIT), "inherit request can retry");
    source.Receive([](Field, uint32_t) { return true; });
    Check(!source.Read().Get(Field::SYNC_INTERVAL).failed, "success clears prior write failure");
    Check(source.Request(Field::MAX_FRAME_LATENCY, 3), "one pending request at retirement");
  }
  Check(!SourceTuningBinding::Exchange(sizeof(snapshot), UINT32_MAX, 0, &snapshot), "retired session unavailable");
  SourceTuningControl recreated;
  recreated.Initialize(0xa000, active, saved);
  Check(recreated.Read().Get(Field::DEPTH_DX10).saved == 2 && recreated.Read().Get(Field::DEPTH_DX10).active == 1
            && recreated.Read().Get(Field::MAX_FRAME_LATENCY).requested == SOURCE_TUNING_NO_REQUEST
            && recreated.Read().Get(Field::MAX_FRAME_LATENCY).saved == 0,
        "generation keeps persisted settings, no phantom save of abandoned request");
  recreated.Initialize(0xa000, saved, saved);
  Check(recreated.Read().Get(Field::DEPTH_DX10).active == 2, "next launch uses saved settings");

  for (const uint32_t api : {0x9000u, 0xa000u, 0xb000u, 0xc000u, 0x10000u, 0x20000u}) {
    recreated.Initialize(api, active, saved);
    Check(recreated.Read().Supports(Field::DEPTH_DX9) == (api == 0x9000u), "DX9 depth eligibility");
    Check(recreated.Read().Supports(Field::DEPTH_DX10) == (api == 0xa000u), "DX10 depth eligibility");
    Check(recreated.Read().Supports(Field::DEPTH_DX11) == (api == 0xb000u), "DX11 depth eligibility");
    Check(recreated.Read().Supports(Field::DEPTH_GL) == (api == 0x10000u), "GL depth eligibility");
    Check(recreated.Read().Supports(Field::UPGRADE_D3D9) == (api == 0x9000u), "9Ex migration eligibility");
    Check(recreated.Read().Supports(Field::PRESERVE_SIZE) == (api == 0xa000u || api == 0xb000u || api == 0xc000u),
          "preservation only for DXGI");
    Check(recreated.Read().Supports(Field::MAX_FRAME_LATENCY) == (api == 0xa000u || api == 0xb000u),
          "latency only for DX10/11");
    Check(recreated.Read().Supports(Field::SYNC_INTERVAL) == (api >= 0x9000u && api <= 0xc000u),
          "sync only for DX9 and DXGI");
  }
  std::printf("PASS source tuning: request/readback/lifecycle/API contracts (%zu-bit)\n", sizeof(void*) * 8);
  std::puts("NR_RELEASE_PARITY cross-api-source-tuning lifecycle request=pending save=source failure=retry startup=separate recreation=persisted");
  std::puts("NR_RELEASE_PARITY cross-api-source-tuning scope invalid=refused api=matched retired=refused sync=inherit");
  nr::test::cross_api::Receipt("cross-api-source-tuning");
}
