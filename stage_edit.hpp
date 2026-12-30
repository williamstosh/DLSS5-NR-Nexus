/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Composed after preset/profile adapters; only the overlay thread owns previews.
namespace stage_edit {
using Json = presets::Json;
inline Json before = Json::object();
inline Json changes = Json::object();
inline std::vector<preset_ui::Difference> undo;
inline std::string error;
inline std::string notice;
inline bool pending = false;
inline bool confirmation_required = false;

inline void Cancel() {
  pending = false;
  confirmation_required = false;
  before = Json::object();
  changes = Json::object();
  error.clear();
}

inline bool Prepare(const Setting& setting, float value) {
  Cancel();
  SettleSlider(true);
  before = profile_ui::Snapshot();
  changes = ProposedStageValues(setting, value);
  if (changes.empty()) {
    before = Json::object();
    return false;
  }
  auto after = before;
  after.update(changes);
  const auto configuration = [](const Json& values) {
    stage_plan::Configuration config{.pass_count = values.at("NRPasses").get<uint32_t>(),
        .hook_point = values.at("NRHookPoint").get<uint32_t>()};
    for (uint32_t pass = 1; pass < kMaxNrPasses; ++pass) {
      config.stages[pass - 1] = values.at(kSetPassStage[pass - 1].key).get<uint32_t>();
    }
    return config;
  };
  uint32_t edited = 0;
  for (uint32_t pass = 1; pass < kMaxNrPasses; ++pass) {
    if (&setting == &kSetPassStage[pass - 1]) edited = pass;
  }
  confirmation_required = (before.at("NRPasses") != after.at("NRPasses")
      ? changes.size() > 1 : stage_plan::RequiresConfirmation(configuration(before), configuration(after), edited));
  notice.clear();
  pending = ValidateConfigurationCapability(changes, &error);
  return pending;
}

inline bool Confirm() {
  if (!pending) return false;
  error.clear();
  SettleSlider(true);
  if (profile_ui::Snapshot() != before) {
    error = ui::Tr("Settings changed. Cancel and choose the stage again.");
    return false;
  }
  const presets::Document document{.metadata = Json::object(), .scope = presets::Scope::FULL, .settings = changes};
  auto differences = preset_ui::Preview(document, false);
  if (!preset_ui::Apply(document, false, false, &error, false, nullptr, false, &before)) return false;
  undo.clear();
  for (auto& difference : differences) {
    if (difference.apply) undo.push_back(std::move(difference));
  }
  pending = false;
  confirmation_required = false;
  before = Json::object();
  changes = Json::object();
  notice = "Execution chain updated.";
  return true;
}

inline void Draw() {
  if (stage_edit_request.setting != nullptr) {
    const auto request = stage_edit_request;
    stage_edit_request = {};
    if (Prepare(*request.setting, request.value)) {
      if (confirmation_required) {
        ImGui::OpenPopup("###nr_stage_change");
      } else if (!Confirm()) {
        pending = false;
        before = Json::object();
        changes = Json::object();
      }
    }
  }
  // An absent modal clears p_open. Only a pending confirmation owns that
  // cancellation path; direct-commit errors remain available to the panel.
  if (!pending || !confirmation_required) return;
  const auto display = ImGui::GetIO().DisplaySize;
  ImGui::SetNextWindowPos(ImVec2(display.x * .5f, display.y * .5f), ImGuiCond_Appearing, ImVec2(.5f, .5f));
  const float column_width = (std::max)({
      ImGui::CalcTextSize(ui::StageDisplayName(stage_plan::Stage::RENDER)).x,
      ImGui::CalcTextSize(ui::StageDisplayName(stage_plan::Stage::UPSCALED)).x,
      ImGui::CalcTextSize(ui::StageDisplayName(stage_plan::Stage::PRESENT)).x,
      ImGui::CalcTextSize(ui::Tr("Before")).x, ImGui::CalcTextSize(ui::Tr("After")).x,
      ImGui::CalcTextSize(ui::Tr("Inherited")).x});
  const float desired_width = column_width * 3.f + ImGui::GetFontSize() * 3.f + ImGui::GetStyle().CellPadding.x * 6.f
      + ImGui::GetStyle().WindowPadding.x * 2.f;
  const float width = (std::max)(1.f, (std::min)(desired_width, display.x - 24.f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f), ImVec2(width, display.y - 24.f));
  bool open = true;
  if (ImGui::BeginPopupModal((std::string(ui::Tr("Confirm execution chain change")) + "###nr_stage_change").c_str(),
          &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
    auto after = before;
    after.update(changes);
    const auto old_count = before.at("NRPasses").get<uint32_t>();
    const auto new_count = after.at("NRPasses").get<uint32_t>();
    const auto preview_count = (std::max)(old_count, new_count);
    const auto plan_from = [&](const Json& values) {
      // Include dormant saved stages so reactivation never displays a
      // default-initialized Plan entry as the user's previous selection.
      stage_plan::Configuration config{.pass_count = preview_count,
          .hook_point = values.at("NRHookPoint").get<uint32_t>()};
      for (uint32_t pass = 1; pass < kMaxNrPasses; ++pass) {
        config.stages[pass - 1] = values.at(kSetPassStage[pass - 1].key).get<uint32_t>();
      }
      return stage_plan::Build(config);
    };
    const auto old_plan = plan_from(before);
    const auto new_plan = plan_from(after);
    if (ImGui::BeginTable("##stage_preview", 3, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) {
      ImGui::TableSetupColumn(ui::Tr("Pass"));
      ImGui::TableSetupColumn(ui::Tr("Before"));
      ImGui::TableSetupColumn(ui::Tr("After"));
      ImGui::TableHeadersRow();
      if (old_count != new_count) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(ui::Tr("Pass Count"));
        ImGui::TableNextColumn();
        ImGui::Text("%u", old_count);
        ImGui::TableNextColumn();
        ImGui::Text("%u", new_count);
      }
      for (uint32_t pass = 0; pass < preview_count; ++pass) {
        const bool stored_changed = pass != 0 && before.at(kSetPassStage[pass - 1].key) != after.at(kSetPassStage[pass - 1].key);
        if (old_plan.requested[pass] == new_plan.requested[pass] && !stored_changed
            && (pass < old_count) == (pass < new_count)) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("P%u", pass + 1);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(ui::StageDisplayName(old_plan.requested[pass]));
        if (pass >= old_count) {
          ImGui::TextDisabled("%s", ui::Tr("Off"));
        }
        if (pass != 0 && before.at(kSetPassStage[pass - 1].key) == 0u) {
          ImGui::TextDisabled("%s", ui::Tr("Inherited"));
        }
        ImGui::TableNextColumn();
        if (old_plan.requested[pass] != new_plan.requested[pass]) ImGui::PushStyleColor(ImGuiCol_Text, ui::CurrentTheme().accent);
        ImGui::TextUnformatted(ui::StageDisplayName(new_plan.requested[pass]));
        if (old_plan.requested[pass] != new_plan.requested[pass]) ImGui::PopStyleColor();
        if (pass >= new_count) {
          ImGui::TextDisabled("%s", ui::Tr("Off"));
        }
        if (pass != 0 && after.at(kSetPassStage[pass - 1].key) == 0u) {
          ImGui::TextDisabled("%s", ui::Tr("Inherited"));
        }
      }
      ImGui::EndTable();
    }
    std::string limitation;
    const bool eligible = ValidateConfigurationCapability(changes, &limitation);
    if (!eligible) ImGui::TextWrapped("%s", limitation.c_str());
    if (!error.empty()) ImGui::TextWrapped("%s", ui::Tr(error.c_str()));
    if (ui::ActionButton(ui::Tr("Cancel"), "cancel_stage_change")
        || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      Cancel();
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      return;
    }
    ui::SameLineIfFits(ImGui::CalcTextSize(ui::Tr("Confirm change")).x + ImGui::GetStyle().FramePadding.x * 2.f);
    ImGui::BeginDisabled(!eligible);
    if (ui::ActionButton(ui::Tr("Confirm change"), "confirm_stage_change") && Confirm()) ImGui::CloseCurrentPopup();
    ImGui::EndDisabled();
    ImGui::EndPopup();
  }
  if (!open) {
    Cancel();
  }
}
}  // namespace stage_edit
