/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cstdint>
#include <type_traits>

#include "scene_rule.hpp"
#include "scene_rule_position.hpp"

namespace renodx::addons::dlss5::scene_feed::layer_rule {

enum class Method : uint32_t { NONE, DIRECT, COPY, SAME, REDRAW, APART, PROXY, SCENE, PROGRAM };

// A pass identifies its ordered bindings. The choice is the input ordinal,
// never a slot handle, COM identity, frame number or live clear value.
struct Input {
  uint64_t layout = 0;
  uint32_t format = 0;
  uint32_t index = 0;
  bool operator==(const Input&) const = default;
};

struct Sample {
  uint64_t layout = 0;
  uint32_t format = 0;
  Method method = Method::NONE;
  Input picture, panel;
  bool operator==(const Sample&) const = default;

  // Preserve an earlier isolated panel through a later display transform.
  void Include(const Sample& source) noexcept {
    if (!layout) {
      *this = source;
      return;
    }
    layout = database::Layout({layout, source.layout, static_cast<uint32_t>(source.method)});
    if (!panel.layout) {
      panel = source.panel;
    }
  }
};
static_assert(sizeof(Sample) == 48 && std::is_trivially_copyable_v<Sample>);

using Position = database::Position<2>;

// A host can be rebound at the same address. In a running session a
// completed comparison may also change the choice seen by draw threads.
inline std::atomic<uint32_t> selection_revision{0};
struct Revision {
  uint32_t host = 0, selection = 0;
  bool operator==(const Revision&) const = default;

  static Revision Current() noexcept {
    return {database::generation.load(std::memory_order_acquire), selection_revision.load(std::memory_order_acquire)};
  }
};

inline database::Key Binding(const Input& input, database::Field field, database::Route route) noexcept {
  return {.route = route, .field = field, .format = input.format, .layout = input.layout,
          .method = field == database::Field::UI ? "layer.panel" : "layer.picture"};
}

// Look up the binding when its pass changes. DX12 command lists may be
// recorded simultaneously, so the hints carry no resources or mutable
// drawing state between recording threads.
struct Choice {
  uint32_t index = UINT32_MAX;
  Method method = Method::NONE;
  bool direct = false;
};

inline Choice Preferred(const Input& input, uint32_t count, database::Field field, database::Route route) noexcept {
  if (!input.layout || !count || !database::Ready()) return {};
  struct Hints {
    Revision revision;
    Position picture, panel;
  };
  static thread_local Hints hints;
  const auto current = Revision::Current();
  if (hints.revision != current) hints = {.revision = current};
  auto& position = (field == database::Field::UI ? hints.panel : hints.picture);
  position.Select(Binding(input, field, route));
  const auto method = static_cast<Method>(position.words[0]);
  if (!position.Known() || position.words[1] >= count) return {};
  if (field == database::Field::UI ? method != Method::APART
                                   : method != Method::SAME && method != Method::REDRAW) return {};
  return {.index = position.words[1], .method = method, .direct = position.Direct()};
}

// The comparison retires asynchronously. A placement is proven only by
// an actual completed comparison belonging to that same observed layout.
struct Verification {
  Revision revision;
  Sample sample;
  Position capture, picture, panel;
  uint64_t first = 0;
  database::Route route = database::Route::PROCESS;

  void Report(bool verified) noexcept {
    bool changed = false;
    const auto observe = [&](Position& position, Method method, uint32_t index) {
      const Position::Words words{static_cast<uint32_t>(method), index};
      const bool direct = position.Direct();
      const bool contrary = position.Known() && position.words != words;
      position.Observe(words, verified);
      changed |= verified && (contrary || direct != position.Direct());
    };
    observe(capture, sample.method, 0);
    if (sample.picture.layout) observe(picture, sample.method, sample.picture.index);
    if (sample.panel.layout) observe(panel, Method::APART, sample.panel.index);
    // This reader already knows its own verdict. Do not acknowledge a
    // different change that may have raced it on another output.
    if (changed && selection_revision.fetch_add(1, std::memory_order_acq_rel) == revision.selection) {
      ++revision.selection;
    }
  }

  void Retire(uint64_t proven) noexcept {
    if (first && proven >= first) {
      if (revision == Revision::Current() && database::Ready()) Report(true);
      first = 0;
    }
  }

  bool Select(const Sample& actual, database::Route source, uint64_t sequence) noexcept {
    const auto current = Revision::Current();
    if (revision != current) *this = {.revision = current};
    const bool available = actual.layout && actual.format && database::Ready();
    if (!available || actual.method == Method::NONE || actual.method > Method::SCENE) {
      first = 0;
      sample = {};
      // A matched program already identified the actual pre-UI image. It
      // must not promote a separate, pending discovery by association.
      return available && actual.method == Method::PROGRAM;
    }
    if (actual != sample || route != source) {
      sample = actual;
      route = source;
      first = sequence;
      capture.Select({.route = route, .field = database::Field::HUDLESS, .format = sample.format,
                      .layout = sample.layout, .method = "layer.capture"});
      if (sample.picture.layout) {
        picture.Select(Binding(sample.picture, database::Field::LAYERS, route));
      }
      if (sample.panel.layout) {
        panel.Select(Binding(sample.panel, database::Field::UI, route));
      }
      Report(false);
    }
    // A known, conflicting input still needs the comparison. An unobserved
    // field does not invalidate a separate, confirmed capture.
    if (actual.picture.layout && picture.Known()
        && picture.words != Position::Words{static_cast<uint32_t>(actual.method), actual.picture.index}) return false;
    if (actual.panel.layout && panel.Known()
        && panel.words != Position::Words{static_cast<uint32_t>(Method::APART), actual.panel.index}) return false;
    return capture.Direct() && capture.words[0] == static_cast<uint32_t>(sample.method) && !capture.words[1];
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::layer_rule
