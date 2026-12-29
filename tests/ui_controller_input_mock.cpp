/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
// Deterministic nonneutral XInput samples, exported only from this fixture.
#include <windows.h>
#include <Xinput.h>
namespace {
struct Pad {
  bool connected = true;
  WORD buttons;
  BYTE left = 180, right = 0;
  DWORD packet;
  WORD key = 0;
};
Pad pads[] = {{.buttons=XINPUT_GAMEPAD_A, .packet=101}, {.buttons=XINPUT_GAMEPAD_B, .packet=102}};
}
extern "C" {
__declspec(dllexport) void SetFixturePad(DWORD index, WORD buttons, BYTE left, BYTE right, BOOL connected) {
  if (index >= 2) return;
  auto& pad = pads[index];
  pad.buttons = buttons;
  pad.left = left;
  pad.right = right;
  pad.connected = connected != FALSE;
  ++pad.packet;
}
__declspec(dllexport) void SetFixtureKey(DWORD index, WORD key) {
  if (index < 2) pads[index].key = key;
}
__declspec(noinline) DWORD WINAPI FixtureState(DWORD index, XINPUT_STATE* state) {
  if (index >= 2 || !pads[index].connected) return ERROR_DEVICE_NOT_CONNECTED;
  if (!state) return ERROR_BAD_ARGUMENTS;
  const auto& pad = pads[index];
  *state = {};
  state->dwPacketNumber = pad.packet;
  state->Gamepad.wButtons = pad.buttons;
  state->Gamepad.sThumbLX = 22000;
  state->Gamepad.sThumbRY = -24000;
  state->Gamepad.bLeftTrigger = pad.left;
  state->Gamepad.bRightTrigger = pad.right;
  return ERROR_SUCCESS;
}
DWORD WINAPI XInputGetStateEx(DWORD index, XINPUT_STATE* state) {
  auto result = FixtureState(index, state);
  // Force the genuine nested API path rather than tail-calling.
  if (result == ERROR_SUCCESS) SetLastError(0);
  return result;
}
__declspec(noinline) DWORD WINAPI FixtureKey(DWORD index, DWORD reserved, PXINPUT_KEYSTROKE key) {
  if (index >= 2 || !pads[index].connected) return ERROR_DEVICE_NOT_CONNECTED;
  if (reserved || !key) return ERROR_BAD_ARGUMENTS;
  *key = {};
  key->VirtualKey = (pads[index].key ? pads[index].key : index == 0 ? VK_PAD_A : VK_PAD_B);
  key->Flags = XINPUT_KEYSTROKE_KEYDOWN;
  key->UserIndex = static_cast<BYTE>(index);
  return ERROR_SUCCESS;
}
__declspec(dllexport) BOOL TrustedHostRead(DWORD index, XINPUT_STATE* state) {
  return FixtureState(index, state) == ERROR_SUCCESS;
}
}
