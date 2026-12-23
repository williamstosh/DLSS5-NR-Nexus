// PresentData's console, file logging and stack trace libraries are not linked into the sampler.
#pragma once
#include <stdexcept>

struct NoLog {
  constexpr explicit operator bool() const { return false; }
  template <class T>
  constexpr NoLog pmwatch(const T&) const { return {}; }
  template <class T>
  constexpr NoLog hr(const T&) const { return {}; }
};
#define pmlog_warn(...) \
  NoLog {}
#define pmlog_error(...) \
  NoLog {}
#define pmlog_info(...) \
  NoLog {}
#define pmlog_dbg(...) \
  NoLog {}

namespace pmon::util {
template <class E>
E Except(const char* message) { return E(message); }
}  // namespace pmon::util
#define PM_DEFINE_EX(name)                   \
  struct name : std::runtime_error {         \
    using std::runtime_error::runtime_error; \
  }
