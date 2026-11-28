/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

struct ID3D11Texture2D;

namespace renodx::addons::dlss5::temporal_media::mf::source_authority {

// All native object fields are checked identity values; none are dereferenced here.
struct NativeSurface {
  uintptr_t texture = 0;
  uintptr_t device = 0;
  uint32_t subresource = 0;
  bool operator==(const NativeSurface&) const = default;
  explicit operator bool() const { return texture != 0 && device != 0; }
};

struct Sample {
  uintptr_t identity = 0;
  NativeSurface surface;
  int64_t pts_100ns = 0;
  bool operator==(const Sample&) const = default;
  explicit operator bool() const { return identity && static_cast<bool>(surface); }
};

struct DecoderBinding {
  uintptr_t session = 0;
  uint64_t session_serial = 0;
  uint64_t topology_id = 0;
  uint64_t decoder_node = 0;
  uintptr_t transform = 0;
  uint32_t output_stream = 0;
  uint64_t sink_node = 0;
  uintptr_t sink = 0;
  uint32_t sink_stream = 0;
  bool operator==(const DecoderBinding&) const = default;
  explicit operator bool() const { return session && session_serial && topology_id && decoder_node && transform && sink_node && sink; }
};

struct SourceToken {
  uint64_t engine_lifetime = 0;
  uint64_t source_epoch = 0;
  uint64_t decoded_sequence = 0;
  int64_t pts_100ns = 0;
  bool operator==(const SourceToken&) const = default;
  explicit operator bool() const { return engine_lifetime && source_epoch && decoded_sequence; }
};

struct SourceAperture {
  int32_t x_16_16 = 0, y_16_16 = 0;
  uint32_t width = 0, height = 0;
  bool operator==(const SourceAperture&) const = default;
};

struct SourceColor {
  std::optional<uint32_t> primaries, matrix, transfer, range;
  bool operator==(const SourceColor&) const = default;
};

struct PixelAspect {
  uint32_t numerator = 0, denominator = 0;
  bool operator==(const PixelAspect&) const = default;
};

struct SourceInterpretation {
  uint32_t dxgi_format = 0;
  uint32_t storage_width = 0, storage_height = 0;
  uint32_t coded_width = 0, coded_height = 0;
  std::optional<SourceAperture> aperture;
  std::optional<uint32_t> rotation_degrees, primaries, matrix, transfer, range, chroma_siting;
  std::optional<PixelAspect> pixel_aspect;
  bool progressive = false;

  bool HasExplicitColor() const { return primaries && matrix && transfer && range; }
  bool operator==(const SourceInterpretation&) const = default;
};

struct SourceCrop {
  float left = 0.f, top = 0.f, right = 1.f, bottom = 1.f;
};

struct DisplayRect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};

struct RgbTargetDesc {
  uint32_t dxgi_format = 0, width = 0, height = 0, mip_levels = 0, array_size = 0, subresource = 0;
};

struct VideoConversion {
  uintptr_t processor = 0;
  uint32_t input_space = UINT32_MAX, output_space = UINT32_MAX;
  bool operator==(const VideoConversion&) const = default;
};

struct VideoConversionObservation {
  NativeSurface input, output;
  VideoConversion format;
};

struct ConfirmedGeometry {
  SourceCrop source_crop;
  DisplayRect visible;
  RgbTargetDesc rgb;
  SourceColor rgb_color;
  std::optional<VideoConversion> conversion;
};

struct EarlySourceView {
  SourceToken token;
  ID3D11Texture2D* texture = nullptr;
  uint32_t subresource = 0;
  SourceInterpretation interpretation;
};


// Called outside the observer lock, after the real decoder succeeds, while the
// MF output buffer still owns this source texture. Copy/queue only if demanded.
using EarlySource = void (*)(const EarlySourceView&) noexcept;

struct TransferObservation {
  uint64_t engine_lifetime = 0;
  uint64_t source_epoch = 0;
  uint64_t tick_revision = 0;
  uintptr_t converter = 0;
  std::optional<Sample> input;
  std::optional<Sample> output;
  std::optional<SourceInterpretation> input_interpretation;
  std::optional<VideoConversionObservation> video_conversion;
  bool saw_video_blt = false;
  bool ambiguous = false;

