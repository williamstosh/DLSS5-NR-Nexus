/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 * Kenney Input Prompts (CC0 1.0) exact source vectors and Nexus hand-drawn alternative.
 * https://kenney.nl/assets/input-prompts
 */
#pragma once
#include "controller_buttons.hpp"
#include "controller_kenney_geometry.hpp"
#include <atomic>
#include <algorithm>
#include <array>
#include <iterator>

namespace renodx::addons::dlss5::ui::controller {

inline std::atomic_uint32_t glyph_theme{0};  // Kenney by default, Nexus hand-drawn alternative.

struct GlyphColors {
  ImU32 ink;
  ImU32 outline;
};
struct ChordGlyph {
  uint32_t buttons = 0;
  uint32_t style = 0;
  explicit operator bool() const { return buttons != 0; }
};

inline float ButtonGlyphWidth(uint32_t button, float height) {
  if(button&(kPaddleLeft1|kPaddleLeft2|kPaddleRight1|kPaddleRight2|kSystemGuide|kSystemShare))return height*1.45f;
  if (button == XINPUT_GAMEPAD_LEFT_SHOULDER || button == XINPUT_GAMEPAD_RIGHT_SHOULDER
      || button == kLeftTrigger || button == kRightTrigger) return height * 1.12f;
  return height;
}

// The letters are actual thin geometry rather than a new font/texture.
inline void DrawGlyphLegend(ImDrawList* draw, ImVec2 center, float size, std::string_view legend, ImU32 color) {
  if(legend.empty()) return;
  const float w = size * .62f, gap = size * .18f;
  const float total = w * legend.size() + gap * (legend.size() - 1);
  float x = center.x - total * .5f;
  for (char c : legend) {
    const auto at = [&](float px, float py) { return ImVec2(x + w*px, center.y + (py-.5f)*size); };
    const auto line = [&](float a,float b,float d,float e) {
      draw->AddLine(at(a,b),at(d,e),color,(std::max)(.65f,size*.115f));
    };
    switch (c) {
      case 'A': line(.04f,1,.5f,0); line(.5f,0,.96f,1); line(.23f,.62f,.77f,.62f); break;
      case 'B': line(.08f,0,.08f,1); line(.08f,0,.63f,0); line(.63f,0,.9f,.20f);
        line(.9f,.20f,.9f,.30f); line(.9f,.30f,.63f,.48f); line(.08f,.48f,.63f,.48f);
        line(.63f,.48f,1,.68f); line(1,.68f,1,.80f); line(1,.8f,.7f,1); line(.7f,1,.08f,1); break;
      case 'C': line(.92f,.08f,.30f,0); line(.30f,0,.08f,.24f); line(.08f,.24f,.08f,.76f); line(.08f,.76f,.30f,1); line(.30f,1,.92f,.92f); break;
      case 'X': line(.06f,0,.94f,1); line(.94f,0,.06f,1); break;
      case 'Y': line(.06f,0,.5f,.52f); line(.94f,0,.5f,.52f); line(.5f,.52f,.5f,1); break;
      case 'L': line(.12f,0,.12f,1); line(.12f,1,.92f,1); break;
      case 'R': line(.10f,0,.10f,1); line(.1f,0,.62f,0); line(.62f,0,.90f,.20f);
        line(.90f,.20f,.90f,.36f); line(.9f,.36f,.62f,.52f); line(.62f,.52f,.10f,.52f); line(.48f,.52f,.94f,1); break;
      case 'T': line(.02f,0,.98f,0); line(.5f,0,.5f,1); break;
      case 'P': line(.10f,0,.10f,1); line(.10f,0,.65f,0); line(.65f,0,.92f,.20f);
        line(.92f,.20f,.65f,.47f); line(.65f,.47f,.10f,.47f); break;
      case 'G': line(.9f,.1f,.30f,0);line(.30f,0,.08f,.28f);line(.08f,.28f,.08f,.75f);
        line(.08f,.75f,.30f,1);line(.30f,1,.9f,.9f);line(.9f,.9f,.9f,.52f);line(.9f,.52f,.50f,.52f);break;
      case '4': line(.72f,0,.10f,.64f);line(.10f,.64f,.94f,.64f);line(.72f,0,.72f,1);break;
      case 'S': line(.94f,0,.25f,0); line(.25f,0,.06f,.22f); line(.06f,.22f,.20f,.42f);
        line(.20f,.42f,.82f,.58f); line(.82f,.58f,.96f,.76f); line(.96f,.76f,.75f,1); line(.75f,1,.06f,1); break;
      case 'Z': line(.06f,0,.94f,0); line(.94f,0,.06f,1); line(.06f,1,.94f,1); break;
      case '1': line(.22f,.18f,.5f,0); line(.5f,0,.5f,1); line(.20f,1,.82f,1); break;
      case '2': line(.10f,.18f,.34f,0); line(.34f,0,.70f,0); line(.70f,0,.92f,.20f);
        line(.92f,.20f,.82f,.40f); line(.82f,.4f,.10f,1); line(.10f,1,.94f,1); break;
      case '3': line(.08f,0,.94f,0); line(.94f,0,.52f,.44f); line(.52f,.44f,.86f,.48f);
        line(.86f,.48f,.96f,.75f); line(.96f,.75f,.73f,1); line(.73f,1,.08f,1); break;
    }
    x += w + gap;
  }
}

inline void DrawNexusButtonGlyph(ImDrawList* draw, ImVec2 at, float h, uint32_t button,
                            uint32_t style, const GlyphColors& colors) {
  const float w = ButtonGlyphWidth(button,h);
  const float stroke = (std::max)(.75f,h*.065f);
  const auto pos = [&](float x,float y) { return ImVec2(at.x+w*x,at.y+h*y); };
  const auto line = [&](float a,float b,float c,float d) { draw->AddLine(pos(a,b),pos(c,d),colors.ink,stroke); };
  const auto outline = [&](float x,float y,float r) { draw->AddCircle(pos(x,y),h*r,colors.outline,24,stroke); };
  const bool face = button & (XINPUT_GAMEPAD_A|XINPUT_GAMEPAD_B|XINPUT_GAMEPAD_X|XINPUT_GAMEPAD_Y);
  const bool shoulder = button == XINPUT_GAMEPAD_LEFT_SHOULDER || button == XINPUT_GAMEPAD_RIGHT_SHOULDER;
  const bool trigger = button == kLeftTrigger || button == kRightTrigger;
  const bool stick = button == XINPUT_GAMEPAD_LEFT_THUMB || button == XINPUT_GAMEPAD_RIGHT_THUMB;
  if(button&kExtendedButtons){
    // Named paddle positions are the public API labels, not a guessed
    // top/bottom physical Elite mapping. Use compact, shared outlined chips.
    const std::string_view label=button==kSystemGuide?"G":button==kSystemShare?"SH":ButtonName(button,style);
    draw->AddRect(pos(.04f,.15f),pos(.96f,.85f),colors.outline,h*.13f,0,stroke);
    if(button==kSystemShare){
      draw->AddLine(pos(.5f,.32f),pos(.5f,.64f),colors.ink,stroke);
      draw->AddLine(pos(.5f,.32f),pos(.34f,.48f),colors.ink,stroke);
      draw->AddLine(pos(.5f,.32f),pos(.66f,.48f),colors.ink,stroke);
      draw->AddLine(pos(.31f,.66f),pos(.69f,.66f),colors.ink,stroke);
    }else DrawGlyphLegend(draw,pos(.5f,.5f),h*.40f,label,colors.ink);
    return;
  }
  if (face) {
    outline(.5f,.5f,.455f);
    if (IsPlayStationStyle(style)) {
      switch (button) {
        case XINPUT_GAMEPAD_A: line(.30f,.30f,.70f,.70f); line(.30f,.70f,.70f,.30f); break;
        case XINPUT_GAMEPAD_B: draw->AddCircle(pos(.5f,.5f),h*.235f,colors.ink,22,stroke); break;
        case XINPUT_GAMEPAD_X: draw->AddRect(pos(.29f,.29f),pos(.71f,.71f),colors.ink,0.f,0,stroke); break;
        case XINPUT_GAMEPAD_Y: draw->AddTriangle(pos(.5f,.23f),pos(.25f,.73f),pos(.75f,.73f),colors.ink,stroke); break;
      }
    } else DrawGlyphLegend(draw,pos(.5f,.5f),h*.50f,ButtonName(button,style),colors.ink);
    return;
  }
  if (shoulder || trigger) {
    const auto legend=ButtonName(button,style);
    if (trigger) {
      // The white-outline trigger has a rounded cap and a sloped lower edge.
      const bool left=button==kLeftTrigger;
      const auto p=[&](float x,float y){return pos(left ? x : 1.f-x,y);};
      const ImVec2 cap[]{p(.16f,.08f),p(.86f,.08f),p(.94f,.18f),p(.94f,.65f),p(.84f,.83f),
          p(.70f,.92f),p(.16f,.92f),p(.07f,.83f),p(.07f,.17f)};
      draw->AddPolyline(cap,static_cast<int>(std::size(cap)),colors.outline,ImDrawFlags_Closed,stroke);
    } else if (IsPlayStationStyle(style)) {
      draw->AddRect(pos(.17f,.08f),pos(.83f,.92f),colors.outline,h*.25f,0,stroke);
    } else {
      draw->AddRect(pos(.06f,.21f),pos(.94f,.79f),colors.outline,h*.12f,0,stroke);
    }
    DrawGlyphLegend(draw,pos(.5f,.50f),h*(shoulder && !IsPlayStationStyle(style) ? .36f : .45f),legend,colors.ink);
    return;
  }
  if (stick) {
    outline(.5f,.5f,.455f);
    const bool left=button==XINPUT_GAMEPAD_LEFT_THUMB;
    DrawGlyphLegend(draw,pos(.5f,.5f),h*.42f,
        IsPlayStationStyle(style) ? (left?"L3":"R3") : IsNintendoStyle(style) ? (left?"L":"R") : (left?"LS":"RS"), colors.ink);
    return;
  }
  if (button==XINPUT_GAMEPAD_START || button==XINPUT_GAMEPAD_BACK) {
    if (IsNintendoStyle(style)) {
      outline(.5f,.5f,.455f);
      line(.25f,.5f,.75f,.5f);
      if (button==XINPUT_GAMEPAD_START) line(.5f,.25f,.5f,.75f);
    } else if (IsPlayStationStyle(style)) {
      // DualShock Share / DualSense Create use the left utility position;
      // Options uses the right one. Neither implies another hardware input.
      draw->AddRect(pos(.14f,.12f),pos(.86f,.88f),colors.outline,h*.27f,0,stroke);
      if (button==XINPUT_GAMEPAD_START) {
        line(.30f,.32f,.70f,.32f); line(.30f,.50f,.70f,.50f); line(.30f,.68f,.70f,.68f);
      } else if(style==5){
        line(.30f,.40f,.70f,.40f); line(.30f,.60f,.70f,.60f);
      } else {
        line(.31f,.30f,.41f,.44f); line(.50f,.24f,.50f,.44f); line(.69f,.30f,.59f,.44f);
        line(.30f,.66f,.70f,.66f);
      }
    } else {
      outline(.5f,.5f,.455f);
      if (button==XINPUT_GAMEPAD_START) {
        line(.27f,.31f,.73f,.31f); line(.27f,.50f,.73f,.50f); line(.27f,.69f,.73f,.69f);
      } else {
        line(.25f,.25f,.62f,.25f); line(.25f,.25f,.25f,.61f);
        line(.25f,.61f,.40f,.61f); line(.62f,.25f,.62f,.40f);
        draw->AddRect(pos(.40f,.40f),pos(.75f,.75f),colors.ink,0.f,0,stroke);
      }
    }
    return;
  }
  // The four direction buttons are visually distinct on DualShock/DualSense
  // and Joy-Con; the ordinary Xbox/Switch pad uses one cross.
  const std::array<uint32_t,4> directions{
      XINPUT_GAMEPAD_DPAD_UP,XINPUT_GAMEPAD_DPAD_RIGHT,XINPUT_GAMEPAD_DPAD_DOWN,XINPUT_GAMEPAD_DPAD_LEFT};
  if (IsPlayStationStyle(style) || style==4) {
    for (size_t i=0;i<directions.size();++i) {
      const std::array<float,4> xs{.50f,.80f,.50f,.20f}, ys{.20f,.50f,.80f,.50f};
      const auto center=pos(xs[i],ys[i]);
      if (style==4) {
        if(button==directions[i]) draw->AddCircleFilled(center,h*.125f,colors.ink,16);
        else draw->AddCircle(center,h*.125f,colors.outline,16,stroke);
      } else {
        const auto rotate=[&](float x,float y) {
          for (size_t j=0;j<i;++j) {const float old=x;x=-y;y=old;}
          return ImVec2(center.x+x*h,center.y+y*h);
        };
        const ImVec2 key[]{rotate(-.105f,-.10f),rotate(.105f,-.10f),rotate(.105f,.055f),
            rotate(0,.16f),rotate(-.105f,.055f)};
        if(button==directions[i]) draw->AddConvexPolyFilled(key,static_cast<int>(std::size(key)),colors.ink);
        else draw->AddPolyline(key,static_cast<int>(std::size(key)),colors.outline,ImDrawFlags_Closed,stroke);
      }
    }
  } else {
    const ImVec2 cross[]{pos(.35f,.07f),pos(.65f,.07f),pos(.65f,.35f),pos(.93f,.35f),
        pos(.93f,.65f),pos(.65f,.65f),pos(.65f,.93f),pos(.35f,.93f),pos(.35f,.65f),pos(.07f,.65f),
        pos(.07f,.35f),pos(.35f,.35f)};
    draw->AddPolyline(cross,static_cast<int>(std::size(cross)),colors.outline,ImDrawFlags_Closed,stroke);
    switch(button){
      case XINPUT_GAMEPAD_DPAD_UP: draw->AddRectFilled(pos(.35f,.07f),pos(.65f,.35f),colors.ink); break;
      case XINPUT_GAMEPAD_DPAD_DOWN: draw->AddRectFilled(pos(.35f,.65f),pos(.65f,.93f),colors.ink); break;
      case XINPUT_GAMEPAD_DPAD_LEFT: draw->AddRectFilled(pos(.07f,.35f),pos(.35f,.65f),colors.ink); break;
      case XINPUT_GAMEPAD_DPAD_RIGHT: draw->AddRectFilled(pos(.65f,.35f),pos(.93f,.65f),colors.ink); break;
    }
  }
}
// Physical position order matches the original SVG atlas. The off-line
// conversion preserves filled paths and holes at source precision.
inline const kenney::Icon* KenneyButton(uint32_t button, uint32_t style) {
  constexpr std::array<uint32_t,16> physical{XINPUT_GAMEPAD_Y,XINPUT_GAMEPAD_B,XINPUT_GAMEPAD_A,XINPUT_GAMEPAD_X,
      XINPUT_GAMEPAD_DPAD_UP,XINPUT_GAMEPAD_DPAD_RIGHT,XINPUT_GAMEPAD_DPAD_DOWN,XINPUT_GAMEPAD_DPAD_LEFT,
      XINPUT_GAMEPAD_LEFT_SHOULDER,XINPUT_GAMEPAD_RIGHT_SHOULDER,kLeftTrigger,kRightTrigger,
      XINPUT_GAMEPAD_LEFT_THUMB,XINPUT_GAMEPAD_RIGHT_THUMB,XINPUT_GAMEPAD_BACK,XINPUT_GAMEPAD_START};
  const auto found=std::ranges::find(physical,button);
  if(found==physical.end())return nullptr;
  const auto row=style==6?2:style>=2&&style<=5?style-1:0;
  return &kenney::styles[row][static_cast<size_t>(found-physical.begin())];
}
inline void DrawButtonGlyph(ImDrawList* draw, ImVec2 at, float h, uint32_t button,
                            uint32_t style, const GlyphColors& colors) {
  if((button&kExtendedButtons)||glyph_theme.load(std::memory_order_relaxed)!=0){
    DrawNexusButtonGlyph(draw,at,h,button,style,colors);return;
  }
  const auto* icon=KenneyButton(button,style);
  if(!icon)return;
  const ImVec2 center(at.x+ButtonGlyphWidth(button,h)*.5f,at.y+h*.5f);
  const float scale=h*.94f/32768.f;
  const ImVec2 uv=ImGui::GetFontTexUvWhitePixel();
  // Use only ImDrawList primitives exported by the bundled ReShade ABI.
  // A degenerate fourth corner represents each triangle without private buffers.
  const int triangles=static_cast<int>(icon->count/3);
  draw->PrimReserve(triangles*6,triangles*4);
  const auto point=[&](const kenney::Point& p){return ImVec2(center.x+scale*p.x,center.y+scale*p.y);};
  for(size_t i=0;i<icon->count;i+=3){
    const auto a=point(icon->points[i]),b=point(icon->points[i+1]),c=point(icon->points[i+2]);
    draw->PrimQuadUV(a,b,c,c,uv,uv,uv,uv,colors.ink);
  }
}
// Whole-controller geometry uses the original 64×64 SVG coordinate system.
// Hole centers below are the actual official silhouette's face/stick centers.
struct ControllerArtworkLayout {
  size_t mesh;
  float face_x, face_y, face_dx, face_dy, face_size;
  ImVec2 left_stick, right_stick;
};
inline constexpr ControllerArtworkLayout kControllerArtwork[] = {
    {0,45,27,4,4,4,{18.5f,25.5f},{37.5f,34.5f}}, // Xbox 360
    {1,43,27,4,4,4,{20.5f,25.5f},{36,34}},       // Xbox One
    {2,43,25,4,4,4,{20.5f,23.5f},{36,32}},       // Xbox Series
    {3,46.5f,26.5f,3,3,3,{24,32},{40,32}},      // DualShock 4
    {4,46.5f,26.5f,3,3,3,{25,32},{39,32}},      // DualSense
    {5,45,25,4,3,4,{19,24},{38,32}},            // Switch Pro
    {6,0,0,0,0,0,{32,22},{0,0}},                // Joy-Con L
    {7,32,22,4,4,4,{0,0},{32,42}},              // Joy-Con R
    {8,45,22,4,4,4,{19,22},{45,42}},            // paired Joy-Con
    {9,45,25,4,3,4,{19,24},{38,32}},            // Switch 2 Pro
};
inline void DrawControllerArtwork(size_t model, uint32_t style, ImU32 body, ImU32 text, ImU32 accent,
                                  uint32_t confirm, uint32_t active_binding) {
  const auto& layout = kControllerArtwork[model];
  const auto& artwork = kenney::controllers[layout.mesh];
  const bool single = model == 6 || model == 7;
  const float available = ImGui::GetContentRegionAvail().x;
  const float font = ImGui::GetFontSize();
  const float scale = (std::min)((std::min)(available, font * 15.f) / (artwork.right - artwork.left),
                                font * 10.f / (artwork.bottom - artwork.top));
  if (scale <= 0.f) return;
  const float width = (artwork.right - artwork.left) * scale;
  const float height = (artwork.bottom - artwork.top) * scale;
  const float top = single ? 0.f : font * 1.35f;
  const auto start = ImGui::GetCursorScreenPos();
  const ImVec2 origin(start.x + (available - width) * .5f, start.y + top);
  const auto position = [&](float x,float y) {
    return ImVec2(origin.x + (x - artwork.left) * scale, origin.y + (y - artwork.top) * scale);
  };
  auto* draw = ImGui::GetWindowDrawList();
  const auto uv = ImGui::GetFontTexUvWhitePixel();
  const auto& mesh = artwork.icon;
  const auto point = [&](const kenney::Point& p) {
    return position(32.f + p.x / 512.f, 32.f + p.y / 512.f);
  };
  const int triangles = static_cast<int>(mesh.count / 3);
  draw->PrimReserve(triangles * 6, triangles * 4);
  for (size_t i = 0; i < mesh.count; i += 3) {
    const auto a = point(mesh.points[i]), b = point(mesh.points[i + 1]), c = point(mesh.points[i + 2]);
    draw->PrimQuadUV(a,b,c,c,uv,uv,uv,uv,body);
  }
  const auto glyph = [&](ImVec2 center,uint32_t button,float h) {
    if (h <= 0.f) return;
    const auto ink = (button == confirm || (active_binding & button)) ? accent : text;
    DrawButtonGlyph(draw, ImVec2(center.x - ButtonGlyphWidth(button,h)*.5f,center.y-h*.5f),
                    h,button,style,{ink,ink});
  };
  if (layout.face_size > 0.f) {
    const float h = layout.face_size * scale * .84f;
    glyph(position(layout.face_x,layout.face_y-layout.face_dy),XINPUT_GAMEPAD_Y,h);
    glyph(position(layout.face_x-layout.face_dx,layout.face_y),XINPUT_GAMEPAD_X,h);
    glyph(position(layout.face_x+layout.face_dx,layout.face_y),XINPUT_GAMEPAD_B,h);
    glyph(position(layout.face_x,layout.face_y+layout.face_dy),XINPUT_GAMEPAD_A,h);
  }
  if (!single && layout.left_stick.x > 0.f) {
    glyph(position(layout.left_stick.x,layout.left_stick.y),XINPUT_GAMEPAD_LEFT_THUMB,4.6f*scale);
  }
  if (!single && layout.right_stick.x > 0.f) {
    glyph(position(layout.right_stick.x,layout.right_stick.y),XINPUT_GAMEPAD_RIGHT_THUMB,4.6f*scale);
  }
  if (!single) {
    const float y = start.y + font * .55f;
    glyph(ImVec2(origin.x+width*.13f,y),kLeftTrigger,font*.93f);
    glyph(ImVec2(origin.x+width*.29f,y),XINPUT_GAMEPAD_LEFT_SHOULDER,font*.93f);
    glyph(ImVec2(origin.x+width*.71f,y),XINPUT_GAMEPAD_RIGHT_SHOULDER,font*.93f);
    glyph(ImVec2(origin.x+width*.87f,y),kRightTrigger,font*.93f);
  }
  ImGui::Dummy(ImVec2(available, top + height + font*.20f));
}

inline float ChordGlyphWidth(uint32_t buttons,float height) {
  float width=0.f;
  for(uint32_t bit=1;bit<=kLastButton;bit<<=1) {
    if(!(buttons&bit)||!(kButtons&bit)) continue;
    if(width>0.f) width+=height*.48f;
    width+=ButtonGlyphWidth(bit,height);
  }
  return width;
}
inline void DrawChordGlyphs(ImDrawList* draw,ImVec2 at,uint32_t buttons,uint32_t style,float height,const GlyphColors& colors) {
  float x=at.x;
  for(uint32_t bit=1;bit<=kLastButton;bit<<=1) {
    if(!(buttons&bit)||!(kButtons&bit)) continue;
    if(x!=at.x) {
      const float mx=x+height*.24f,y=at.y+height*.5f,arm=height*.10f;
      const float stroke=(std::max)(.75f,height*.065f);
      draw->AddLine(ImVec2(mx-arm,y),ImVec2(mx+arm,y),colors.ink,stroke);
      draw->AddLine(ImVec2(mx,y-arm),ImVec2(mx,y+arm),colors.ink,stroke);
      x+=height*.48f;
    }
    DrawButtonGlyph(draw,ImVec2(x,at.y),height,bit,style,colors);
    x+=ButtonGlyphWidth(bit,height);
  }
}
}  // namespace renodx::addons::dlss5::ui::controller
