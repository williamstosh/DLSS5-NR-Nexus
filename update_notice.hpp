/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <string_view>

namespace renodx::addons::dlss5::update {

enum class NoticeKind { PLUGIN, DATABASE };
using NoticeSink = void (*)(NoticeKind, std::string_view) noexcept;
inline std::atomic<NoticeSink> notice_sink{nullptr};
inline std::atomic_bool notify_enabled{true};

inline void PublishNotice(NoticeKind kind, std::string_view version) noexcept {
  if (auto sink = notice_sink.load(std::memory_order_acquire);
      sink && notify_enabled.load(std::memory_order_relaxed)) sink(kind, version);
}
}  // namespace renodx::addons::dlss5::update
