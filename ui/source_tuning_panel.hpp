/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <string>

#include "../bridge/source_tuning.hpp"
#include "strings.hpp"
#include "widgets.hpp"

namespace renodx::addons::dlss5::ui::source_tuning_panel {

template <class Request>
void Draw(const PanelText& text, const bridge::SourceTuningSnapshot& settings, Request request) {
  using Field = bridge::SourceTuningField;
  // Vulkan has no source-side experiment in this group yet.
  if (settings.api == 0 || settings.api == 0x20000) return;
  ui::SubCaption("Source compatibility (experimental)");
  ImGui::TextWrapped("%s", text.Tr("Game settings are saved for the next launch."));
  for (size_t i = 0; i < bridge::SOURCE_TUNING_COUNT; ++i) {
    const auto field = static_cast<Field>(i);
    if (!settings.Supports(field)) continue;
    const auto& entry = settings.Get(field);
    const char* label = nullptr;
    const char* tip = nullptr;
    std::array<uint32_t, 17> values{};
    size_t count = 0;
    switch (field) {
      case Field::DEPTH_DX9:
      case Field::DEPTH_DX10:
      case Field::DEPTH_DX11:
      case Field::DEPTH_GL:
        label = "Game depth";
        tip = "With Scene Feed on, NR, SR and frame generation can use game depth as needed. Auto prefers FP16.";
        values = {0, 1, 2};
        count = 3;
        break;
      case Field::PRESERVE_SIZE:
        label = "Preserve source resolution";
        tip = "Keep the game's lower rendering resolution when forcing borderless fullscreen, where possible.";
        values = {0, 1};
        count = 2;
        break;
      case Field::MAX_FRAME_LATENCY:
        label = "Game queue limit (frames)";
        tip = "Only lowers the source device's queue limit when supported. Carrier pacing is separate.";
        for (uint32_t n = 0; n <= 16; ++n) values[n] = n;
        count = values.size();
        break;
      case Field::SYNC_INTERVAL:
        label = "Game V-Sync";
        tip = "Overrides the initial game swapchain sync setting. Carrier V-Sync is separate.";
        values = {bridge::SOURCE_TUNING_INHERIT, 0, 1};
        count = 3;
        break;
      case Field::UPGRADE_D3D9:
        label = "Prefer Direct3D 9Ex";
        tip = "Requests D3D9Ex at device creation. If startup fails, set UpgradeD3D9=0 in the game's ReShade.ini.";
        values = {0, 1};
        count = 2;
        break;
      default: continue;
    }

    const bool depth = (field == Field::DEPTH_DX9 || field == Field::DEPTH_DX10
        || field == Field::DEPTH_DX11 || field == Field::DEPTH_GL);
    const auto value_text = [&](uint32_t value) -> std::string {
      if (depth) return text.Tr(value == 0 ? "Off" : value == 1 ? "Auto" : "FP32");
      if (field == Field::MAX_FRAME_LATENCY) return value == 0 ? text.Tr("Follow the game") : std::to_string(value);
      if (field == Field::SYNC_INTERVAL && value == bridge::SOURCE_TUNING_INHERIT) return text.Tr("Follow the game");
      return text.Tr(value == 0 ? "Off" : "On");
    };

    const bool pending = entry.requested != bridge::SOURCE_TUNING_NO_REQUEST;
    const auto selected = (pending ? entry.requested : entry.saved);
    ImGui::PushID(bridge::SourceTuningKey(field));
    if (text.modern) {
      ui::RowLabel(label, tip, true);
    } else {
      ui::ControlLabel(label);
      ui::ItemTooltip("%s", tip);
    }

    ImGui::BeginDisabled(pending);
    bool request_failed = false;
    if (ImGui::BeginCombo("##source_tuning_value", value_text(selected).c_str())) {
      for (size_t option = 0; option < count; ++option) {
        const auto value = values[option];
        const bool chosen = value == selected;
        if (ImGui::Selectable(value_text(value).c_str(), chosen) && !chosen) {
          request_failed = !request(field, value);
        }
        if (chosen) ImGui::SetItemDefaultFocus();
      }
      ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ui::ItemTooltip("%s", text.Tr(tip));

    if (pending) {
      ImGui::TextDisabled("%s", text.Tr("Pending confirmation"));
    } else if (entry.failed || request_failed) {
      ImGui::TextWrapped("%s", text.Tr("Could not save game settings."));
    }
    if (entry.active != entry.saved) {
      // Startup preference is not proof the actual game or device accepted it.
      ImGui::TextWrapped("%s: %s (%s)", text.Tr("This launch"), value_text(entry.active).c_str(),
                         text.Tr("Restart required"));
    }
    ImGui::PopID();
  }
}

}  // namespace renodx::addons::dlss5::ui::source_tuning_panel
