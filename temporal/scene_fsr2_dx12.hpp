/* Copyright (c) 2026 Michael Robles. SPDX-License-Identifier: MIT
 * Adapted from MFG-Unlocker #267, source/native/scene_feed/live_d3d12.cpp
 * (BuiltUpscaler, OnBuiltUpscaler and ReadBuiltConstants). */
#pragma once

#include <d3d12.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <utility>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <type_traits>

#include "scene_rule.hpp"
#include "scene_motion_encoding.hpp"
#include "scene_program_dx12.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/capture_order.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::fsr2_dx12 {

namespace policy = ::scene_feed::live_policy;

// Same CPU-written heap contract as the D3D12 Census. GPU_UPLOAD's
// ABI value is 5, including builds against SDKs without the enumerator.
inline constexpr bool CpuUploadHeap(D3D12_HEAP_TYPE type) noexcept {
  constexpr auto GPU_UPLOAD = static_cast<D3D12_HEAP_TYPE>(5);
  return type == D3D12_HEAP_TYPE_UPLOAD || type == GPU_UPLOAD;
}

inline size_t ReadCpuUpload(ID3D12Resource* buffer, uint64_t offset, uint64_t bytes, std::span<float> values,
                            uintptr_t* reading = nullptr) {
  bytes = (std::min<uint64_t>)(bytes, values.size_bytes());
  if (!buffer || !bytes || offset > SIZE_MAX - bytes) return 0;
  const D3D12_RANGE range{static_cast<SIZE_T>(offset), static_cast<SIZE_T>(offset + bytes)}, written{};
  const auto previous = reading ? std::exchange(*reading, reinterpret_cast<uintptr_t>(buffer)) : 0;
  void* mapped = nullptr;
  const bool success = SUCCEEDED(buffer->Map(0, &range, &mapped));
  if (success) {
    if (mapped) std::memcpy(values.data(), static_cast<const std::byte*>(mapped) + range.Begin, static_cast<size_t>(bytes));
    buffer->Unmap(0, &written);
  }
  if (reading) *reading = previous;
  return success && mapped ? static_cast<size_t>(bytes / sizeof(float)) : 0;
}

struct Binding {
  ID3D12Resource* resource = nullptr;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool whole = true, simultaneous = false;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  bool depth_target = false;
  uint64_t allocation = 0;
};

struct Pass {
  std::span<const Binding> reads, writes;
  uint32_t groups_x = 0, groups_y = 0, groups_z = 1;
  ::scene_feed::shader_threads::Group threads{};
  bool unknown_writes = false;
  const shader_dx12::Targets* targets = nullptr;
  bool pixel = false;

  const Binding* Producer(uint32_t index) const noexcept {
    if (pixel || index >= writes.size()) return nullptr;
    const auto& image = writes[index];
    return image.resource && image.whole && !image.simultaneous ? &image : nullptr;
  }

  // The intermediate colour/history edge is narrower than the whole
  // UAV table. Keep it separate from the pass's actual display output.
  const Binding* TsrIntermediate() const noexcept {
    if (!targets || !targets->program || !targets->program->pass.starts_with("tsr-")) return nullptr;
    const auto* image = Producer(targets->next_history);
    if (!image) image = Producer(targets->next_color);
    return image && policy::PictureFormat(image->format) ? image : nullptr;
  }

  const Binding* ReadsProduced(const Binding& prior, DXGI_FORMAT view) const noexcept {
    if (!prior.resource) return nullptr;
    for (const auto& image : reads) {
      if (image.resource == prior.resource && image.whole && !image.simultaneous && image.format == view
          && image.width == prior.width && image.height == prior.height
          && (!prior.allocation || !image.allocation || image.allocation == prior.allocation)) return &image;
    }
    return nullptr;
  }
};

struct Constants : policy::Fsr2Constants {
  std::optional<bool> inverted;
  float pre_exposure = 1.f;
  std::optional<std::array<float, 2>> jitter_cancellation;
  std::optional<uint32_t> frame_index;
  bool jittered_motion = false;
};

struct ConstantLocation {
  bool standard = false;
  uint32_t jitter = 0, scale = 0;
  bool operator==(const ConstantLocation&) const = default;

  bool Fits(size_t count) const noexcept {
    return scale >= 2 && scale <= 124 && jitter <= scale - 2 && scale + 4 <= count;
  }
};

