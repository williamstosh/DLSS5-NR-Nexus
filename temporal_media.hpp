/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <vector>

#include "temporal_guides.hpp"

namespace renodx::addons::dlss5::temporal_media {

namespace guides = temporal_guides;

struct Resource {
  uintptr_t handle = 0;
  uint32_t subresource = 0;
  bool operator==(const Resource&) const = default;
  explicit operator bool() const { return handle != 0; }
};

struct Metadata {
  uint64_t source = 0;
  uint64_t epoch = 0;
  uint64_t sample = 0;
  guides::Time time;
  std::optional<int64_t> duration_100ns;
  std::optional<uint64_t> decode_timestamp_100ns;
  guides::Rect aperture;
  uint32_t rotation = 0;
  float aperture_fraction_x = 0.f;
  float aperture_fraction_y = 0.f;
  bool discontinuity = false;
  bool public_pts = false;
  uint64_t confirmed_body_token = 0;
};

// Values come from the identified video body, not the composed window. Independent
// subtitle/overlay blocks and black bars are excluded by the source's valid mask.
struct BodyEvidence {
  std::array<float, 64> luminance = {};
  uint64_t valid_mask = 0;
  int64_t observed_ns = 0;
  uint64_t sample = 0;
};

struct ClockSample {
  uintptr_t clock = 0;
  int64_t media_100ns = 0;
  int64_t system_100ns = 0;
  float rate = 1.f;
  bool rate_known = false;
  int64_t qpc_ticks = 0;
  int64_t qpc_frequency = 0;
  bool running = false;
};

struct Inspection {
  Metadata metadata;
  guides::Rect visible;
  bool body_evidence = false;
};

struct Resolution {
  guides::Frame frame;
  Metadata metadata;
  std::optional<ClockSample> clock;
  bool associated = false;
  bool repeated = false;
};

struct PresentationMoment {
  int64_t base_due_qpc = 0;
  uintptr_t clock = 0;
};

struct PresentationTiming {
  guides::Frame relative_origin;
  int64_t origin_qpc = 0;
  int64_t frequency = 0;

  PresentationMoment Map(const Resolution& media, int64_t observed_qpc, int64_t qpc_frequency) {
    const auto timestamp = media.frame.time.Seconds();
    const auto time_kind = (media.metadata.public_pts ? guides::ClockKind::MEDIA_PTS : guides::ClockKind::OBSERVED);
    if (!media.associated || media.frame.time.kind != time_kind || !timestamp || observed_qpc <= 0 || qpc_frequency <= 0) {
      *this = {};
      return {};
    }
    // The first delivery anchors a relative target to the actual owner call.
    // Observed body time stays relative even if its decoder has a clock:
    // without the body's PTS it cannot be correlated to that clock.
    if (!guides::Known(relative_origin) || !guides::SameSequence(relative_origin, media.frame)
        || frequency != qpc_frequency || media.frame.discontinuity) {
      relative_origin = media.frame;
      origin_qpc = observed_qpc;
      frequency = qpc_frequency;
    }
    auto origin_time = *relative_origin.time.Seconds();
    long double scale = static_cast<long double>(qpc_frequency);
    int64_t origin_at = origin_qpc;
    uintptr_t clock = 0;
    if (media.metadata.public_pts && media.clock && media.clock->running && media.clock->rate_known
        && std::isfinite(media.clock->rate) && media.clock->rate > 0.f
        && media.clock->qpc_ticks > 0 && media.clock->qpc_frequency == qpc_frequency) {
      origin_time = static_cast<long double>(media.clock->media_100ns) / 10'000'000.L;
      origin_at = media.clock->qpc_ticks;
      scale /= media.clock->rate;
      clock = media.clock->clock;
    }
    const long double due = static_cast<long double>(origin_at) + (*timestamp - origin_time) * scale;
    if (!std::isfinite(due) || due <= 0.L || due >= static_cast<long double>(std::numeric_limits<int64_t>::max())) return {};
    return {.base_due_qpc = static_cast<int64_t>(std::llround(due)), .clock = clock};
  }
};

// Owns source metadata only. It never owns a decoded surface or another addon's
// allocation. Resource retirement and non-video overwrites invalidate lineage.
class Registry {
 private:
  struct Source {
    uint64_t id = 0;
    uintptr_t owner = 0;
    uint64_t lifetime = 0;
    uint32_t stream = 0;
    uint64_t epoch = 1;
    uint64_t minimum_epoch = 1;
    std::optional<ClockSample> clock;
  };
  struct PresentedTimestamp {
    guides::Time time;
    std::optional<uint64_t> decode_timestamp_100ns;
  };
  struct Display {
    uint64_t source = 0;
    output_framerate::OutputIdentity output;
    uint64_t generation = 0;
    uint64_t sequence = 0;
    uint64_t last_sample = 0;
    uint64_t last_epoch = 0;
    uint64_t last_confirmed_body = 0;
    guides::Time last_confirmed_time;
    std::optional<PresentedTimestamp> last_presented_timestamp;
    std::optional<BodyEvidence> body;
  };
  struct Binding {
    Resource resource;
    Metadata metadata;
    guides::Rect visible;
    std::optional<BodyEvidence> body;
    uint64_t use = 0;
  };
  mutable std::shared_mutex mutex_;
  std::atomic_bool has_bindings_{false};
  std::vector<Source> sources_;
  std::vector<Binding> bindings_;
  std::vector<Display> displays_;
  uint64_t next_generation_ = 0;
  uint64_t next_source_ = 0;
  uint64_t next_sample_ = 0;
  uint64_t use_ = 0;

