/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Composed after monitor_runtime.hpp. The existing monitor owns the actual
// HUD, geometry and data receipt. This transaction owns only the edit draft
// and the saved-layout document.
namespace monitor_layout_runtime {
namespace model = ui::monitor_layout;
inline auto& Session() { return ui_monitor_layout_session; }

inline std::vector<std::string_view> DefaultMetrics(unsigned mode) {
  std::vector<std::string_view> keys;
  for (auto id:ui::instruments::kDefaults) keys.emplace_back(ui::instruments::Describe(id).key);
  if (mode != 4u) {
    for (auto id:{ui::instruments::Id::BASE,ui::instruments::Id::P95,ui::instruments::Id::NR_GPU})
      keys.emplace_back(ui::instruments::Describe(id).key);
  }
  return keys;
}
inline void PersistSelection() {
  std::shared_lock lock(present_restore_configuration.mutex);
  if (!present_restore_configuration.global_writable) return;
  auto& session=Session();
  configuration::Set(nullptr,kConfigSection,"UiMonitorLayoutId",session.selected_id.c_str());
  configuration::Set(nullptr,kConfigSection,"UiMonitorCustom",ui_runtime_monitor_state.custom);
}
inline const model::Layout* FindLayout(std::string_view id) {
  const auto& layouts=Session().saved;
  const auto it=std::ranges::find_if(layouts,[&](const model::Layout& value){return value.id==id;});
  return it==layouts.end()?nullptr:&*it;
}
inline void Select(const model::Layout& layout,bool persist=true) {
  auto& session=Session();
  session.selected_id=layout.id;
  session.restore_custom=false;
  ui_runtime_monitor_state.InstallCustom(layout);
  ui::SetMonitorMode(&ui_runtime_monitor_state,5);
  ui_monitor_geometry_dirty=true;
  monitor_settings_epoch.fetch_add(1);
  if(persist) PersistSelection();
}
inline bool Queue(model::Job job,const model::Layout* layout=nullptr,std::string id={}) {
  auto& session=Session();
  const auto path=InterfaceRecordPath(L"monitor-layouts.json");
  if (!session.storage.Start({.job=job,.path=path,.layout=layout?*layout:model::Layout{},.id=std::move(id)})) {
    session.error="Layout storage unavailable";
    return false;
  }
  session.error.clear();
  return true;
}
inline void RequestLoad() {
  auto& session=Session();
  if(!session.loaded&&!session.load_attempted&&!session.loading&&!session.storage.Busy()){
    session.load_attempted=true;
    session.loading=Queue(model::Job::LOAD);
  }
}
inline void StartEditor(const model::Layout* layout=nullptr) {
  auto& session=Session();
  if(session.open)return;
  RequestLoad();
  const auto& state=ui_runtime_monitor_state;
  auto draft=layout?*layout:state.custom&&state.custom_layout?*state.custom_layout:
      model::MakeLayout("draft",ui::Tr("Custom monitor"),DefaultMetrics(ui::MonitorModeIndex(state)));
  session.editor.Start(std::move(draft));
  session.saved_revision=session.editor.revision;
  session.original_name=session.editor.draft.layout.name;
  session.name.fill(0);
  const auto& name=session.original_name;
  std::copy_n(name.begin(),(std::min)(name.size(),session.name.size()-1),session.name.begin());
  session.draft_state=state;
  session.draft_state.InstallCustom(session.editor.draft.layout);
  session.draft_state.custom=true;
  session.draft_state.layout_preview=true;
  session.draft_state.fit_content=true;
  session.open=true;
  session.position_preview=false;
  session.geometry_changed=false;
  session.close_requested=false;
  session.editor_grid={};
  session.preview_revision=session.editor.revision;
}
inline void RefreshPreview() {
  auto& session=Session();
  if(!session.open||session.preview_revision==session.editor.revision)return;
  session.draft_state.InstallCustom(session.editor.draft.layout);
  session.draft_state.custom=true;
  session.draft_state.layout_preview=true;
  session.preview_revision=session.editor.revision;
}
inline bool Dirty() {
  const auto& session=Session();
  return session.open && (session.editor.revision!=session.saved_revision || session.geometry_changed ||
      session.original_name!=session.name.data());
}
inline void EndEditor() {
  auto& session=Session();
  session.editor.Cancel();
  session.open=false;
  session.position_preview=false;
  session.close_requested=false;
  session.geometry_changed=false;
  session.saved_revision=1;
  ui_monitor_edit_requested=false;
}
inline void RequestClose() {
  auto& session=Session();
  session.editor.Cancel();
  session.position_preview=false;
  ui_monitor_edit_requested=false;
  if (Dirty()) session.close_requested=true;
  else EndEditor();
}
inline bool Save(bool as_new,bool close_after) {
  auto& session=Session();
  if(!session.open||session.storage.Busy())return false;
  session.editor.Cancel();
  auto layout=session.editor.draft.layout;
  layout.name=session.name[0]?session.name.data():ui::Tr("Custom monitor");
  const auto job=as_new||!FindLayout(layout.id)?model::Job::SAVE_AS:model::Job::SAVE;
  session.save_close=close_after;
  session.saving=Queue(job,&layout);
  return session.saving;
}
inline void Pump() {
  auto& session=Session();
  if(session.restore_pending){
    session.restore_pending=false;
    if(!session.selected_id.empty())RequestLoad();
  }
  auto result=session.storage.Take();
  if(!result)return;
  session.loading=false;
  session.saving=false;
  if(!result->ok){
    session.error=result->error.empty()?"Layout storage unavailable":result->error;
    session.save_close=false;
    return;
  }
  session.loaded=true;
  session.error.clear();
  session.saved=result->document.Readable();
  if(result->job==model::Job::LOAD){
    if(const auto* layout=FindLayout(session.selected_id)){
      ui_runtime_monitor_state.InstallCustom(*layout);
      if(session.restore_custom)ui::SetMonitorMode(&ui_runtime_monitor_state,5);
    }else if(!session.selected_id.empty()){
      session.error="Layout storage unavailable";
    }
    session.restore_custom=false;
    return;
  }
  if(result->job==model::Job::ERASE){
    if(result->id==session.selected_id){
      session.selected_id.clear();
      ui_runtime_monitor_state.custom_layout.reset();
      ui_runtime_monitor_state.custom=false;
      ui_runtime_monitor_state.custom_board_power=false;
      ui::SetMonitorMode(&ui_runtime_monitor_state,4);
      PersistSelection();
      ui_monitor_geometry_dirty=true;
    }
    session.notice="Layout deleted";
    if(session.open&&session.editor.draft.layout.id==result->id){
      session.editor.draft.layout.id="draft";
      ++session.editor.revision;
    }
    return;
  }
  if (const auto* layout=FindLayout(result->id)) {
    // Apply saved geometry only after the actual named layout write succeeds.
    if(session.open){
      const auto& draft=session.draft_state;
      auto& target=ui_runtime_monitor_state;
      target.geometry=draft.geometry;
      target.pin=draft.pin;target.background_opacity=draft.background_opacity;
      target.anchor=draft.anchor;target.offset=draft.offset;
      target.auto_fit=draft.auto_fit;target.fit_content=draft.auto_fit;
      target.apply_geometry=true;
      session.editor.Start(*layout);
      session.original_name=layout->name;
      session.name.fill(0);
      std::copy_n(layout->name.begin(),(std::min)(layout->name.size(),session.name.size()-1),session.name.begin());
      session.preview_revision=0;session.saved_revision=session.editor.revision;
      session.geometry_changed=false;
    }
    Select(*layout);
    session.notice="Layout saved";
    if(session.save_close)EndEditor();
    session.save_close=false;
  }
}
inline void DrawClosePrompt() {
  auto& session=Session();
  if(!session.open||!session.close_requested)return;
  if(!ImGui::IsPopupOpen("###monitor_close"))ImGui::OpenPopup("###monitor_close");
  const auto display=ImGui::GetIO().DisplaySize;
  const auto& style=ImGui::GetStyle();
  float content_width=ImGui::GetFontSize()*18.f;
  for(const char* label:{"Unsaved layout changes","Save and close","Discard changes","Keep editing"})
    content_width=(std::max)(content_width,ImGui::CalcTextSize(ui::Tr(label)).x+style.FramePadding.x*2.f);
  // Wrapped actions cannot give auto-fit an initial natural width.
  const float width=(std::max)(1.f,(std::min)(content_width+style.WindowPadding.x*2.f,display.x*.94f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(width,0.f),ImVec2(width,display.y*.9f));
  if(ImGui::BeginPopupModal((std::string(ui::Tr("Unsaved layout changes"))+"###monitor_close").c_str(),nullptr,
        ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoSavedSettings)){
    ImGui::TextWrapped("%s",ui::Tr("Unsaved layout changes"));
    ImGui::BeginDisabled(session.saving);
    if(ui::ActionButton(ui::Tr("Save and close"),"monitor_save_close")){
      if(Save(false,true)){session.close_requested=false;ImGui::CloseCurrentPopup();}
    }
    if(ui::ActionButton(ui::Tr("Discard changes"),"monitor_discard")){
      EndEditor();ImGui::CloseCurrentPopup();
    }
    if(ui::ActionButton(ui::Tr("Keep editing"),"monitor_keep")){
      session.close_requested=false;
      ui_menu_page=static_cast<int>(ui::menu_navigation::Page::GENERAL);
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
  }
}
inline void DrawSavedLayouts() {
  auto& session=Session();
  if(!session.loaded&&!session.loading)RequestLoad();
  if(!session.error.empty()){
    ImGui::TextWrapped("%s",ui::Tr(session.error.c_str()));
    if(ui::ActionButton(ui::Tr("Retry"),"monitor_reload_layouts")){session.load_attempted=false;RequestLoad();}
  }
  if(!session.notice.empty())ImGui::TextWrapped("%s",ui::Tr(session.notice.c_str()));
  if(!session.loaded)return;
  const auto* selected=FindLayout(session.selected_id);
  ui::RowLabel("Layouts");
  ImGui::SetNextItemWidth(-1.f);
  if(ImGui::BeginCombo("##monitor_saved_layouts",selected?selected->name.c_str():ui::Tr(session.saved.empty()?"No saved layouts":"Layouts"))){
    for(const auto& layout:session.saved){
      ImGui::PushID(layout.id.c_str());
      if(ImGui::Selectable(layout.name.c_str(),layout.id==session.selected_id)){
        Select(layout);
      }
      ui::controller::Track("monitor_saved_item");
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  ui::controller::Track("monitor_saved_layouts");
  if(ui::ActionButton(ui::Tr("New layout"),"monitor_new_layout")){
    const auto draft=model::MakeLayout("draft",ui::Tr("Custom monitor"),DefaultMetrics(4));
    StartEditor(&draft);
  }
  if (selected&&ui::ActionButton(ui::Tr("Delete layout"),"monitor_delete_layout")) {
    session.delete_id=selected->id;ImGui::OpenPopup("###monitor_delete_confirm");
  }
  if(ImGui::BeginPopupModal((std::string(ui::Tr("Delete layout"))+"###monitor_delete_confirm").c_str(),nullptr,
        ImGuiWindowFlags_AlwaysAutoResize)){
    if(const auto* layout=FindLayout(session.delete_id))ImGui::TextWrapped("%s",layout->name.c_str());
    if(ui::ActionButton(ui::Tr("Delete layout"),"monitor_confirm_delete")){
      if(Queue(model::Job::ERASE,nullptr,session.delete_id))ImGui::CloseCurrentPopup();
    }
    if(ui::ActionButton(ui::Tr("Cancel"),"monitor_cancel_delete"))ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}
inline void DrawEditor() {
  auto& session=Session();
  if(!session.open)return;
  RefreshPreview();
  ImGui::BeginDisabled(session.saving);
  ui::RowLabel("Layout name");
  ui::text_input::Draw("##monitor_layout_name",session.name.data(),session.name.size(),false,{},ui::Tr("Layout name"));
  ui::controller::Track("monitor_layout_name");
  if(ui::ActionButton(ui::Tr(session.position_preview?"Back to card layout":"Move or resize monitor window"),"monitor_layout_position_preview")){
    session.position_preview=!session.position_preview;
    ui_monitor_edit_requested=session.position_preview;
    session.draft_state.open=true;
    session.draft_state.apply_geometry=true;
    session.draft_state.fit_content=session.draft_state.auto_fit;
  }
  model::DrawEditor(&session.editor,&session.editor_grid,monitor_snapshot.monitor.instruments,!session.position_preview);
  if(ui::ActionButton(ui::Tr("Restore default layout"),"monitor_restore_layout")){
    auto layout=model::MakeLayout(session.editor.draft.layout.id,ui::Tr("Custom monitor"),DefaultMetrics(4));
    const auto revision=session.editor.revision;
    session.editor.Start(std::move(layout));session.editor.revision=revision+1;
    const auto& name=session.editor.draft.layout.name;
    session.name.fill(0);std::copy_n(name.begin(),(std::min)(name.size(),session.name.size()-1),session.name.begin());
  }
  if(ui::ActionButton(ui::Tr("Save layout"),"monitor_save_layout"))Save(false,false);
  if(ui::ActionButton(ui::Tr("Save as"),"monitor_save_as"))Save(true,false);
  if(ui::ActionButton(ui::Tr("Done"),"monitor_layout_done"))RequestClose();
  ImGui::EndDisabled();
  if(!session.error.empty())ImGui::TextWrapped("%s",ui::Tr(session.error.c_str()));
  if(!session.notice.empty())ImGui::TextWrapped("%s",ui::Tr(session.notice.c_str()));
  RefreshPreview();
}
} // namespace monitor_layout_runtime
