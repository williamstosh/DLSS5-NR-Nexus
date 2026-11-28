/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <mfobjects.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

#include "media_early_dx11.hpp"
#include "media_mf_source.hpp"

namespace renodx::addons::dlss5::temporal_media::early_dx11 {
namespace source_authority = mf::source_authority;
namespace backend = temporal_backend;
using Context = backend::client::Dx12Context;

struct DisplaySource {
  source_authority::SourceToken source;
  source_authority::SourceInterpretation interpretation;
  ColorPlan color;
  source_authority::VideoConversion conversion;
  backend::MediaImageDx12 target;
  ClockSample clock;
  int64_t period_qpc = 0;
  uint64_t registry_source = 0;
  uint64_t registry_epoch = 0;
  output_framerate::OutputIdentity output;
};

struct Route {
  DisplaySource display;
  std::weak_ptr<Context> context;
  std::unique_ptr<SourceColor> color;
  uint64_t owner = 0;
  bool converting = false;

  ~Route() {
    if (auto live = context.lock(); live != nullptr && live->module->retire_media != nullptr) {
      live->module->retire_media(live->native, owner);
    }
  }
};

struct Confirmed {
  uint64_t sample = 0;
  source_authority::SourceToken token;
  source_authority::SourceInterpretation interpretation;
  source_authority::ConfirmedGeometry geometry;
};

struct Windows {
  std::mutex mutex;
  std::vector<std::weak_ptr<Route>> active;
  std::array<Confirmed, 64> confirmed;
  uint64_t next_owner = 0;
};
static Windows windows;

// Bind only to a successful Transfer followed by the existing Registry's
// actual current NR source. The preview token never creates media identity.
inline void Confirm(const source_authority::SourceToken& token, Resource, uint64_t sample,
                    const source_authority::SourceInterpretation& source,
                    const source_authority::ConfirmedGeometry& geometry) noexcept {
  std::unique_lock lock(windows.mutex, std::try_to_lock);
  if (!lock.owns_lock()) return;
  windows.confirmed[sample % windows.confirmed.size()] =
      {.sample = sample, .token = token, .interpretation = source, .geometry = geometry};
}

inline backend::MediaTicketDx12 Observe(const Resolution& media, const guides::Pair& pair, bool source_new,
                                        bool output_sdr, const std::shared_ptr<Context>& context,
                                        std::shared_ptr<Route>* route) {
  if (!output_sdr || !media.associated || !media.metadata.public_pts || context == nullptr
      || context->native == nullptr || context->module->stage_media == nullptr
      || context->module->record_media == nullptr || context->module->retire_media == nullptr) {
    route->reset();
    return {};
  }
  const auto width = context->width;
  const auto height = context->height;
  const auto& body = media.frame.region;
  if (body != guides::Rect{.width = width, .height = height} || !media.clock
      || !media.clock->running || !media.clock->rate_known || !std::isfinite(media.clock->rate)
      || media.clock->rate <= 0.f || media.clock->qpc_ticks <= 0 || media.clock->qpc_frequency <= 0
      || !pair.continuous) {
    route->reset();
    return {};
  }
  if (!source_new) return {};

  Confirmed confirmation;
  {
    std::unique_lock lock(windows.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return {};
    confirmation = windows.confirmed[media.metadata.sample % windows.confirmed.size()];
  }
  if (confirmation.sample != media.metadata.sample || !confirmation.token
      || confirmation.token.pts_100ns != media.metadata.time.ticks) {
    route->reset();
    return {};
  }
  const auto& source = confirmation.interpretation;
  const auto& geometry = confirmation.geometry;
  const auto format = context->format;
  const bool rgba8 = (format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM);
  const bool established_crop = geometry.source_crop.left == 0.f && geometry.source_crop.top == 0.f
                                && geometry.source_crop.right == 1.f && geometry.source_crop.bottom == 1.f
                                && geometry.visible.x == 0 && geometry.visible.y == 0
                                && geometry.visible.width == width && geometry.visible.height == height;
  const bool source_full = (source.coded_width == source.storage_width && source.coded_height == source.storage_height)
                           && (!source.aperture || (source.aperture->x_16_16 == 0 && source.aperture->y_16_16 == 0
                               && source.aperture->width == source.coded_width && source.aperture->height == source.coded_height));
  const bool left_chroma = (!source.chroma_siting ||
      (*source.chroma_siting & ~static_cast<uint32_t>(MFVideoChromaSubsampling_ProgressiveChroma))
          == MFVideoChromaSubsampling_MPEG2);
  const bool square = source.pixel_aspect && source.pixel_aspect->numerator == source.pixel_aspect->denominator;
  // Decode only the actual matched SDR interpretation into analysis RGB. The
  // actual owner still computes motion from the original application image
  // and uses unchanged color/FX to build B and I; this slot supplies depth.
  if (!rgba8 || !established_crop || !source_full || !source.progressive || !square || !left_chroma
      || !geometry.conversion || geometry.conversion->processor == 0
      || geometry.conversion->input_space != DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709
      || geometry.conversion->output_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
      || source.dxgi_format != DXGI_FORMAT_NV12
      || source.coded_width != width || source.coded_height != height || source.rotation_degrees.value_or(0) != 0
      || source.primaries != MFVideoPrimaries_BT709 || source.matrix != MFVideoTransferMatrix_BT709
      || source.transfer != MFVideoTransFunc_709 || source.range != MFNominalRange_16_235
      || geometry.rgb.width != width || geometry.rgb.height != height || geometry.rgb.subresource != 0
      || geometry.rgb.mip_levels != 1 || geometry.rgb.array_size != 1 || geometry.rgb.dxgi_format != format) {
    route->reset();
    return {};
  }
  const auto before = pair.previous.time.Seconds();
  const auto now = pair.current.time.Seconds();
  if (!before || !now || *now <= *before) {
    route->reset();
    return {};
  }
  const auto period = (*now - *before) * media.clock->qpc_frequency / media.clock->rate;
  if (period < 1.L || period > static_cast<long double>(INT64_MAX)) {
    route->reset();
    return {};
  }
  const DisplaySource display{
      .source = confirmation.token,
      .interpretation = source,
      .color = {.input = DXGI_FORMAT_NV12, .input_space = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
               .rgb = DXGI_FORMAT_R8G8B8A8_UNORM, .rgb_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
               .storage_width = source.storage_width, .storage_height = source.storage_height,
               .source_width = source.coded_width, .source_height = source.coded_height,
               .output_width = width, .output_height = height},
      .conversion = *geometry.conversion,
      .target = {.width = width, .height = height, .visible_width = width, .visible_height = height,
                 .format = format, .space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709},
      .clock = *media.clock, .period_qpc = static_cast<int64_t>(period),
      .registry_source = media.metadata.source, .registry_epoch = media.metadata.epoch, .output = media.frame.output};
  std::shared_ptr<Route> prior;
  bool matching = false;
  uint64_t owner = 0;
  {
    std::unique_lock lock(windows.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return {};
    const auto existing = *route;
    matching = existing != nullptr && existing->display.output == display.output
               && existing->display.registry_source == display.registry_source
               && existing->display.registry_epoch == display.registry_epoch
               && existing->display.source.engine_lifetime == display.source.engine_lifetime
               && existing->display.source.source_epoch == display.source.source_epoch
               && existing->display.interpretation == display.interpretation
               && existing->display.conversion == display.conversion
               && existing->display.target == display.target && existing->context.lock() == context;
    if (!matching) {
      auto candidate = std::make_shared<Route>();
      candidate->context = context;
      candidate->owner = ++windows.next_owner;
      std::erase_if(windows.active, [](const std::weak_ptr<Route>& active) { return active.expired(); });
      windows.active.emplace_back(candidate);
      prior = std::exchange(*route, std::move(candidate));
    }
    (*route)->display = display;
    owner = (*route)->owner;
  }
  if (!matching) return {};
  return {.producer = confirmation.token.engine_lifetime, .epoch = confirmation.token.source_epoch,
          .sample = confirmation.token.decoded_sequence, .owner = owner};
}

inline void Stage(const source_authority::EarlySourceView& source) noexcept {
  // No app/render lock is held while the decoder gives us the real resource.
  // Lease an idle private slot and transfer ownership back after submission.
  try {
    if (!source.token || source.texture == nullptr) return;
    struct Lease {
      std::shared_ptr<Route> route;
      std::unique_ptr<SourceColor> color;
      ~Lease() {
        if (!route) return;
        const std::scoped_lock lock(windows.mutex);
        route->color = std::move(color);
        route->converting = false;
      }
    } lease;
    DisplaySource display;
    std::shared_ptr<Context> context;
    {
      std::unique_lock lock(windows.mutex, std::try_to_lock);
      if (!lock.owns_lock()) return;
      std::shared_ptr<Route> matching;
      for (const auto& entry : windows.active) {
        auto route = entry.lock();
        if (route == nullptr || route->display.source.engine_lifetime != source.token.engine_lifetime
            || route->display.source.source_epoch != source.token.source_epoch
            || route->display.source.pts_100ns >= source.token.pts_100ns
            || route->display.interpretation != source.interpretation) continue;
        if (matching != nullptr) return;  // The future frame has no unique owner yet.
        matching = std::move(route);
      }
      if (matching == nullptr || matching->converting) return;
      context = matching->context.lock();
      if (context == nullptr) return;
      display = matching->display;
      matching->converting = true;
      lease.color = std::move(matching->color);
      lease.route = std::move(matching);
    }
    const long double delta = (static_cast<long double>(source.token.pts_100ns) - display.clock.media_100ns)
                              * display.clock.qpc_frequency / (10'000'000.L * display.clock.rate);
    const long double target = display.clock.qpc_ticks + delta;
    if (target <= 0.L || target >= static_cast<long double>(INT64_MAX - display.period_qpc)) return;
    backend::StageMediaDx12 stage{
        .ticket = {.producer = source.token.engine_lifetime, .epoch = source.token.source_epoch,
                   .sample = source.token.decoded_sequence, .owner = lease.route->owner},
        .analysis = {.width = display.color.output_width, .height = display.color.output_height,
                     .visible_width = display.color.output_width, .visible_height = display.color.output_height,
                     .format = display.color.rgb, .space = display.color.rgb_space},
        .target = display.target, .deadline_qpc = static_cast<int64_t>(target),
        .retain_until_qpc = static_cast<int64_t>(target) + display.period_qpc};
    backend::StagedMediaDx12 staged;
    if (context->module->stage_media(context->native, &stage, &staged) != backend::Result::READY) return;

    ComPtr<ID3D11Device> device;
    source.texture->GetDevice(&device);
    if (lease.color != nullptr && !lease.color->Idle()) return;
    if (lease.color == nullptr || !lease.color->Matches(display.color, device.Get(), context->device)) {
      lease.color = std::make_unique<SourceColor>(display.color, device.Get(), context->device);
    }
    const auto converted = lease.color->Convert(source.texture, source.subresource);
    if (!converted) return;
    stage.color = converted->color.Get();
    stage.available = converted->write.Get();
    stage.available_value = converted->value;
    if (context->module->stage_media(context->native, &stage, &staged) == backend::Result::READY) {
      lease.color->MarkRead(staged.retired, staged.retired_value);
    }
  } catch (...) {
    // Failure of optional analysis leaves the original current-frame guide path.
  }
}

}  // namespace renodx::addons::dlss5::temporal_media::early_dx11
