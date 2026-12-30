// Copyright (C) 2026
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "scene_availability.hpp"

namespace renodx::addons::dlss5::nnm_pipeline {

inline constexpr char REQUEST_KEY[] = "NNMPipelinePresetRequest";
inline constexpr char RESULT_KEY[] = "NNMPipelinePresetResult";
enum class Goal : uint8_t { LOW_LATENCY, BALANCED, SMOOTH };
enum class State : uint8_t { PENDING, APPLYING, SAVED, FAILED, INTERRUPTED };
struct Request {
  std::string id;
  Goal goal;
};

// The original NNM wire names remain readable, but now designate the three
// unified official profiles, not a separate frame-generation preset.
constexpr int OfficialSlot(Goal goal) {
  switch (goal) {
    case Goal::LOW_LATENCY: return 0;
    case Goal::BALANCED: return 1;
    case Goal::SMOOTH: return 2;
  }
  return -1;
}

inline std::optional<Request> Parse(std::string_view raw) {
  if (raw.size() < 34 || raw[32] != ':') return {};
  const auto id = raw.substr(0, 32);
  if (id.find_first_not_of("0123456789abcdef") != std::string_view::npos) return {};
  const auto name = raw.substr(33);
  if (name == "low_latency") return Request{.id = std::string(id), .goal = Goal::LOW_LATENCY};
  if (name == "balanced") return Request{.id = std::string(id), .goal = Goal::BALANCED};
  if (name == "smooth") return Request{.id = std::string(id), .goal = Goal::SMOOTH};
  return {};
}

constexpr std::string_view Name(State state) {
  switch (state) {
    case State::APPLYING: return "applying";
    case State::SAVED: return "saved";
    case State::FAILED: return "failed";
    case State::INTERRUPTED: return "interrupted";
    default: return "pending";
  }
}

inline std::string Receipt(const Request& request, State state) {
  return request.id + ":" + std::string(Name(state));
}

inline std::optional<State> ReceiptState(const Request& request, std::string_view raw) {
  if (raw.size() < 34 || raw.substr(0, 32) != request.id || raw[32] != ':') return {};
  for (const auto state : {State::PENDING, State::APPLYING, State::SAVED, State::FAILED, State::INTERRUPTED}) {
    if (raw.substr(33) == Name(state)) return state;
  }
  return {};
}

// Wait for a live output and adapter. When Scene Feed has not identified a
// source yet, allow the ordinary pipeline policy to receive UNKNOWN after a
// bounded learning interval; never relabel it as native or absent.
constexpr bool Ready(bool live_output, bool adapter_known, bool busy,
                     scene_feed::Availability availability, int64_t elapsed_ns) {
  if (!live_output || !adapter_known || busy) return false;
  return availability == scene_feed::Availability::VALID
      || availability == scene_feed::Availability::ABSENT
      || availability == scene_feed::Availability::PARTIAL
      || elapsed_ns >= 3'000'000'000LL;
}

}  // namespace renodx::addons::dlss5::nnm_pipeline
