/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#define NOMINMAX
#include "../../temporal/standalone_xefg_output.hpp"

#include <cstdio>

int main() {
  namespace backend = renodx::addons::dlss5::temporal_backend;
  namespace worker = backend::standalone_xefg_output;
  using backend::presentmon_writer::Role;
  const auto managed = std::make_shared<worker::PhysicalOutput>(true);
  worker::Timing legacy(nullptr, managed, true, 1, nullptr, false);
  const auto pair = legacy.ConfirmedBatch(11, 2, 0, true);
  if (legacy.UsesNexusSoftwarePacing() || !pair.nexus_legacy_pair
      || legacy.WriterRole(pair, 0, false, false) != Role::GENERATED
      || legacy.WriterRole(pair, 1, true, false) != Role::BASE
      || legacy.WriterRole({}, 0, true, false) != Role::BASE) return 1;
  if (legacy.WriterRole(pair, 1, false, false) || legacy.WriterRole(pair, 0, true, false)
      || legacy.WriterRole(legacy.ConfirmedBatch(12, 2, 0), 0, false, false)
      || legacy.WriterRole({}, 0, false, false)) return 2;

  worker::Timing unmanaged(nullptr, std::make_shared<worker::PhysicalOutput>(false));
  worker::Timing host(nullptr, managed, false);
  worker::Timing relay(nullptr, managed, true, 1, nullptr, false, managed.get());
  worker::Timing staged(nullptr, managed, true, 3);
  for (auto* other : {&unmanaged, &host, &relay, &staged}) {
    if (other->ConfirmedBatch(11, 2, 0, true).nexus_legacy_pair || other->WriterRole(pair, 0, false, false)
        || other->WriterRole({}, 0, true, false)) return 3;
  }
  worker::Timing software(nullptr, managed, true, 3, nullptr, true, nullptr, true);
  const auto group = software.ConfirmedBatch(11, 4, 7);
  if (software.WriterRole(group, 1, false, true) != Role::GENERATED
      || software.WriterRole(group, 3, true, false) != Role::BASE
      || software.WriterRole(group, 1, true, true) || software.WriterRole(group, 3, false, false)) return 4;
  std::puts("MOCK: managed XeFG pair, missing and conflicting roles, excluded writers and software output passed");
  return 0;
}
