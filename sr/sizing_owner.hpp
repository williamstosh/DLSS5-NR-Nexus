/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <memory>
#include <mutex>

#include "query_size_capability.hpp"

namespace renodx::addons::dlss5::sr {

enum class Api : uint8_t { DX12, DX11, VULKAN };

struct SizeCapability {
  GameMode mode = GameMode::UNKNOWN;
  uint32_t modes = 0;
  std::array<QueryRatioRange, GAME_MODE_COUNT> ranges{};
  QueryStatus query;
  bool accepted = false;
  uint32_t supported_modes = 0;
  std::array<RenderExtent, GAME_MODE_COUNT> targets{};
  QueryRatioRange ffx_range;
  bool unattributed_query = false;

  QueryRatioRange PreciseRange() const noexcept {
    if (query.native_default) return ProjectQueryRatioRange(Source::NATIVE, query, query.output, true);
    if (ffx_range) return ffx_range;
    const auto index = static_cast<size_t>(mode);
    return index < ranges.size() && (modes & (1u << index)) ? ranges[index] : QueryRatioRange{};
  }

  bool Allows(GameMode target, Source source) const noexcept {
    const auto index = static_cast<size_t>(target);
    if (index >= GAME_MODE_COUNT || (!modes && !query.native_default)) return false;
    if (source == Source::FFX) return (modes & (1u << index)) != 0;
    const auto range = PreciseRange();
    if (!range) return false;
    if (target == mode) return true;
    if (source == Source::NATIVE) {
      const auto points = NativeModeRatio(target);
      return points >= range.first && points <= range.last;
    }
    const auto size = targets[index];
    return source == Source::XESS && (supported_modes & (1u << index))
        && size.width >= query.minimum.width && size.width <= query.maximum.width
        && size.height >= query.minimum.height && size.height <= query.maximum.height;
  }
};

namespace sizing {

// The app may destroy the query map before creating the feature. Store
// numeric identities only. Provider contexts own the lifetime of their
// evidence. Reusing a destroyed context address requires a new ticket.
struct Ticket { uint64_t id; };
using Lifetime = std::shared_ptr<const Ticket>;
inline std::array<std::atomic_uint64_t, 32> getter_generations{};
struct Entry {
  Source source = Source::NATIVE;
  Api api{};
  uintptr_t module = 0, context = 0, device = 0, callback = 0;
  uint32_t getter = 0;
  uint64_t id = 0, generation = 0, revision = 0;
  std::weak_ptr<const Ticket> lifetime;
  std::array<QueryStatus, GAME_MODE_COUNT> modes{};
  QueryStatus native_default;
  uint32_t application_queries = 0;
  RenderExtent ffx_maximum;

