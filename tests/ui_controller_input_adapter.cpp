/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
// Compile the production controller adapter as a separate module. Substitute
// only the physical device API for this isolated fixture.
#include <windows.h>
#include <Xinput.h>
#include "ui/controller.hpp"
namespace pad = renodx::addons::dlss5::ui::controller;
namespace guard = renodx::addons::dlss5::detour_guard;
namespace {
pad::MenuInput chord_probe;
}
extern "C" {
__declspec(dllexport) void FixtureChordReset() { chord_probe = {}; }
__declspec(dllexport) void FixtureChordBeginBinding() {
  chord_probe.binding_capture = true;
  chord_probe.capture_released = false;
  chord_probe.captured = 0;
}
__declspec(dllexport) BOOL FixtureChordValid(uint32_t bits) { return pad::ValidChord(bits); }
__declspec(dllexport) void FixtureChordPoll(DWORD slot, uint32_t binding, uint32_t* result) {
  const auto raw = pad::xinput::Read(pad::xinput::addon_module, pad::xinput::host_module, slot);
  const auto sample = chord_probe.input.ChordSample(raw);
  const auto edges = chord_probe.input.Update(sample, binding);
  chord_probe.RecordBinding(sample);
  result[0] = sample.buttons;
  result[1] = edges.toggle;
  result[2] = chord_probe.binding_ready.value_or(0u);
  result[3] = edges.pressed;
}

__declspec(dllexport) void FixtureReadActive(uint64_t now,uint32_t* result) {
  const auto chosen=pad::xinput::ReadActive(pad::xinput::addon_module,pad::xinput::host_module,now);
  result[0]=chosen.sample.connected?chosen.sample.index+1:0;
  result[1]=chosen.sample.buttons;
  result[2]=chosen.switched_existing;
  result[3]=chosen.previous.buttons;
}
__declspec(dllexport) void FixtureSwapConfirmBack(BOOL swap) { pad::swap_confirm_back = swap != FALSE; }
__declspec(dllexport) void FixtureBindAction(size_t action, uint32_t chord) {
  if (action < pad::feature_chords.size()) pad::feature_chords[action] = chord;
}
__declspec(dllexport) void FixtureShortcuts(DWORD slot, const uint32_t* bindings, uint32_t* result) {
  pad::ShortcutBindings current{};
  std::copy_n(bindings, current.size(), current.begin());
  const auto sample = chord_probe.input.ChordSample(pad::xinput::Read(pad::xinput::addon_module, pad::xinput::host_module, slot));
  const auto edges = chord_probe.input.Update(sample, current);
  result[0] = edges.action ? static_cast<uint32_t>(*edges.action + 1) : 0;
  result[1] = edges.chord_buttons;
  result[2] = edges.pressed;
  result[3] = edges.used;
}

__declspec(dllexport) BOOL FixtureIdentityCases() {
  namespace dev=pad::devices;
  const dev::HardwareId sony{true,0x054c,0x09cc,0},xbox{true,0x045e,0x0b13,0};
  const dev::HardwareId joy{true,0x057e,0x2008,0},virtual_xbox{true,0x28de,0x11ff,0};
  std::array<dev::HardwareId,XUSER_MAX_COUNT> ids{sony,xbox,joy,virtual_xbox};
  std::array<bool,XUSER_MAX_COUNT> connected{true,true,true,true};
  std::vector<dev::Record> records{{sony,"s","physical_sony",true},{xbox,"x","physical_xbox",true},
      {joy,"j","physical_joy",true},{virtual_xbox,"v","steam_virtual",false}};
  namespace gi=GameInput::v4;
  gi::GameInputGamepadInfo supported{};
  supported.supportedLayout = gi::GameInputGamepadPaddleLeft1|gi::GameInputGamepadPaddleRight2|gi::GameInputGamepadLeftTriggerButton|gi::GameInputGamepadC;
  supported.viewButtonLabel = gi::GameInputLabelShare;
  bool ok=dev::SupportedExtended(supported,gi::GameInputSystemButtonShare|gi::GameInputSystemButtonGuide)==
      (pad::kPaddleLeft1|pad::kPaddleRight2|pad::kSystemGuide|pad::kGamepadC)
      &&dev::MapExtended(gi::GameInputGamepadPaddleRight1|gi::GameInputGamepadLeftThumbstickUp,gi::GameInputSystemButtonShare)==
      (pad::kPaddleRight1|pad::kSystemShare);
  ok &= dev::MapExtended(gi::GameInputGamepadC,0)==pad::kGamepadC;
  XINPUT_STATE reserved{}; reserved.Gamepad.wButtons=static_cast<WORD>(pad::kGamepadC|XINPUT_GAMEPAD_A);
  ok &= pad::FromState(0,reserved).buttons==XINPUT_GAMEPAD_A;
  const dev::HardwareId switch1{true,0x057e,0x2009,0},switch2{true,0x057e,0x2069,0};
  ok &= dev::IdentifyModel(switch2)==dev::Model::SWITCH2_PRO&&dev::ModelStyle(dev::IdentifyModel(switch2))==6
      &&dev::IdentifyModel(switch1)==dev::Model::SWITCH_PRO&&dev::ModelStyle(dev::IdentifyModel(switch1))==3;
  pad::InputState extension_input; pad::ShortcutBindings ext_bindings{};
  ext_bindings[0]=pad::kPaddleLeft1|XINPUT_GAMEPAD_A;
  ext_bindings[1]=pad::kGamepadC|XINPUT_GAMEPAD_DPAD_UP;
  extension_input.Update({.connected=true,.index=0},ext_bindings);
  const auto extension_edge=extension_input.Update({.connected=true,.index=0,.buttons=ext_bindings[0]},ext_bindings);
  ok &= extension_edge.action==0 && extension_edge.chord_buttons==ext_bindings[0]
      && !extension_input.Update({.connected=true,.index=0,.buttons=ext_bindings[0]},ext_bindings).action;
  extension_input.Update({.connected=true,.index=0},ext_bindings);
  const auto c_edge=extension_input.Update({.connected=true,.index=0,.buttons=ext_bindings[1]},ext_bindings);
  ok &= c_edge.action==1&&c_edge.chord_buttons==ext_bindings[1];
  ok &= dev::IdentifyModel(sony)==dev::Model::PS4&&dev::ModelStyle(dev::IdentifyModel(sony))==5&&dev::ModelStyle(dev::IdentifyModel(xbox))==1
      &&dev::ModelStyle(dev::IdentifyModel(joy))==4&&dev::IdentifyModel(virtual_xbox)==dev::Model::UNKNOWN;
  ok &= dev::UniqueInstance(ids,connected,0,records)=="physical_sony";
  ok &= dev::UniqueInstance(ids,connected,1,records)=="physical_xbox";
  ok &= dev::UniqueInstance(ids,connected,3,records).empty();
  ids[1]=sony;
  ok &= dev::UniqueInstance(ids,connected,0,records).empty();
  ids[1]={};
  ok &= dev::UniqueInstance(ids,connected,0,records).empty();
  connected[1]=false;records.push_back({sony,"other","other_physical_sony",true});
  ok &= dev::UniqueInstance(ids,connected,0,records).empty();
  records.pop_back();records.push_back({sony,"second_interface","physical_sony",true});
  ok &= dev::UniqueInstance(ids,connected,0,records)=="physical_sony";
  const auto global=pad::icon_style.exchange(0);
  dev::detected_style=2;dev::ApplyPreference({4,1});
  ok &= pad::EffectiveIconStyle()==4&&pad::EffectiveSwapConfirmBack();
  pad::icon_style=1;ok &= pad::EffectiveIconStyle()==1;
  pad::icon_style=global;dev::detected_style=1;dev::ApplyPreference({});
  return ok;
}
__declspec(dllexport) int FixtureDevMode() {
#ifdef NR_NEXUS_DEV_CONTROL
  return 1;
#else
  return 0;
#endif
}
__declspec(dllexport) BOOL InitMockInput(HMODULE addon, HMODULE hardware) {
  pad::xinput::reader_module = nullptr;
  pad::xinput::attempted_reader = true;
  pad::xinput::read_state = reinterpret_cast<pad::xinput::StateFn>(GetProcAddress(hardware, "XInputGetState"));
  pad::xinput::addon_module = addon;
  pad::xinput::host_module = hardware;
  return pad::xinput::read_state != nullptr;
}
__declspec(dllexport) BOOL AddonRead(DWORD index, XINPUT_STATE* state) {
  // Exercise both native reader and state normalization.
  auto sample = pad::xinput::Read(pad::xinput::addon_module, pad::xinput::host_module, index);
  if (!sample.connected) return FALSE;
  *state = {};
  state->Gamepad.wButtons = static_cast<WORD>(sample.buttons);
  state->Gamepad.sThumbLX = static_cast<SHORT>(sample.lx * 32767.f + 0.5f);
  state->Gamepad.sThumbRY = static_cast<SHORT>(sample.ry * 32768.f - 0.5f);
  state->Gamepad.bLeftTrigger = static_cast<BYTE>(sample.lt * 255.f + 0.5f);
  return TRUE;
}
__declspec(dllexport) BOOL MenuCapture(int slot) {
  pad::xinput::Capture(slot < 0 ? std::nullopt : std::optional<DWORD>(static_cast<DWORD>(slot)), GetTickCount64());
  return pad::xinput::Captured();
}
__declspec(dllexport) BOOL MenuCaptureAt(int slot, uint64_t now) {
  pad::xinput::Capture(slot < 0 ? std::nullopt : std::optional<DWORD>(static_cast<DWORD>(slot)), now);
  return pad::xinput::Captured();
}
__declspec(dllexport) void FixtureNativeNavigation(int slot, uint32_t blocked) {
  pad::xinput::native_nav_slot = slot;
  pad::xinput::native_nav_block_buttons = blocked;
}
__declspec(dllexport) void FixtureHandoff(DWORD slot, uint32_t buttons, uint32_t consumed) {
  const auto sample = pad::Sample{.connected = true, .index = slot, .buttons = buttons};
  pad::state.ObserveHandoff(sample);
  pad::state.input.Update(sample, pad::kDefaultChord);
  pad::state.ConsumeHandoff(consumed);
  pad::state.PublishHandoff();
}
__declspec(dllexport) BOOL FixtureTransactionBegin() {
  return DetourTransactionBegin() == NO_ERROR;
}
__declspec(dllexport) BOOL FixtureTransactionAbort() {
  return DetourTransactionAbort() == NO_ERROR;
}
__declspec(dllexport) int Shutdown() {
  int failed = 0;
  pad::xinput::Shutdown(false, [&](guard::Removal r) {
    if (r != guard::Removal::kDetached && r != guard::Removal::kForgotten) ++failed;
  });
  return failed;
}
}