  void ObserveInput(uintptr_t mft, const std::optional<Sample>& observed,
                    const std::optional<SourceInterpretation>& interpretation) {
    if (ambiguous || !mft || converter || !observed || !*observed) {
      ambiguous = true;
      return;
    }
    converter = mft;
    input = observed;
    input_interpretation = interpretation;
  }

  void ObserveOutput(uintptr_t mft, const std::optional<Sample>& observed) {
    if (ambiguous || converter != mft || !input || output || !observed || !*observed) {
      ambiguous = true;
      return;
    }
    output = observed;
  }
};

struct DecoderCall {
  uint64_t engine_lifetime = 0;
  uint64_t source_epoch = 0;
  DecoderBinding binding;
};

struct ConfirmedSource {
  SourceToken token;
  SourceInterpretation interpretation;
  std::optional<VideoConversion> conversion;
};

// Protected by the existing Media Foundation state lock. The Engine owns one
// of these per lifetime. Early tokens never create or extend Registry lineage.
class Authority {
 public:
  void Bind(const DecoderBinding& active) {
    if (!active || binding_ == active) return;
    Invalidate();
    binding_ = active;
  }

  void Invalidate(bool graph_changed = false) {
    ++epoch_;
    outputs_ = {};
    next_slot_ = 0;
    if (graph_changed) binding_ = {};
  }

  const DecoderBinding& Binding() const { return binding_; }
  uint64_t Epoch() const { return epoch_; }

  std::optional<SourceToken> Retain(const DecoderCall& producer, const Sample& sample,
                                    const SourceInterpretation& interpretation) {
    if (producer.engine_lifetime == 0 || producer.source_epoch != epoch_
        || !producer.binding || producer.binding != binding_ || !sample) return std::nullopt;
    for (auto& pending : outputs_) {
      if (!pending.token || pending.sample != sample) continue;
      // The same identity/PTS/surface was produced twice; no pointer/PTS guess
      // can safely distinguish it. An already published candidate becomes unusable.
      pending.usable = false;
      return std::nullopt;
    }
    const SourceToken token{.engine_lifetime = producer.engine_lifetime, .source_epoch = epoch_,
                           .decoded_sequence = ++sequence_, .pts_100ns = sample.pts_100ns};
    outputs_[next_slot_] = {.sample = sample, .token = token, .interpretation = interpretation, .usable = true};
    next_slot_ = (next_slot_ + 1) % outputs_.size();
    return token;
  }

  std::optional<ConfirmedSource> Confirm(uint64_t engine_lifetime, uint64_t current_tick_revision,
                                   const std::optional<int64_t>& public_tick, const NativeSurface& original_target,
                                   const TransferObservation& trace) {
    if (!binding_ || !original_target || trace.ambiguous || !trace.converter
        || trace.engine_lifetime != engine_lifetime || trace.source_epoch != epoch_
        || trace.tick_revision != current_tick_revision || !trace.input || !trace.output || !public_tick
        || trace.input->pts_100ns != *public_tick || trace.output->pts_100ns != *public_tick
        || trace.output->surface != original_target || trace.input->surface.device != original_target.device) {
      return std::nullopt;
    }
    for (auto& pending : outputs_) {
      if (pending.usable && pending.token.engine_lifetime == engine_lifetime && pending.sample == *trace.input) {
        pending.usable = false;
        if (!trace.input_interpretation || !pending.interpretation.HasExplicitColor()
            || pending.interpretation != *trace.input_interpretation) return std::nullopt;
        const auto& video = trace.video_conversion;
        return ConfirmedSource{.token = pending.token, .interpretation = pending.interpretation,
            .conversion = (video && video->input == trace.input->surface && video->output == original_target
                               ? std::optional{video->format} : std::nullopt)};
      }
    }
    return std::nullopt;
  }

 private:
  struct DecodedSample {
    Sample sample;
    SourceToken token;
    SourceInterpretation interpretation;
    bool usable = false;
  };
  DecoderBinding binding_;
  std::array<DecodedSample, 8> outputs_;
  uint64_t epoch_ = 1;
  uint64_t sequence_ = 0;
  std::size_t next_slot_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_media::mf::source_authority