  void PublishBindings() noexcept {
    has_bindings_.store(!bindings_.empty(), std::memory_order_release);
  }

 public:
  uint64_t Open(uintptr_t owner, uint32_t stream, uint64_t lifetime = 0) {
    if (owner == 0) return 0;
    std::unique_lock lock(mutex_);
    for (const auto& source : sources_) {
      if (source.owner == owner && source.lifetime == lifetime && source.stream == stream) return source.id;
    }
    sources_.push_back({.id = ++next_source_, .owner = owner, .lifetime = lifetime, .stream = stream});
    return next_source_;
  }

  void Reset(uintptr_t owner, uint64_t lifetime = 0) {
    std::unique_lock lock(mutex_);
    for (auto& source : sources_) {
      if (source.owner != owner || source.lifetime != lifetime) continue;
      ++source.epoch;
      source.minimum_epoch = source.epoch;
      source.clock.reset();
    }
    std::erase_if(bindings_, [&](const Binding& binding) {
      return std::ranges::any_of(sources_, [&](const Source& source) {
        return source.owner == owner && source.lifetime == lifetime && source.id == binding.metadata.source;
      });
    });
    PublishBindings();
  }

  void Close(uintptr_t owner, uint64_t lifetime = 0) {
    std::unique_lock lock(mutex_);
    const auto owned = [&](uint64_t id) {
      return std::ranges::any_of(sources_, [&](const Source& source) {
        return source.owner == owner && source.lifetime == lifetime && source.id == id;
      });
    };
    std::erase_if(bindings_, [&](const Binding& binding) { return owned(binding.metadata.source); });
    std::erase_if(displays_, [&](const Display& display) { return owned(display.source); });
    std::erase_if(sources_, [&](const Source& source) { return source.owner == owner && source.lifetime == lifetime; });
    PublishBindings();
  }

  void Clear() {
    std::unique_lock lock(mutex_);
    bindings_.clear();
    sources_.clear();
    displays_.clear();
    PublishBindings();
  }

  // A cheap empty fast path for copy observation. Inspect still proves lineage.
  bool HasBindings() const noexcept { return has_bindings_.load(std::memory_order_acquire); }

  void Retire(Resource resource) {
    std::unique_lock lock(mutex_);
    std::erase_if(bindings_, [resource](const Binding& binding) { return binding.resource == resource; });
    PublishBindings();
  }

  void RetireImage(uintptr_t handle) {
    std::unique_lock lock(mutex_);
    std::erase_if(bindings_, [handle](const Binding& binding) { return binding.resource.handle == handle; });
    PublishBindings();
  }

  // The caller has a real decoded sample. A stream tick or failed read must not
  // call this entry, even if the API returned a timestamp.
  bool Decoded(uint64_t source_id, std::span<const Resource> resources, Metadata metadata, bool preserve_public_pts = false) {
    if (source_id == 0 || resources.empty()) return false;
    std::unique_lock lock(mutex_);
    auto source = std::ranges::find(sources_, source_id, &Source::id);
    if (source == sources_.end()) return false;
    if (metadata.discontinuity) {
      ++source->epoch;
      source->clock.reset();
    }
    metadata.source = source_id;
    metadata.epoch = source->epoch;
    metadata.sample = ++next_sample_;
    metadata.time.clock = static_cast<uintptr_t>(source_id);
    metadata.time.kind = (metadata.public_pts ? guides::ClockKind::MEDIA_PTS : guides::ClockKind::OBSERVED);
    for (const auto resource : resources) {
      if (!resource) continue;
      const auto existing = std::ranges::find(bindings_, resource, &Binding::resource);
      if (existing != bindings_.end()) {
        if (preserve_public_pts && existing->metadata.public_pts) continue;
        bindings_.erase(existing);
      }
      if (bindings_.size() >= 512) {
        bindings_.erase(std::ranges::min_element(bindings_, {}, &Binding::use));
      }
      bindings_.push_back({.resource = resource, .metadata = metadata, .visible = metadata.aperture, .use = ++use_});
    }
    PublishBindings();
    return true;
  }

