/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "scene_options.hpp"
#include "scene_rule.hpp"

#if __has_include(<utils/hash.hpp>)
#include <utils/hash.hpp>
#elif __has_include("../../../utils/hash.hpp")
#include "../../../utils/hash.hpp"
#endif

namespace renodx::addons::dlss5::scene_feed::database::program {

struct Binding {
  State state = State::UNKNOWN;
  uint32_t slot = UINT32_MAX;
  uint32_t format = 0;
  std::string method, value;
  std::array<uint32_t, 16> words{};
  uint32_t count = 0;
  double score = 0;
  Source source = Source::NONE;
  uint64_t layout = 0;

  bool Known() const noexcept { return state != State::UNKNOWN; }
  bool Direct() const noexcept { return state == State::CONFIRMED; }
  bool Fits(uint32_t actual_format) const noexcept { return Known() && (!format || format == actual_format); }
  bool Srv(uint32_t bound_slot, uint32_t actual_format) const noexcept {
    return slot == bound_slot && method == "shader.srv" && Fits(actual_format);
  }
};

struct Bindings {
  uint64_t layout = 0;
  std::string pass;
  std::array<Binding, static_cast<size_t>(Field::COLOR) + 1> fields{};
  mutable bool reported = false;
  Binding& Get(Field field) noexcept { return fields[static_cast<size_t>(field)]; }
  const Binding& Get(Field field) const noexcept { return fields[static_cast<size_t>(field)]; }

  // A match activates the descriptor in the existing diagnostics. It does
  // not report successful capture, award a proof or change a score.
  void Observe(Api api) const noexcept {
    std::atomic_ref flag(reported);
    if (!layout || flag.load(std::memory_order_relaxed) || !Ready() || flag.exchange(true)) return;
    for (size_t i = 0; i < fields.size(); ++i) {
      const auto& item = fields[i];
      if (item.Known()) {
        Lookup({api, Route::PROCESS, static_cast<Field>(i), item.format, layout, item.method.c_str()});
      }
    }
  }
};

enum class Hash : uint8_t { CRC32, FNV32, DIGEST64, SHORT64, MARKERS };

// D3D private data and pipeline maps own only this plain identity. Bytecode
// and live bindings never leave the source module or enter the catalog.
struct Tag {
  uint64_t digest = 0, short64 = 0;
  uint32_t crc = 0, fnv = 0, revision = 0, entry = 0;
  uint32_t pending = 0;
  Api api = Api::SOURCE;
  bool compute = false;
  bool vertex = false;

  uint8_t Stage() const noexcept { return vertex ? 2 : static_cast<uint8_t>(compute); }
};

static_assert(std::is_trivially_copyable_v<Tag>);

struct Index {
  using Signature = std::tuple<Api, uint8_t, Hash, uint64_t>;
  using Stage = std::pair<Api, uint8_t>;
  struct Pattern {
    std::vector<std::string> terms;
    uint32_t entry;
  };

  uint32_t revision = 0;
  std::map<Signature, uint32_t> signatures;
  std::map<Stage, std::vector<Pattern>> patterns;
  std::vector<std::shared_ptr<Bindings>> programs{nullptr};
  std::vector<uint32_t> resolved;
  std::array<std::shared_ptr<Bindings>, static_cast<size_t>(Api::OPENGL) + 1> named;
  std::array<std::array<uint32_t, 3>, static_cast<size_t>(Api::OPENGL) + 1> algorithms{};

  static constexpr uint32_t Bit(Hash hash) noexcept { return 1u << static_cast<unsigned>(hash); }

  Bindings& Named(Api api) {
    auto& binding = named[static_cast<size_t>(api)];
    if (!binding) binding = std::make_shared<Bindings>();
    return *binding;
  }

  Bindings& Add(Api api, bool compute, Hash hash, uint64_t fingerprint, std::vector<std::string> markers = {},
                bool vertex = false) {
    const auto stage = Tag{.compute = compute, .vertex = vertex}.Stage();
    auto [it, added] = signatures.try_emplace({api, stage, hash, fingerprint}, static_cast<uint32_t>(programs.size()));
    if (added) {
      programs.emplace_back(std::make_shared<Bindings>());
      algorithms[static_cast<size_t>(api)][stage] |= Bit(hash);
      if (!markers.empty()) patterns[{api, stage}].push_back({std::move(markers), it->second});
    }
    return *programs[it->second];
  }