inline bool HasDisplaySize(std::span<const float> values, const Binding& output, size_t i) noexcept {
  return values.size() >= i + 2 && std::bit_cast<uint32_t>(values[i]) == output.width
      && std::bit_cast<uint32_t>(values[i + 1]) == output.height;
}

// FSR2 packs the motion scale and render-to-display ratios together. Some
// engines keep 2.0's size and jitter fields but align that group at c6.
// In that case a clip-space jitter followed by two incidental ratio values
// can otherwise win the generic search ahead of the real motion scale.
inline Constants Decode(std::span<const float> values, const Binding& color, const Binding& output,
                        ConstantLocation* location = nullptr) noexcept {
  // A custom layout has no SDK frame counter. Pass just its two live
  // groups to the original reader so jitter and ratios still have to fit.
  const auto custom = [&](uint32_t jitter, uint32_t scale) {
    const float fields[]{values[jitter], values[jitter + 1], values[scale], values[scale + 1],
                         values[scale + 2], values[scale + 3]};
    return policy::ReadFsr2(fields, 6, color.width, color.height, output.width, output.height);
  };
  if (location && location->Fits(values.size()) && !HasDisplaySize(values, output, 2) && !HasDisplaySize(values, output, 4)) {
    const auto current = custom(location->jitter, location->scale);
    if (current.found) return Constants{current};
  }
  auto numbers = policy::ReadFsr2(values.data(), static_cast<uint32_t>(values.size()),
                                 color.width, color.height, output.width, output.height);
  bool aligned = false;
  if (!numbers.layout && values.size() >= 28 && HasDisplaySize(values, output, 2)) {
    std::array<float, 26> legacy{};
    std::copy_n(values.begin(), 12, legacy.begin());
    std::copy_n(values.begin() + 24, 4, legacy.begin() + 22);
    const auto packed = policy::ReadFsr2(legacy.data(), static_cast<uint32_t>(legacy.size()),
                                         color.width, color.height, output.width, output.height);
    if (packed.layout == 20) {
      numbers = packed;
      aligned = true;
    }
  }
  if (location) {
    *location = {.standard = numbers.layout == 20 || numbers.layout == 21};
    if (numbers.found && !numbers.layout) {
      // The upstream finder returns the values. Recover only their
      // positions on discovery, in the same order as its custom search.
      const auto end = (std::min)(values.size(), size_t{128});
      uint32_t j = 0;
      while (j + 2 <= end && (values[j] != numbers.jitterX || values[j + 1] != numbers.jitterY)) ++j;
      for (uint32_t s = j + 2; s + 4 <= end; ++s) {
        if (values[s] == numbers.scaleX && values[s + 1] == numbers.scaleY && custom(j, s).found) {
          location->jitter = j;
          location->scale = s;
          break;
        }
      }
    }
  }
  Constants out{numbers};
  if (!numbers.layout) return out;

  // FidelityFX FSR2 2.0/2.1 cbFSR2. A view-space depth conversion is
  // authoritative even when the shader reads a copy of the original DSV.
  const bool modern = numbers.layout == 21;
  out.frame_index = std::bit_cast<uint32_t>(values[modern ? 11 : 7]);
  const auto projection = values.subspan(aligned ? 16 : 12, 4);
  const float a = projection[0], b = projection[1], c = projection[2];
  if (std::isfinite(a) && std::isfinite(b)) {
    if (modern) {
      if (a <= 0.f && b > 0.f) out.inverted = true;
      if (a >= 1.f && b < 0.f) out.inverted = false;
    } else if (b < 0.f && std::isfinite(c)) {
      if (a >= 0.f && c > 0.f) out.inverted = true;
      if (a <= -1.f && c < 0.f) out.inverted = false;
    }
  }
  if (aligned) return out;  // This variant does not imply the standard exposure and cancellation offsets.
  const size_t exposure = modern ? 24 : 26;
  if (values.size() > exposure && std::isfinite(values[exposure]) && values[exposure] > 0.f)
    out.pre_exposure = values[exposure];
  const size_t cancel = modern ? 22 : 28;
  if (values.size() > cancel + 1) {
    const float x = values[cancel], y = values[cancel + 1];
    if (std::isfinite(x) && std::isfinite(y)) {
      // FSR's shader scales the stored vectors to UV and then subtracts
      // these UV offsets. Zero is also a valid observed cancellation.
      out.jitter_cancellation = std::array{x, y};
      out.jittered_motion = x != 0.f || y != 0.f;
    }
  }
  return out;
}