  bool Decoded(uint64_t source_id, Resource resource, Metadata metadata, bool preserve_public_pts = false) {
    return Decoded(source_id, std::span(&resource, 1), metadata, preserve_public_pts);
  }

  // Source body evidence may supplement only a decoded/otherwise identified video
  // source. Identical application backbuffers never create a video source here.
  bool ObserveBody(Resource resource, const BodyEvidence& evidence) {
    unsigned valid = 0;
    for (uint64_t mask = evidence.valid_mask; mask != 0; mask &= mask - 1) ++valid;
    if (valid < 16) return false;
    for (size_t i = 0; i < evidence.luminance.size(); ++i) {
      if ((evidence.valid_mask & (uint64_t{1} << i)) != 0 && !std::isfinite(evidence.luminance[i])) return false;
    }
    std::unique_lock lock(mutex_);
    uint64_t sample = evidence.sample;
    if (sample == 0) {
      const auto binding = std::ranges::find(bindings_, resource, &Binding::resource);
      if (binding == bindings_.end()) return false;
      sample = binding->metadata.sample;
    }
    // The copy may already have reached a different texture by the time the
    // GPU readback is ready. Only consumers of this exact sample inherit it.
    bool published = false;
    for (auto& binding : bindings_) {
      if (binding.metadata.sample == sample && !binding.metadata.public_pts) {
        binding.body = evidence;
        published = true;
      }
    }
    return published;
  }

  // Invoke at the actual submitted copy/composition, in queue order. Covers means
  // this source supplies the destination scene body, not merely a sampled UI icon.
  bool Transfer(Resource source_resource, Resource destination, guides::Rect visible, bool covers) {
    if (!destination || source_resource == destination) return false;
    std::unique_lock lock(mutex_);
    auto source = std::ranges::find(bindings_, source_resource, &Binding::resource);
    const auto metadata = (source != bindings_.end() ? std::optional<Binding>(*source) : std::nullopt);
    std::erase_if(bindings_, [destination](const Binding& binding) { return binding.resource == destination; });
    const bool transferred = covers && metadata && visible.width != 0 && visible.height != 0;
    if (transferred) {
      if (bindings_.size() >= 512) bindings_.erase(std::ranges::min_element(bindings_, {}, &Binding::use));
      bindings_.push_back({.resource = destination, .metadata = metadata->metadata, .visible = visible, .body = metadata->body, .use = ++use_});
    }
    PublishBindings();
    return transferred;
  }

  void SetClock(uint64_t source_id, const ClockSample& sample) {
    std::unique_lock lock(mutex_);
    auto source = std::ranges::find(sources_, source_id, &Source::id);
    if (source != sources_.end()) {
      if (sample.clock != 0 && std::isfinite(sample.rate) && sample.rate > 0.f)
        source->clock = sample;
      else
        source->clock.reset();
    }
  }

  std::optional<Inspection> Inspect(Resource resource, bool any_subresource = false) const {
    std::shared_lock lock(mutex_);
    const auto binding = std::ranges::find_if(bindings_, [&](const Binding& value) {
      return value.resource == resource || (any_subresource && value.resource.handle == resource.handle);
    });
    if (binding == bindings_.end()) return std::nullopt;
    const auto source = std::ranges::find(sources_, binding->metadata.source, &Source::id);
    if (source == sources_.end() || binding->metadata.epoch < source->minimum_epoch) return std::nullopt;
    return Inspection{.metadata = binding->metadata, .visible = binding->visible, .body_evidence = binding->body.has_value()};
  }