  uint32_t Find(const Tag& tag, std::string_view bytes = {}) const noexcept {
    const auto lookup = [&](Hash algorithm, uint64_t value) {
      const auto found = signatures.find({tag.api, tag.Stage(), algorithm, value});
      return found == signatures.end() ? 0u : found->second;
    };
    if (tag.digest) {
      if (const auto entry = lookup(Hash::DIGEST64, tag.digest)) return entry;
    }
    if (tag.crc) {
      if (const auto entry = lookup(Hash::CRC32, tag.crc)) return entry;
    }
    if (tag.fnv) {
      if (const auto entry = lookup(Hash::FNV32, tag.fnv)) return entry;
    }
    if (tag.short64) {
      if (const auto entry = lookup(Hash::SHORT64, tag.short64)) return entry;
    }
    if (!bytes.empty()) {
      const auto it = patterns.find({tag.api, tag.Stage()});
      if (it != patterns.end()) {
        for (const auto& pattern : it->second) {
          if (std::ranges::all_of(pattern.terms, [&](const auto& term) {
                if (bytes.find(term) != bytes.npos) return true;
                if (term.find('/') == term.npos) return false;
                return std::search(bytes.begin(), bytes.end(), term.begin(), term.end(), [](char actual, char expected) {
                         return actual == expected || (actual == '\\' && expected == '/');
                       }) != bytes.end();
              })) {
            return pattern.entry;
          }
        }
      }
    }
    return 0;
  }
};

inline std::atomic<std::shared_ptr<const Index>> current{};
inline std::atomic_uint32_t revision{0};
inline std::atomic_bool before_hud_dx11{false};
inline std::atomic_bool geometry_dx12{false};

// Only shader registrations racing the initial background load use this
// list. Keep debug names (paths can use either separator), not shader code.
struct Pending {
  Tag signature;
  std::string names;