struct Match {
  Binding color, depth, motion, accumulated, output;
  Constants numbers;
  std::optional<bool> reversed;
  // A temporal shader locates source textures but need not describe either
  // motion units or raster jitter. FSR2 has both in its decoded constants.
  bool temporal = false, phase = false, reset = false, guides_only = false;
  uint32_t x = 0, y = 0;
  uint64_t layout = 0;
  MotionEncoding motion_encoding;
  // Bridge pairs the actual displayed source frames, which can be nonadjacent.
  std::optional<std::array<double, 16>> world_to_clip;
};

inline constexpr uint32_t BUILT_LOOKS = 4;

// Keep the location, not the contents. The accumulation and sharpening
// passes can bind different constants and each keeps its own decoding.
class ConstantSites {
  struct Site {
    uint64_t layout = 0;
    uint32_t source = UINT32_MAX;
    ConstantLocation location;
    bool reported = false;
  };
  std::shared_mutex mutex_;
  std::array<Site, BUILT_LOOKS + 1> sites_{};
  size_t next_ = 0;

  Site Select(uint64_t shader, size_t count, auto location, database::Key& key) {
    auto layout = database::Layout({shader, count});
    for (size_t i = 0; i < count; ++i) {
      layout = database::Layout({layout, location(i)});
    }
    key = {.api = database::Api::DX12, .field = database::Field::SR,
           .layout = layout, .method = "sr.fsr2.constants"};
    Site current;
    {
      const std::shared_lock lock(mutex_);
      for (const auto& site : sites_) {
        if (site.layout == layout) {
          current = site;
          break;
        }
      }
    }
    if (!current.layout) {
      const auto hint = database::Lookup(key);
      current.layout = layout;
      if (hint.Known() && (hint.recipe.count == 1 || hint.recipe.count == 3) && std::string_view("cbv") == hint.recipe.value
          && hint.recipe.words[0] < count) {
        current.source = hint.recipe.words[0];
        if (hint.recipe.count == 3) {
          current.location = {.jitter = hint.recipe.words[1], .scale = hint.recipe.words[2]};
        } else {
          current.location.standard = hint.Direct();
        }
        current.reported = hint.Direct();
      }
      const std::unique_lock lock(mutex_);
      sites_[next_] = current;
      next_ = (next_ + 1) % sites_.size();
    }
    return current;
  }

 public:
  void Read(uint64_t shader, size_t count, auto location, auto read, uint32_t preferred = UINT32_MAX) {
    database::Key key;
    Site current;
    ConstantLocation decoded;
    const bool have_database = shader && database::Ready();
    // A preferred or sole upload with an SDK header needs no search.
    // Retain normal discovery for custom offsets and unavailable uploads.
    const auto probe = [&](size_t i) {
      return read(i, [&](bool sdk_header) -> ConstantLocation* {
        if (!have_database || (count == 1 && sdk_header) || (preferred == i && sdk_header)) return nullptr;
        if (!current.layout) current = Select(shader, count, location, key);
        decoded = (i == current.source ? current.location : ConstantLocation{});
        return &decoded;
      });
    };
    // A missing upload is common on a scene change. Try the remaining
    // current bindings and never treat absence alone as a contradiction.
    size_t found = preferred;
    if (found >= count || !probe(found)) {
      if (have_database && count > 1 && !current.layout) current = Select(shader, count, location, key);
      found = current.source;
      if (found >= count || found == preferred || !probe(found)) {
        for (found = 0; found < count; ++found) {
          if (found != current.source && found != preferred && probe(found)) break;
        }
      }
    }
    if (!current.layout || found == count || (found == current.source && current.reported && decoded == current.location)) return;
    database::Recipe recipe{.words = {static_cast<uint32_t>(found), decoded.jitter, decoded.scale},
                            .count = decoded.scale ? 3u : 1u};
    recipe.Set("cbv");
    database::Record(key, recipe, decoded.standard ? database::Evidence::PROVEN : database::Evidence::LOCATED);
    const std::unique_lock lock(mutex_);
    for (auto& site : sites_) {
      if (site.layout == current.layout) {
        site.source = static_cast<uint32_t>(found);
        site.reported = true;
        site.location = decoded;
      }
    }
  }
};

// A standard FSR counter belongs to the temporal pass. A custom layout
// may have only an associated application-output sequence, or no clock yet.
struct History {
  uint64_t generation = 0, output = 0;
  std::optional<uint64_t> last;

