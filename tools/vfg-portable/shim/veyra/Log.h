// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdio>
#include <string>

namespace veyra::log {
inline void line(const char* tag, const std::string& message) {
  std::fprintf(stderr, "[%s] %s\n", tag, message.c_str());
}
inline void error(const char* tag, const std::string& message) { line(tag, message); }
inline void warn(const char* tag, const std::string& message) { line(tag, message); }
inline void info(const char* tag, const std::string& message) { line(tag, message); }
}