  Pending(Tag tag, std::string_view bytes) : signature(tag) {
    if ((tag.api != Api::DX11 && tag.api != Api::DX12) || tag.compute) return;
    for (size_t i = 0; i < bytes.size();) {
      const size_t first = i;
      while (i < bytes.size() && bytes[i] >= ' ' && bytes[i] <= '~') ++i;
      if (i - first >= 4) {
        names.append(bytes.substr(first, i - first));
        names.push_back('\0');
      }
      ++i;
    }
  }
};

inline std::mutex load_mutex;
inline std::vector<Pending> loading;
inline bool collecting = false;

inline void BeginLoad() {
  const std::lock_guard lock(load_mutex);
  collecting = true;
}

inline bool BeforeHudDX11() noexcept { return before_hud_dx11.load(std::memory_order_relaxed) && Enabled(); }

// The database worker publishes one immutable program table per snapshot.
// Shaders registered while it was loading retain their numeric signatures.
inline void Publish(std::shared_ptr<Index> index) {
  const auto next = revision.load(std::memory_order_relaxed) + 1;
  if (index) index->revision = next;
  const bool hud = index && std::ranges::any_of(index->signatures, [&](const auto& item) {
    if (std::get<0>(item.first) != Api::DX11 || std::get<1>(item.first)) return false;
    const auto& field = index->programs[item.second]->Get(Field::HUDLESS);
    return field.Direct() && field.method == "shader.rtv" && field.value == "rtv-before";
  });
  const bool geometry = index && std::ranges::any_of(index->signatures, [&](const auto& item) {
    return std::get<0>(item.first) == Api::DX12
        && (std::get<1>(item.first) == 2 || index->programs[item.second]->pass == "scene");
  });
  std::vector<Pending> pending;
  {
    const std::lock_guard lock(load_mutex);
    collecting = false;
    pending.swap(loading);
    current.store(index, std::memory_order_release);
  }
  if (index && !pending.empty()) {
    index->resolved.reserve(pending.size());
    for (const auto& item : pending) index->resolved.push_back(index->Find(item.signature, item.names));
  }
  before_hud_dx11.store(hud, std::memory_order_release);
  geometry_dx12.store(geometry, std::memory_order_release);
  revision.store(next, std::memory_order_release);
}

inline Tag Identify(Api api, bool compute, const void* code, size_t size, uint32_t crc = 0, uint32_t fnv = 0,
                    bool vertex = false) noexcept {
  if (!Enabled()) return {};
  auto index = current.load(std::memory_order_acquire);
  Tag tag{};
  tag.api = api;
  tag.compute = compute;
  tag.vertex = vertex;
  tag.revision = index ? index->revision : 0;
  const auto mask = index ? index->algorithms[static_cast<size_t>(api)][tag.Stage()]
                          : (vertex ? Index::Bit(Hash::MARKERS) : ~0u);
  if (!mask) return tag;
  tag.crc = crc;
  tag.fnv = fnv;
  std::string_view bytes;
  if (code && size) {
    bytes = {static_cast<const char*>(code), size};
    if (size >= 20 && bytes.substr(0, 4) == "DXBC") std::memcpy(&tag.digest, bytes.data() + 4, sizeof(tag.digest));
    const auto* source = static_cast<const uint8_t*>(code);
    if (!fnv && (mask & Index::Bit(Hash::FNV32))) {
      tag.fnv = 2166136261u;
      for (size_t i = 0; i < size; ++i) tag.fnv = (tag.fnv ^ source[i]) * 16777619u;
    }
    if (mask & Index::Bit(Hash::SHORT64)) {
      // Styx2 uses a shortened offset basis, distinct from standard FNV-1a.
      tag.short64 = 1469598103934665603ull;
      for (size_t i = 0; i < size; ++i) tag.short64 = (tag.short64 ^ source[i]) * 1099511628211ull;
    }
#if __has_include(<utils/hash.hpp>) || __has_include("../../../utils/hash.hpp")
    if (!crc && (mask & Index::Bit(Hash::CRC32))) tag.crc = utils::hash::ComputeCRC32(source, size);
#endif
  }
  if (!index) {
    try {
      Pending pending(tag, bytes);
      const std::lock_guard lock(load_mutex);
      if (collecting) {
        loading.emplace_back(std::move(pending));
        tag.pending = static_cast<uint32_t>(loading.size());
        tag.revision = revision.load(std::memory_order_relaxed) + 1;
        return tag;
      }
      index = current.load(std::memory_order_acquire);
    } catch (const std::bad_alloc&) {
      return tag;
    }
  }
  if (index) {
    tag.revision = index->revision;
    tag.entry = index->Find(tag, bytes);
  }
  return tag;
}

inline uint32_t Resolve(const Tag& tag, const Index& index) noexcept {
  if (tag.revision != index.revision) return index.Find(tag);
  if (!tag.pending) return tag.entry;
  if (revision.load(std::memory_order_acquire) != index.revision || tag.pending > index.resolved.size()) return 0;
  return index.resolved[tag.pending - 1];
}

inline bool MayMatch(const Tag& tag) noexcept {
  if (!tag.pending) return tag.entry != 0;
  const auto index = current.load(std::memory_order_acquire);
  return !index || revision.load(std::memory_order_acquire) != index->revision || Resolve(tag, *index) != 0;
}

inline std::shared_ptr<const Bindings> Read(const Tag& tag) noexcept {
  if (tag.api == Api::SOURCE || (!tag.entry && !tag.pending && tag.revision == revision.load(std::memory_order_acquire))) return {};
  if (!Enabled()) return {};
  const auto index = current.load(std::memory_order_acquire);
  if (!index) return {};
  const auto& result = index->programs[Resolve(tag, *index)];
  if (result) result->Observe(tag.api);
  return result;
}

inline std::shared_ptr<const Bindings> Named(Api api) noexcept {
  if (!Enabled()) return {};
  const auto index = current.load(std::memory_order_acquire);
  if (!index) return {};
  return index->named[static_cast<size_t>(api)];
}

}  // namespace renodx::addons::dlss5::scene_feed::database::program