  bool Advance(uint64_t current, const Constants& values, uint64_t owner = 0, uint64_t sequence = 0) noexcept {
    std::optional<uint64_t> next = values.frame_index;
    if (next) owner = 0;
    else if (owner) next = sequence;
    const bool reset = generation != current || values.frame_index == 0u
        || (last && next && (output != owner || *last + 1 != *next));
    generation = current;
    output = owner;
    last = next;
    return reset;
  }
};

// One per recording. Identities are borrowed, constant buffers are consumed
// synchronously. The caller owns GPU work, state restoration and the decision
// to suppress the original dispatch only after a successful replacement.
class BuiltUpscaler {
  Match pending;
  Binding translated_motion, translated_depth;
  uint64_t recording = 0;
  uint32_t looks = 0;
  bool located_inputs = false;

  void Invalidate(auto&& overwritten) noexcept {
    for (auto* prior : {&translated_motion, &translated_depth}) {
      if (prior->resource && overwritten(prior->resource)) *prior = {};
    }
    for (auto* field : {&pending.accumulated, &pending.color, &pending.depth, &pending.motion}) {
      if (!field->resource || !overwritten(field->resource)) continue;
      if (!pending.accumulated.resource || field == &pending.accumulated) {
        Reset();
        return;
      }
      // RCAS reads the accumulation. Once it exists, losing an earlier
      // input invalidates only that image. Keep its extent for late constants.
      field->resource = nullptr;
    }
  }

 public:
  bool Active() const noexcept {
    return located_inputs || pending.color.resource || pending.accumulated.resource
        || translated_motion.resource || translated_depth.resource;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  const Match& Observed() const noexcept { return pending; }
#endif

  void Reset() noexcept { *this = {}; }

  void Write(ID3D12Resource* resource) noexcept {
    if (resource && Active()) Invalidate([resource](ID3D12Resource* held) { return held == resource; });
  }

  void Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES after) noexcept {
    if (!resource || !Active()) return;
    for (auto* held : {&pending.color, &pending.depth, &pending.motion, &pending.accumulated}) {
      if (held->resource == resource) {
        held->state = after;
      }
    }
  }

  void Alias(ID3D12Resource* before, ID3D12Resource* after, auto&& placement_of,
             ID3D12Resource** output = nullptr) noexcept {
    if (before == after) return;
    if (output && *output == before) *output = nullptr;
    Write(before);
    if (!after || (!Active() && (!output || !*output))) return;
    // A wildcard on the outgoing side can still name an incoming allocation
    // that demonstrably overlaps a captured input.
    const auto taken = placement_of(after);
    if (!taken.Known() || taken.own) return;
    const auto overlaps = [&](ID3D12Resource* held) {
      if (!held || held == after) return false;
      const auto place = placement_of(held);
      return place.Known() && !::scene_feed::order::Apart(place, taken);
    };
    if (output && overlaps(*output)) *output = nullptr;
    Invalidate(overlaps);
  }

