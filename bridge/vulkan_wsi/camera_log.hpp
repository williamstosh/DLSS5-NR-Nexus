/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// The upstream observer's optional log can include raw shader constants.
// Keep those values out of both Bridge builds.
namespace scene_feed::bridge {
void Log(const wchar_t*, ...) noexcept {}
}  // namespace scene_feed::bridge