  bool Live() const noexcept {
    return id && (getter ? generation == getter_generations[std::countr_zero(getter)].load() : !lifetime.expired());
  }
};

struct Host {
  const void* host = nullptr;
  Api api{};
  uintptr_t device = 0;
};
struct State {
  std::mutex mutex;
  std::array<Host, 16> hosts{};
  std::array<Entry, 32> entries{};
  std::atomic_uint64_t serial{0};
  bool full = false;
};
inline State state;

// GetCapabilityParameters has no device argument. Only one unambiguous
// live host can supply it. A change of device invalidates that association.
inline void Device(const void* host, Api api = {}, uintptr_t device = 0) noexcept {
  if (!host) return;
  std::lock_guard lock(state.mutex);
  bool found = false;
  for (auto& item : state.hosts) {
    if (item.host != host) continue;
    api = item.api;
    found = true;
    item = {};
  }
  if (!found && !device) return;
  if (device) {
    bool added = false;
    for (auto& item : state.hosts) {
      if (!item.host) {
        item = {host, api, device};
        added = true;
        break;
      }
    }
    if (!added) state.full = true;
  }
  for (auto& entry : state.entries) {
    if (entry.getter && (state.full || entry.api == api)) entry = {};
  }
}

inline void ReleaseGetter(uint32_t getter) noexcept {
  // Detach can run under the loader lock.
  if (getter) ++getter_generations[std::countr_zero(getter)];
}

inline Lifetime Register(Source source, Api api, const void* module, const void* context,
                         uint32_t getter = 0, const void* callback = nullptr, RenderExtent ffx_maximum = {}) noexcept {
  if (!module || !context || (source == Source::NATIVE && (!getter || !callback))) return {};
  Entry next{.source = source, .api = api, .module = reinterpret_cast<uintptr_t>(module),
             .context = reinterpret_cast<uintptr_t>(context), .callback = reinterpret_cast<uintptr_t>(callback),
             .getter = getter, .ffx_maximum = ffx_maximum};
  std::lock_guard lock(state.mutex);
  Entry* slot = nullptr;
  Entry* oldest = nullptr;
  for (auto& entry : state.entries) {
    if (!entry.Live()) {
      if (!slot) slot = &entry;
    } else if (entry.source == source && entry.context == next.context && entry.module == next.module) {
      // The same pointer cannot identify two registrations.
      entry = {};
      slot = &entry;
    } else if (entry.getter && (!oldest || entry.id < oldest->id)) {
      oldest = &entry;
    }
  }
  if (!slot) slot = oldest;
  if (!slot) return {};
  next.id = ++state.serial;
  if (getter) {
    if (state.full) return {};
    next.generation = getter_generations[std::countr_zero(getter)].load();
    for (const auto& host : state.hosts) {
      if (!host.device || host.api != api) continue;
      if (next.device) return {};
      next.device = host.device;
    }
    if (next.device) *slot = next;
    return {};
  }
  try {
    auto ticket = std::make_shared<Ticket>(Ticket{next.id});
    next.lifetime = ticket;
    *slot = next;
    return ticket;
  } catch (const std::bad_alloc&) {
    return {};
  }
}

// Resolve before invoking the SDK so an in-flight query cannot migrate
// to a new context at the same address.
inline uint64_t Begin(Source source, const void* context, const void* module, const void* callback = nullptr) noexcept {
  if (!context || (!module && !callback)) return 0;
  std::lock_guard lock(state.mutex);
  uint64_t id = 0;
  for (const auto& entry : state.entries) {
    if (!entry.Live() || entry.source != source || entry.context != reinterpret_cast<uintptr_t>(context)
        || entry.callback != reinterpret_cast<uintptr_t>(callback)
        || (module && entry.module != reinterpret_cast<uintptr_t>(module))) continue;
    if (id) return 0;
    id = entry.id;
  }
  return id;
}

inline void Complete(uint64_t id, const QueryStatus& query, bool game = true) noexcept {
  if (!id || (query.size_mode < 0 && !query.native_default)) return;
  std::lock_guard lock(state.mutex);
  for (auto& entry : state.entries) {
    if (entry.id != id || !entry.Live()) continue;
    if (entry.source == Source::NATIVE) {
      entry.native_default = query.native_default ? query : QueryStatus{};
      if (query.native_default) {
        entry.revision = ++state.serial;
        return;
      }
    }
    const auto mode = GameModeFor(entry.source, static_cast<uint32_t>(query.size_mode));
    if (mode >= GameMode::COUNT) return;
    const auto index = static_cast<size_t>(mode);
    auto& current = entry.modes[index];
    const auto previous = current;
    current = query;
    const auto bit = 1u << index;
    if (entry.source == Source::XESS && !game && (entry.application_queries & bit)) {
      // Describe reads the SDK's bounds again during initialization. Keep
      // the actual answer handed to the game only for the same contract.
      if (previous.output == query.output && previous.original == query.original
          && previous.returned.width >= query.minimum.width && previous.returned.height >= query.minimum.height
          && previous.returned.width <= query.maximum.width && previous.returned.height <= query.maximum.height) {
        current = previous;
        current.minimum = query.minimum;
        current.maximum = query.maximum;
      } else {
        entry.application_queries &= ~bit;
      }
    }
    if (entry.source == Source::XESS && previous.output == current.output && previous.original == current.original
        && current.minimum == RenderExtent{} && current.maximum == RenderExtent{}) {
      current.minimum = previous.minimum;
      current.maximum = previous.maximum;
    }
    entry.revision = ++state.serial;
    if (game) entry.application_queries |= bit;
    return;
  }
}

inline bool ValidQuery(const QueryStatus& query, RenderExtent output) noexcept {
  const auto valid = [output](RenderExtent size) {
    return size.width && size.height && size.width <= output.width && size.height <= output.height;
  };
  return query.size_queries && query.output == output && valid(query.original) && valid(query.returned);
}

struct Link {
  uint64_t id = 0;
  bool separate_map = false;
  uint64_t revision = 0;
};

inline Link Native(Api api, const void* module, uintptr_t device, const void* parameters,
                   GameMode mode, RenderExtent render, RenderExtent output, const void* callback = nullptr) noexcept {
  if (!device || !parameters || !module) return {};
  std::lock_guard lock(state.mutex);
  Link result;
  bool ambiguous = false;
  for (const auto& entry : state.entries) {
    if (!entry.getter || !entry.Live() || entry.api != api || entry.device != device
        || entry.module != reinterpret_cast<uintptr_t>(module)) continue;
    const bool same = entry.context == reinterpret_cast<uintptr_t>(parameters)
        && entry.callback == reinterpret_cast<uintptr_t>(callback);
    // Without a game quality key only the same callback and parameter
    // map can associate the default recommendation with a feature.
    if (mode >= GameMode::COUNT && !same) continue;
    const auto& query = mode < GameMode::COUNT ? entry.modes[static_cast<size_t>(mode)] : entry.native_default;
    if (same) return ValidQuery(query, output) ? Link{entry.id, false, entry.revision} : Link{};
    if (!ValidQuery(query, output) || !MatchesRenderSize(render, query.returned)) continue;
    ambiguous |= result.id != 0;
    result = {entry.id, true, entry.revision};
  }
  return ambiguous ? Link{} : result;
}

}  // namespace sizing
}  // namespace renodx::addons::dlss5::sr
