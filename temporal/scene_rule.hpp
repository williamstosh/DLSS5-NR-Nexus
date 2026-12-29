/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <type_traits>

namespace renodx::addons::dlss5::scene_feed::database {

enum class Api : uint32_t { SOURCE, DX9, DX9EX, DX10, DX11, DX12, VULKAN, OPENGL };
enum class Route : uint32_t { PROCESS, NATIVE, BRIDGE, CARRIER };
enum class Field : uint32_t { MOTION, DEPTH, CAMERA, JITTER, RESET, HISTORY, HUDLESS, UI, LAYERS, DIMENSIONS, PASS, SR, COLOR };
enum class State : uint32_t { UNKNOWN, LEARNING, CONFIRMED };
enum class Source : uint32_t { NONE, SHARED, LOCAL, COMBINED };
enum class Evidence : uint32_t { LOOKUP, LOCATED, PROVEN, CONTRADICTION, MISSING, AVAILABLE };

#if defined(NR_NEXUS_DEV_CONTROL)
// Keep the chosen lookup, never a pointer into a replaceable program index.
// A recipe may name the image and leave its decoding to another source.
struct RuleUse {
  enum class Method : uint8_t { NONE, TEMPORAL, SRV, RTV, UAV, DECODE, DSV };

  uint64_t layout = 0;
  uint32_t format = 0;
  Method method = Method::NONE;
  Source source = Source::NONE;
  bool direct = false;
  // The motion observer already timestamps the beginning of a reading.
  // This can be known even when no catalog recipe supplied the decoder.
  uint64_t start_qpc = 0;

  bool operator==(const RuleUse&) const = default;

  const char* MethodName() const noexcept {
    switch (method) {
      case Method::TEMPORAL: return "dx11.temporal";
      case Method::SRV: return "shader.srv";
      case Method::RTV: return "shader.rtv";
      case Method::UAV: return "shader.uav";
      case Method::DSV: return "shader.dsv";
      case Method::DECODE: return "motion.decode";
      default: return "";
    }
  }

  const char* SourceName() const noexcept {
    switch (source) {
      case Source::LOCAL: return "local";
      case Source::SHARED: return "shared";
      case Source::COMBINED: return "combined";
      default: return "";
    }
  }
};

struct RuleUses {
  RuleUse motion, depth, decode;
  // A sparse object texture was read by the dispatched camera compositor.
  // This records the input binding, not the number of written pixels.
  bool object_input = false;
};
#endif

// Keep existing signatures where a producer already has one. For layouts
// built from multiple numeric fields use the same byte order on both ABIs.
constexpr uint64_t Layout(std::initializer_list<uint64_t> parts) noexcept {
  uint64_t hash = 14695981039346656037ull;
  for (auto part : parts) {
    for (unsigned i = 0; i < 8; ++i) {
      hash = (hash ^ (part & 0xff)) * 1099511628211ull;
      part >>= 8;
    }
  }
  return hash;
}

// Use only on layout changes or learning events. The caller owns the
// method literal and never passes resource handles as part of the layout.
struct Key {
  Api api = Api::SOURCE;
  Route route = Route::PROCESS;
  Field field{};
  uint32_t format = 0;
  uint64_t layout = 0;
  const char* method = nullptr;
};

struct Recipe {
  char value[160]{};
  std::array<uint32_t, 16> words{};
  uint32_t count = 0;

  bool Set(std::string_view name) noexcept {
    if (name.size() >= sizeof(value)) return false;
    name.copy(value, name.size());
    value[name.size()] = 0;
    return true;
  }
};

struct Reading {
  Recipe recipe{};
  State state = State::UNKNOWN;
  Source source = Source::NONE;
  double score = 0;
  bool Direct() const noexcept { return state == State::CONFIRMED; }
  bool Known() const noexcept { return state != State::UNKNOWN; }
};

// Bridge and Carrier call into the host that owns the snapshot. No STL
// allocations, GPU objects or host state are transferred across modules.
using Exchange = void(__stdcall*)(uint32_t, const Key*, Evidence, const Recipe*, Reading*) noexcept;
inline std::atomic<Exchange> exchange{nullptr};
inline std::atomic<uint32_t> generation{0};

// Command recording threads can outlive a profile or add-on reload.
inline void BindHost(Exchange host) noexcept {
  if (exchange.exchange(host, std::memory_order_acq_rel) != host) {
    generation.fetch_add(1, std::memory_order_release);
  }
}

inline bool Ready() noexcept { return exchange.load(std::memory_order_acquire) != nullptr; }

inline Reading Lookup(const Key& key) noexcept {
  Reading result;
  if (const auto host = exchange.load(std::memory_order_acquire)) {
    host(sizeof(result), &key, Evidence::LOOKUP, nullptr, &result);
  }
  return result;
}

inline void Record(const Key& key, const Recipe& recipe, Evidence evidence) noexcept {
  if (const auto host = exchange.load(std::memory_order_acquire)) {
    host(sizeof(Reading), &key, evidence, &recipe, nullptr);
  }
}

static_assert(std::is_trivially_copyable_v<Key> && std::is_trivially_copyable_v<Reading>);

}  // namespace renodx::addons::dlss5::scene_feed::database
