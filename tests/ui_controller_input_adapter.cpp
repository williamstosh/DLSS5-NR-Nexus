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
