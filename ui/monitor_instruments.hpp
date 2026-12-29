/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string_view>
#include "../presentmon_hardware.hpp"
#include "../presentmon_metrics.hpp"
#include "widgets.hpp"

namespace renodx::addons::dlss5::ui {
namespace instruments {

// Stable keys are shared by default and DIY panels, independent of the
// translated title or layout position. Keep the older trend enum unchanged.
enum class Id : uint8_t {
  FPS, FG, PCL, LOW, P99, BOARD_POWER, BASE, P50, P95, INTERVAL,
  DISPLAYED, GENERATED, REPEATED, DISCARDED, NR_GPU, PASS1, PASS2, PASS3, PASS4, COUNT
};
struct Spec {
  Id id;
  const char* key;
  const char* label;
  const char* unit;
  int precision;
  const char* sample;
  const char* help;
};
inline constexpr char kFgHelp[] = "Effective multiplier of displayed frames, not the requested multiplier.";
inline constexpr char kLowHelp[] = "1% Low is the inverse average of the slowest 1% of displayed frame intervals.";
inline constexpr char kP99Help[] = "P99 frame time: 99% of displayed frame intervals do not exceed this value.";
inline constexpr char kPowerHelp[] = "Measured total board power of the selected graphics adapter, including associated circuitry.";
inline constexpr char kCountHelp[] = "Count in the current measured display window.";
inline constexpr char kGpuHelp[] = "Recent valid NR GPU time. Shows — when no measurement is available.";
inline constexpr std::array<Spec,static_cast<size_t>(Id::COUNT)> kSpecs{{
  {Id::FPS,"fps","FPS","FPS",1,"9999.9",kFrameReceiptHelp},
  {Id::FG,"fg_multiplier","FG multiplier","×",1,"9.9",kFgHelp},
  {Id::PCL,"pcl","Latency (PCL)","ms",1,"999.9",kPclReceiptHelp},
  {Id::LOW,"one_percent_low","1% Low","FPS",0,"9999",kLowHelp},
  {Id::P99,"p99_frame_time","P99 frame time","ms",1,"999.9",kP99Help},
  {Id::BOARD_POWER,"board_power","GPU power","W",0,"9999",kPowerHelp},
  {Id::BASE,"base_fps","Base FPS","FPS",1,"9999.9",kFrameReceiptHelp},
  {Id::P50,"p50_frame_time","P50 frame time","ms",1,"999.9","Displayed Frame Time"},
  {Id::P95,"p95_frame_time","P95 frame time","ms",1,"999.9","Displayed Frame Time (P95): 95% of displayed frame intervals are at or below this value."},
  {Id::INTERVAL,"frame_interval","Displayed Frame Time","ms",1,"999.9","Displayed Frame Time"},
  {Id::DISPLAYED,"displayed_frames","Displayed frames","",0,"99999",kCountHelp},
  {Id::GENERATED,"generated_frames","Generated frames","",0,"99999",kCountHelp},
  {Id::REPEATED,"repeated_frames","Repeated frames","",0,"99999",kCountHelp},
  {Id::DISCARDED,"discarded_frames","Discarded frames","",0,"99999",kCountHelp},
  {Id::NR_GPU,"nr_gpu","NR GPU","ms",1,"999.9",kGpuHelp},
  {Id::PASS1,"pass1_gpu","Pass 1 GPU","ms",1,"999.9",kGpuHelp},
  {Id::PASS2,"pass2_gpu","Pass 2 GPU","ms",1,"999.9",kGpuHelp},
  {Id::PASS3,"pass3_gpu","Pass 3 GPU","ms",1,"999.9",kGpuHelp},
  {Id::PASS4,"pass4_gpu","Pass 4 GPU","ms",1,"999.9",kGpuHelp},
}};
inline constexpr std::array<Id,6> kDefaults{Id::FPS,Id::FG,Id::PCL,Id::LOW,Id::P99,Id::BOARD_POWER};
inline const Spec& Describe(Id id) noexcept {return kSpecs[static_cast<size_t>(id)];}
inline const Spec* Find(std::string_view key) noexcept {
  const auto it=std::ranges::find_if(kSpecs,[&](const Spec& s){return s.key==key;});
  return it==kSpecs.end()?nullptr:&*it;
}
struct Reading {
  std::optional<double> value;
  std::array<char,32> text{};
};
struct Snapshot {
  std::array<Reading,kSpecs.size()> readings{};
  presentmon::hardware::Sample power;
  bool os_rate=false;
  bool fg_off=false;
  bool nr_reference=false;
  const Reading& Read(Id id) const noexcept{return readings[static_cast<size_t>(id)];}
  void Set(Id id,std::optional<double> value) noexcept {
    if(value && (!std::isfinite(*value)||*value<0.))value.reset();
    auto& r=readings[static_cast<size_t>(id)];
    if(r.value==value)return;
    r.value=value;r.text={};
    if(value){
      const int precision=id==Id::FG && std::floor(*value)==*value?0:Describe(id).precision;
      std::snprintf(r.text.data(),r.text.size(),"%.*f",precision,*value);
    }
  }
  void Update(const presentmon::Metrics& m,const presentmon::hardware::Sample& sample) noexcept {
    const bool current=m.fresh&&m.attributed&&!m.ambiguous;
    const auto actual=[&](std::optional<double> v){return current?v:std::nullopt;};
    os_rate=current&&!m.hardware_only;
    Set(Id::FPS,actual(m.fps));
    const auto multiplier=m.latest_complete_multiplier
        ?std::optional<double>(*m.latest_complete_multiplier):m.effective_multiplier;
    Set(Id::FG,actual(multiplier));
    Set(Id::PCL,actual(m.pcl_ms));
    Set(Id::LOW,actual(m.one_percent_low));
    Set(Id::P99,actual(m.interval_p99_ms));
    Set(Id::BASE,actual(m.displayed_base_fps));
    Set(Id::P50,actual(m.interval_p50_ms));
    Set(Id::P95,actual(m.interval_p95_ms));
    Set(Id::INTERVAL,actual(m.latest_interval_ms));
    Set(Id::DISPLAYED,actual(m.displayed));
    Set(Id::GENERATED,actual(m.generated));
    Set(Id::REPEATED,actual(m.repeated));
    Set(Id::DISCARDED,actual(m.discarded));
    power=sample;
    Set(Id::BOARD_POWER,presentmon::hardware::CurrentBoardPower(power)
        ? std::optional<double>(power.milliwatts/1000.):std::nullopt);
  }
  void CopyDisplayFrom(const Snapshot& other) noexcept {
    // Raw display/board readings are owned by the current external snapshot.
    // Proven stage GPU time remains owned by the selected NR completion.
    std::copy_n(other.readings.begin(),static_cast<size_t>(Id::NR_GPU),readings.begin());
    power=other.power;os_rate=other.os_rate;
  }
  const char* Label(Id id) const {
    return Tr(Describe(id).label);
  }
  const char* Value(Id id) const {
    const auto& r=Read(id);
    return r.value?r.text.data():id==Id::FG&&fg_off?Tr("Off"):"—";
  }
};

inline const char* PowerState(presentmon::hardware::State state) {
  using S=presentmon::hardware::State;
  switch(state){
    case S::CURRENT:return "Current";
    case S::UNSUPPORTED:return "Unsupported";
    case S::FAILED:return "Board power unavailable";
    case S::STALE:return "Board power sample expired";
    case S::PROTOCOL_UNAVAILABLE:return "Upgrade the monitor collector to read GPU power.";
    case S::ADAPTER_UNKNOWN:return "Graphics adapter not identified";
    default:return "Pending confirmation";
  }
}
inline void InstrumentTooltip(const Snapshot& data,const Spec& spec) {
  if(spec.id==Id::BOARD_POWER) {
    // Detail generation is demand scoped to hover, not a passive HUD frame.
    if(!ItemTooltipVisible())return;
    const auto provider=presentmon::hardware::ProviderName(data.power.provider);
    ItemTooltip("%s\n%s: %s\n%s%s%s",Tr(spec.help),Tr("GPU"),
        data.power.adapter_name[0]?data.power.adapter_name.data():Tr("Unknown"),
        Tr(PowerState(data.power.state)),provider.empty()?"":" · ",provider.empty()?"":provider.data());
  } else if(spec.id==Id::FPS && data.Read(Id::FPS).value) {
    ItemTooltip("%s\n%s",Tr(data.os_rate?"OS FPS":"Hardware-timed FPS"),Tr(spec.help));
  } else {
    ItemTooltip("%s",Tr(spec.id==Id::NR_GPU&&data.nr_reference
        ?"Reference sum of recent stage GPU times, including each stage's shared work once. Not same-frame or FG end-to-end latency.":spec.help));
  }
}

inline float DefaultColumnsMin() {
  const float font=BodyFontSize();
  float min_width=font*3.6f;
  for(Id id:kDefaults){
    const auto& spec=Describe(id);
    float number=0.f,unit=0.f;
    // Prefer the normal 3-by-2 grid when the largest representative values
    // can fit legibly. MeasureCell still uses the larger preferred size and
    // fits each value only as needed; extremely narrow windows remain adaptive.
    {StyleScope scope;scope.FontSize(font*.90f);number=ImGui::CalcTextSize(spec.sample).x;}
    {StyleScope scope;scope.FontSize(SmallFontSize());unit=ImGui::CalcTextSize(spec.unit).x;}
    min_width=(std::max)(min_width,number+unit+font*.25f);
  }
  return min_width;
}

struct CellMeasure {
  ImVec2 label{};
  float number_width=0.f;
  float number_height=0.f;
  float font=0.f;
  float unit_width=0.f;
  float unit_height=0.f;
};
inline CellMeasure MeasureCell(const Spec& spec,std::string_view label,std::string_view reading,
                               bool numeric,float width,float scale=1.f) {
  CellMeasure m;
  const float body=BodyFontSize()*scale, label_font=SmallFontSize()*scale;
  {
    StyleScope scope;scope.FontSize(label_font);
    if(!label.empty())m.label=ImGui::CalcTextSize(label.data(),label.data()+label.size(),false,width);
    if(numeric&&*spec.unit){
      m.unit_width=ImGui::CalcTextSize(spec.unit).x+body*.12f;
      m.unit_height=ImGui::GetTextLineHeight();
    }
  }
  m.font=body*(spec.id==Id::FPS?1.65f:1.43f);
  if(!numeric&&reading!="—")m.font=body;
  {
    StyleScope scope;scope.FontSize(m.font);
    m.number_width=ImGui::CalcTextSize(reading.data(),reading.data()+reading.size()).x;
  }
  if(m.number_width>0.f&&m.number_width+m.unit_width>width){
    m.font=(std::max)(body*.76f,m.font*(std::max)(1.f,width-m.unit_width)/m.number_width);
  }
  {
    StyleScope scope;scope.FontSize(m.font);
    m.number_width=ImGui::CalcTextSize(reading.data(),reading.data()+reading.size()).x;
    m.number_height=ImGui::GetTextLineHeight();
  }
  return m;
}

inline void DrawCell(const Snapshot& data,const Spec& spec,std::string_view label,ImVec2 at,float width,
                     const CellMeasure& m,float label_height,float value_height,float scale=1.f,bool tooltip=true) {
  const auto& theme=CurrentTheme();
  const auto* value=data.Value(spec.id);
  const bool numeric=data.Read(spec.id).value.has_value();
  const float body=BodyFontSize()*scale;
  const float text_gap=body*.14f;
  ImGui::SetCursorPos(at);
  ImGui::BeginGroup();
  if(!label.empty()){
    StyleScope scope;scope.FontSize(SmallFontSize()*scale).Color(ImGuiCol_Text,theme.text_secondary);
    const float x=at.x+(m.label.y<=ImGui::GetTextLineHeight()+1.f?(std::max)(0.f,(width-m.label.x)*.5f):0.f);
    ImGui::SetCursorPos(ImVec2(x,at.y));
    ImGui::PushTextWrapPos(at.x+width);
    ImGui::TextWrapped("%.*s",static_cast<int>(label.size()),label.data());
    ImGui::PopTextWrapPos();
  }
  const float value_top=at.y+label_height+(label_height>0.f?text_gap:0.f);
  const float x=at.x+(std::max)(0.f,(width-m.number_width-m.unit_width)*.5f);
  {
    StyleScope scope;scope.FontSize(m.font).Color(ImGuiCol_Text,numeric?theme.MetricValueColor():theme.text_secondary);
    ImGui::SetCursorPos(ImVec2(x,value_top+value_height-m.number_height));
    ImGui::TextUnformatted(value);
  }
  if(m.unit_width>0.f){
    StyleScope scope;scope.FontSize(SmallFontSize()*scale).Color(ImGuiCol_Text,theme.text_secondary);
    ImGui::SetCursorPos(ImVec2(x+m.number_width+body*.12f,value_top+value_height-m.unit_height-body*.08f));
    ImGui::TextUnformatted(spec.unit);
  }
  ImGui::EndGroup();
  if(tooltip)InstrumentTooltip(data,spec);
}

inline void DrawDefault(const Snapshot& data,float available,bool interactive) {
  const float gap=BodyFontSize()*.90f;
  const float min_width=DefaultColumnsMin();
  const float width=(std::max)(1.f,available);
  const int columns=width>=min_width*3.f+gap*2.f?3:width>=min_width*2.f+gap?2:1;
  const float cell=(width-gap*(columns-1))/columns;
  const auto at=ImGui::GetCursorPos();
  float y=at.y;
  for(int first=0;first<6;first+=columns){
    const int count=(std::min)(columns,6-first);
    std::array<CellMeasure,3> measures{};
    float label_height=0.f,value_height=0.f;
    for(int i=0;i<count;++i){
      const auto id=kDefaults[first+i];
      measures[i]=MeasureCell(Describe(id),data.Label(id),data.Value(id),data.Read(id).value.has_value(),cell);
      label_height=(std::max)(label_height,measures[i].label.y);
      value_height=(std::max)(value_height,measures[i].number_height);
    }
    const float row_height=label_height+BodyFontSize()*.14f+value_height;
    for(int i=0;i<count;++i){
      const auto id=kDefaults[first+i];
      DrawCell(data,Describe(id),data.Label(id),ImVec2(at.x+(cell+gap)*i,y),cell,
               measures[i],label_height,value_height,1.f,interactive);
    }
    y+=row_height+BodyFontSize()*.38f;
  }
  ImGui::SetCursorPos(ImVec2(at.x,y));
  ImGui::Dummy(ImVec2(width,0.f));
}
}  // namespace instruments
}  // namespace renodx::addons::dlss5::ui
