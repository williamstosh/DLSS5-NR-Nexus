/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <sr/query_size_capability.hpp>

namespace sr_query_size_capability_tests {

namespace sr = renodx::addons::dlss5::sr;
inline constexpr sr::RenderExtent OUTPUT{3840, 2160};

static_assert([] {
  sr::QueryStatus current{
      .size_queries = 1, .size_mode = 2,
      .output = OUTPUT, .original = {2200, 1250},
      .minimum = {1919, 1180}, .maximum = {2510, 1577}};
  if (sr::ProjectQueryRatioRange(sr::Source::NATIVE, current, OUTPUT, true)
      != sr::QueryRatioRange{5461, 6537}) return false;
  if (sr::ProjectQueryRatioRange(sr::Source::NATIVE, current, OUTPUT, false)
      || sr::ProjectQueryRatioRange(sr::Source::NATIVE, current, {1920, 1080}, true)
      || sr::ProjectQueryRatioRange(sr::Source::FFX, current, OUTPUT, true)) return false;
  current.minimum.height = 0;
  if (sr::ProjectQueryRatioRange(sr::Source::NATIVE, current, OUTPUT, true)) return false;
  current.minimum = current.maximum = current.original;
  return !sr::ProjectQueryRatioRange(sr::Source::NATIVE, current, OUTPUT, true);
}());

static_assert([] {
  sr::QueryStatus current{
      .size_queries = 1, .size_mode = 103,
      .output = OUTPUT, .original = {2560, 1440},
      .minimum = {1280, 720}, .maximum = {4000, 2300}};
  if (sr::ProjectQueryRatioRange(sr::Source::XESS, current, OUTPUT, true)
      != sr::QueryRatioRange{3333, 10000}) return false;
  current.maximum = {2560, 1440};
  return sr::ProjectQueryRatioRange(sr::Source::XESS, current, OUTPUT, true)
      == sr::QueryRatioRange{3333, 6667};
}());

}  // namespace sr_query_size_capability_tests
