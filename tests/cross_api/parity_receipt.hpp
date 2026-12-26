/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdio>

namespace nr::test::cross_api {

inline void Receipt(const char* name) {
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int DEV = 1;
#else
  constexpr int DEV = 0;
#endif
  std::printf("PASS case=%s evidence=CPU+MOCK dev=%d\n", name, DEV);
}

}  // namespace nr::test::cross_api
