/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Forced include only in the second, isolated mock DLL. No test window is
// created. All policy, Vulkan dispatch and generation code remains unchanged.
#include <windows.h>
#undef GetWindowLongPtrW
#define GetWindowLongPtrW(window, key) 0
#define GetWindowThreadProcessId(window, pid) (*(pid) = GetCurrentProcessId(), 1u)
#define GetAncestor(window, flag) (window)