  Resolution Resolve(Resource resource, const guides::Frame& application) {
    Resolution result{.frame = application};
    if (!guides::Known(application)) return result;
    std::unique_lock lock(mutex_);
    auto binding = std::ranges::find(bindings_, resource, &Binding::resource);
    if (binding == bindings_.end()) return result;
    auto source = std::ranges::find(sources_, binding->metadata.source, &Source::id);
    if (source == sources_.end() || (binding->metadata.epoch < source->minimum_epoch || binding->metadata.epoch > source->epoch)) return result;
    const auto& metadata = binding->metadata;
    auto display = std::ranges::find_if(displays_, [&](const Display& entry) {
      return entry.source == source->id && entry.output == application.output;
    });
    if (display == displays_.end()) {
      displays_.push_back({.source = source->id, .output = application.output});
      display = std::prev(displays_.end());
    }
    const bool new_epoch = display->last_epoch != metadata.epoch;
    if (new_epoch) {
      display->generation = ++next_generation_;
      display->sequence = 0;
      display->last_presented_timestamp.reset();
      display->last_confirmed_body = 0;
      display->last_confirmed_time = {};
      display->body.reset();
    }
    bool repeated = !new_epoch && display->last_sample == metadata.sample;
    if (!metadata.public_pts && metadata.confirmed_body_token != 0) {
      // This decoder body is already matched to the actual rendering inputs.
      // Its delivery timestamp remains observed, never a media PTS.
      if (!metadata.time.Seconds()) return result;
      repeated |= !new_epoch && (metadata.confirmed_body_token <= display->last_confirmed_body
                                 || metadata.time.ticks <= display->last_confirmed_time.ticks);
      if (!repeated) {
        display->last_confirmed_body = metadata.confirmed_body_token;
        display->last_confirmed_time = metadata.time;
      }
    } else if (!metadata.public_pts) {
      if (!binding->body) return result;
      const auto& body = *binding->body;
      if (display->body && display->last_epoch == metadata.epoch) {
        const uint64_t common = display->body->valid_mask & body.valid_mask;
        unsigned changed = 0, valid = 0;
        for (size_t i = 0; i < body.luminance.size(); ++i) {
          if ((common & (uint64_t{1} << i)) == 0) continue;
          ++valid;
          changed += std::abs(body.luminance[i] - display->body->luminance[i]) > (1.f / 255.f);
        }
        if (valid < 16) return result;
        repeated |= changed < 2 || body.observed_ns <= display->body->observed_ns;
      }
      if (!repeated) {
        display->body = body;
      }
    } else if (const auto& last = display->last_presented_timestamp) {
      // Compare only after a real decoded body reaches this output. Another
      // decoder, stream, or seek does not own this presentation timeline.
      const bool same_time_base = metadata.time.numerator == last->time.numerator
                                  && metadata.time.denominator == last->time.denominator;
      bool earlier = same_time_base && metadata.time.ticks < last->time.ticks;
      if (!same_time_base) {
        const auto current_time = metadata.time.Seconds();
        const auto previous_time = last->time.Seconds();
        earlier = current_time && previous_time && *current_time < *previous_time;
      }
      if (same_time_base && metadata.time.ticks == last->time.ticks) {
        const bool different_decode = metadata.decode_timestamp_100ns && last->decode_timestamp_100ns
                                      && metadata.decode_timestamp_100ns != last->decode_timestamp_100ns;
        // A new sample wrapper/surface does not advance the same slot. DTS,
        // when both deliveries provide it, only distinguishes coded pictures.
        repeated |= !different_decode;
      } else if (earlier) {
        display->generation = ++next_generation_;
        display->sequence = 0;
        binding->metadata.discontinuity = true;
        source->clock.reset();
      }
    }
    if (!repeated) ++display->sequence;
    if (display->sequence == 0) return result;
    result.frame.source = {.kind = guides::frame_policy::SourceKind::TAGGED_RESOURCE,
                           .source = static_cast<uintptr_t>(source->id),
                           .generation = display->generation,
                           .sequence = display->sequence,
                           .output_epoch = application.source.output_epoch};
    result.frame.time = metadata.time;
    if (!metadata.public_pts) {
      if (metadata.confirmed_body_token != 0) {
        result.frame.time = display->last_confirmed_time;
      } else {
        result.frame.time = {.ticks = display->body->observed_ns, .clock = static_cast<uintptr_t>(source->id)};
      }
    }
    result.frame.region = binding->visible;
    result.frame.content = guides::Content::MEDIA;
    result.frame.discontinuity = !repeated && (metadata.discontinuity || new_epoch);
    result.metadata = binding->metadata;
    result.clock = source->clock;
    result.associated = true;
    result.repeated = repeated;
    display->last_sample = metadata.sample;
    display->last_epoch = metadata.epoch;
    if (!metadata.public_pts) {
      display->last_presented_timestamp.reset();
    } else if (!repeated || !display->last_presented_timestamp) {
      display->last_presented_timestamp = PresentedTimestamp{
          .time = metadata.time, .decode_timestamp_100ns = metadata.decode_timestamp_100ns};
    } else if (metadata.decode_timestamp_100ns) {
      display->last_presented_timestamp->decode_timestamp_100ns = metadata.decode_timestamp_100ns;
    }
    binding->use = ++use_;
    return result;
  }
};

static Registry registry;

}  // namespace renodx::addons::dlss5::temporal_media
