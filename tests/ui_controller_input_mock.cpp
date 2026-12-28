/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
// Deterministic nonneutral XInput samples, exported only from this fixture.
#include <windows.h>
#include <Xinput.h>
extern "C" {
__declspec(noinline) DWORD WINAPI FixtureState(DWORD index, XINPUT_STATE* state) {
  if (index >= 2) return ERROR_DEVICE_NOT_CONNECTED;
  if (!state) return ERROR_BAD_ARGUMENTS;
  *state = {};
  state->dwPacketNumber = 101 + index;
  state->Gamepad.wButtons = (index == 0 ? XINPUT_GAMEPAD_A : XINPUT_GAMEPAD_B);
  state->Gamepad.sThumbLX = 22000;
  state->Gamepad.sThumbRY = -24000;
  state->Gamepad.bLeftTrigger = 180;
  return ERROR_SUCCESS;
}
DWORD WINAPI XInputGetStateEx(DWORD index, XINPUT_STATE* state) {
  auto result = FixtureState(index, state);
  // Force the genuine nested API path rather than tail-calling.
  if (result == ERROR_SUCCESS) SetLastError(0);
  return result;
}
__declspec(noinline) DWORD WINAPI FixtureKey(DWORD index, DWORD reserved, PXINPUT_KEYSTROKE key) {
  if (index >= 2) return ERROR_DEVICE_NOT_CONNECTED;
  if (reserved || !key) return ERROR_BAD_ARGUMENTS;
  *key = {};
  key->VirtualKey = (index == 0 ? VK_PAD_A : VK_PAD_B);
  key->Flags = XINPUT_KEYSTROKE_KEYDOWN;
  key->UserIndex = static_cast<BYTE>(index);
  return ERROR_SUCCESS;
}
__declspec(dllexport) BOOL TrustedHostRead(DWORD index, XINPUT_STATE* state) {
  return FixtureState(index, state) == ERROR_SUCCESS;
}
}
