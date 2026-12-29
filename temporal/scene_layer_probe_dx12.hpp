/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * SPDX-License-Identifier: MIT
 */
#pragma once

// DEV, inside the native scene_layers adapter. Record only existing decisions,
// never keep an application resource or a snapshot alive for the trace.
struct LayerPassProbe {
  const char* operation = nullptr;
  const char* read = "skipped";
  const char* redraw = "skipped";
  uint32_t vertices = 0, instances = 0;
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
  layers::Draw kind = layers::Draw::Unknown;
  bool quad = false, depth = false, reflected = false, declares_reads = false, replay = false;
  uint32_t reads = 0, count = 0;
  std::array<layers::Read, 4> images{};
  uint64_t joined = 0, selected = 0;
  const char* selection = "none";
  uint32_t state_mask = UINT_MAX;

  template <size_t Size>
  void Describe(char (&text)[Size]) const noexcept {
    if (!operation) return;
    auto used = std::snprintf(text, Size,
        "op=%s vertices=%u instances=%u view=%u kind=%u quad=%u depth=%u read=%s reflected=%u declaresReads=%u replay=%u reads=%u"
        " pictures=%u joined=%llu selected=%llu selection=%s redraw=%s state=%x",
        operation, vertices, instances, unsigned(view), unsigned(kind), unsigned(quad), unsigned(depth), read,
        unsigned(reflected), unsigned(declares_reads), unsigned(replay), reads, count, joined, selected, selection, redraw, state_mask);
    for (const auto& image : images) {
      if (!image.id || used < 0 || static_cast<size_t>(used) >= Size) break;
      const auto added = std::snprintf(text + used, Size - static_cast<size_t>(used),
          " | id=%llu size=%ux%u fmt=%u", static_cast<unsigned long long>(image.id),
          image.width, image.height, unsigned(image.format));
      if (added < 0) break;
      used += added;
    }
  }
};

struct LayerProbe {
  LayerPassProbe pass, input;
  layers::ListShare local;
  layers::Frame prior, final_frame;
  uintptr_t source_tag = 0;
  bool uncertain = false;
  uint64_t queue = 0, prior_queue = 0;
  const char* route = "none";

  LayerPassProbe* Begin(const char* operation) {
    if (pass.operation) *this = {};
    if (!temporal_backend::xefg_stage_timing::Enabled()) return nullptr;
    pass.operation = operation;
    return &pass;
  }
};