  std::optional<Match> Dispatch(uint64_t serial, const Pass& pass, auto&& read_constants) noexcept {
    if (Active()) {
      if (recording != serial) {
        Reset();
      }
      for (const auto& write : pass.writes) {
        Write(write.resource);
      }
    }
    if (pass.groups_z != 1) return std::nullopt;

    // A game's own exposure pass can precede FSR's luminance pyramid.
    // Keep the last single picture until the depth/vector pass binds its inputs.
    using database::Field;
    if (pass.targets && pass.targets->program) {
      const auto& stage = pass.targets->program->pass;
      if (stage == "velocity-conversion" || stage == "fsr2-motion" || stage == "fsr2-depth") {
        // The game has not executed the dispatch yet. Hold only the
        // location until a later SRV read identifies the actual input.
        const bool motion = stage != "fsr2-depth";
        const auto* write = pass.Producer(motion ? pass.targets->next_motion : pass.targets->next_depth);
        auto& prior = motion ? translated_motion : translated_depth;
        prior = write ? *write : Binding{};
        if (write) {
          recording = serial;
          return {};
        }
      }
    }
    const auto* targets = (pass.targets && pass.targets->program && pass.targets->program->pass.starts_with("fsr2")
                               ? pass.targets : nullptr);
    const auto directed = [&](Field field, uint32_t slot) -> const Binding* {
      if (slot >= pass.reads.size() || !targets->program->Get(field).Direct()) return nullptr;
      const auto& read = pass.reads[slot];
      return (read.resource && read.whole && !read.simultaneous ? &read : nullptr);
    };
    const std::string_view phase = targets ? std::string_view(targets->program->pass) : std::string_view{};
    const bool reconstruct = phase == "fsr2-reconstruct";
    const bool seek_inputs = !located_inputs && !pending.accumulated.resource;
    if ((seek_inputs && (phase == "fsr2-luminance" || phase == "fsr2-color"))
        || (phase == "fsr2-prepare" && !pending.accumulated.resource)) {
      const auto* picture = directed(Field::COLOR, targets->color);
      if (picture && policy::PictureFormat(picture->format)) {
        // Some games prepare the jittered picture after reconstruction.
        for (auto* input : {&pending.depth, &pending.motion}) {
          const bool fits = input == &pending.motion ? input->width == picture->width && input->height == picture->height
                                                     : input->width >= picture->width && input->height >= picture->height;
          if (input->resource == picture->resource || !fits) {
            *input = {};
          }
        }
        located_inputs = pending.depth.resource || pending.motion.resource;
        pending.color = *picture;
        recording = serial;
        return {};
      }
    }
    if (seek_inputs && std::any_of(pass.writes.begin(), pass.writes.end(), [](const Binding& write) {
          return write.resource && write.width == 1 && write.height == 1;
        })) {
      const Binding* picture = nullptr;
      for (const auto& read : pass.reads) {
        if (!read.resource || !read.whole || read.simultaneous || read.width < 320 || read.height < 180
            || !policy::PictureFormat(read.format)) continue;
        if (picture && picture->resource != read.resource) {
          picture = nullptr;
          break;
        }
        picture = &read;
      }
      if (picture) {
        pending.color = *picture;
        recording = serial;
        return std::nullopt;
      }
    }
    if (!pending.color.resource && !pending.accumulated.resource && !reconstruct) return std::nullopt;
    const auto& color = pending.color;
    if (seek_inputs) {
      const Binding* motion = nullptr;
      const Binding* depth = nullptr;
      const Binding* rejected = nullptr;
      if (targets) {
        const auto fits = [&](const Binding* image, bool plane) {
          return image && image->resource != color.resource
              && (!color.resource || (plane ? image->width >= color.width && image->height >= color.height
                                             : image->width == color.width && image->height == color.height));
        };
        const auto* vectors = directed(Field::MOTION, targets->motion);
        if (fits(vectors, false)) {
          const auto encoding = ParseMotionEncoding(targets->program->Get(Field::MOTION).value, true);
          if (encoding.Supported(vectors->format) && !encoding.yz && !encoding.ObjectVelocity()
              && !encoding.CurrentJitter()) motion = vectors;
          else rejected = vectors;
        } else if (reconstruct) {
          const auto* translated = pass.ReadsProduced(translated_motion, DXGI_FORMAT_R16G16_FLOAT);
          if (fits(translated, false)) motion = translated;
        }
        const auto* plane = directed(Field::DEPTH, targets->depth);
        if (!plane && reconstruct) plane = pass.ReadsProduced(translated_depth, DXGI_FORMAT_R32_FLOAT);
        // FSR can read the render-sized upper-left region of an engine's
        // full-size DSV. The SDK constants supply its actual view extent.
        if (fits(plane, true) && plane != vectors && plane != motion) depth = plane;
      }
      const bool fixed_motion = motion != nullptr, fixed_depth = depth != nullptr;
      const Binding* packed = nullptr;
      bool ambiguous_packed = false, ambiguous_motion = false, ambiguous_depth = false;
      for (const auto& read : pass.reads) {
        if (!color.resource || (fixed_motion && fixed_depth)) break;
        if (!read.resource || !read.whole || read.simultaneous || read.resource == color.resource
            || (rejected && read.resource == rejected->resource) || (fixed_depth && read.resource == depth->resource)
            || (fixed_motion && read.resource == motion->resource)
            || read.width != color.width || read.height != color.height) continue;
        switch (read.format) {
          case DXGI_FORMAT_R16G16_FLOAT:
          case DXGI_FORMAT_R32G32_FLOAT:
          case DXGI_FORMAT_R16G16_SNORM:
            if (fixed_motion) continue;
            if (motion && motion->resource != read.resource) ambiguous_motion = true;
            motion = &read;
            break;
          case DXGI_FORMAT_R16G16B16A16_SNORM:
            // Nexus also accepts #266's signed XY in a four-channel view.
            // It cannot displace an unambiguous two-channel FSR input.
            if (packed && packed->resource != read.resource) {
              ambiguous_packed = true;
            }
            packed = &read;
            break;
          case DXGI_FORMAT_R32_FLOAT:
          case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
          case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
          case DXGI_FORMAT_R16_UNORM:
            if (fixed_depth) continue;
            if (depth && depth->resource != read.resource) ambiguous_depth = true;
            depth = &read;
            break;
          default:
            break;
        }
      }
      if (!motion && !ambiguous_packed) {
        motion = packed;
      }
      if (ambiguous_motion) motion = nullptr;
      if (ambiguous_depth) depth = nullptr;
      if ((motion && depth) || ((fixed_depth || fixed_motion) && reconstruct)) {
        if (motion) pending.motion = *motion;
        if (depth) pending.depth = *depth;
        located_inputs = true;
        recording = serial;
        translated_motion = translated_depth = {};
      }
      return std::nullopt;
    }

    const bool reads_accumulated = pending.accumulated.resource
        && std::any_of(pass.reads.begin(), pass.reads.end(), [&](const Binding& read) {
             return read.resource == pending.accumulated.resource;
           });
    if (!pending.accumulated.resource) {
      const bool described = targets && targets->output < pass.writes.size()
          && targets->program->Get(Field::PASS).Direct() && targets->program->pass == "fsr2-accumulate";
      if (!described && pass.reads.size() < 4) return std::nullopt;
      const auto outputs = (described ? pass.writes.subspan(targets->output, 1) : pass.writes);
      for (const auto& write : outputs) {
        const float x = static_cast<float>(write.width) / static_cast<float>(color.width);
        const float y = static_cast<float>(write.height) / static_cast<float>(color.height);
        if (!write.resource || (!described && (x < 1.1f || x > 3.2f || std::fabs(x - y) > 0.03f * x))
            || !policy::PictureFormat(write.format)
            || !policy::CoversImage(pass.groups_x, pass.groups_y, write.width, write.height, pass.threads)) continue;
        if (described && write.whole) {
          pending.accumulated = write;
          break;
        }
        bool history = false, scene = false;
        for (const auto& read : pass.reads) {
          if (!read.resource) continue;
          history |= read.width == write.width && read.height == write.height;
          scene |= read.width == color.width && read.height == color.height;
        }
        if (!history || !scene) continue;
        pending.accumulated = write;
        break;
      }
      if (!pending.accumulated.resource) return std::nullopt;
    }

    const auto read_numbers = [&]() {
      Constants numbers;
      read_constants([&]<typename Locate = std::nullptr_t>(std::span<const float> values, Locate locate = nullptr) {
        if (!numbers.found) {
          ConstantLocation* location = nullptr;
          if constexpr (!std::is_null_pointer_v<Locate>) {
            location = locate(HasDisplaySize(values, pending.accumulated, 2) || HasDisplaySize(values, pending.accumulated, 4));
          }
          numbers = Decode(values, color, pending.accumulated, location);
        }
        return numbers.found;
      });
      return numbers;
    };
    // The sharpening pass may only bind its own constants. Preserve the first
    // valid FSR constants from accumulation or the few intervening passes.
    if (!reads_accumulated) {
      if (!pending.numbers.found && looks < BUILT_LOOKS) {
        ++looks;
        pending.numbers = read_numbers();
      }
      // Some integrations present the accumulate output without RCAS.
      // Keep the application's auxiliary writes and its own history intact.
      if (targets && targets->program->pass == "fsr2-accumulate" && targets->output < pass.writes.size()
          && targets->program->Get(Field::PASS).Direct() && targets->program->Get(Field::SR).Direct()
          && targets->fsr != UINT32_MAX
          && pending.accumulated.resource == pass.writes[targets->output].resource && pending.numbers.layout) {
        Match made = pending;
        made.output = made.accumulated;
        made.reversed = made.numbers.inverted;
        made.guides_only = true;
        Reset();
        return made;
      }
      return std::nullopt;
    }

    const auto& image = pending.accumulated;
    if (pass.writes.size() != 1 || pass.unknown_writes || !pass.writes[0].resource || !pass.writes[0].whole
        || pass.writes[0].resource == image.resource || pass.writes[0].width != image.width
        || pass.writes[0].height != image.height || pass.groups_x != (image.width + 15) / 16
        || pass.groups_y != (image.height + 15) / 16) {
      Reset();
      return std::nullopt;
    }
    Match made = pending;
    made.output = pass.writes[0];
    const auto numbers = read_numbers();
    Reset();
    if (numbers.found) {
      made.numbers = numbers;
    }
    if (!made.numbers.found) return std::nullopt;
    made.reversed = made.numbers.inverted;
    return made;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::fsr2_dx12
