// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <evntrace.h>
#include <objbase.h>

#include <cstddef>
#include <string>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

namespace renodx::addons::dlss5::presentmon::ownership {

inline std::wstring Token(const GUID& id) {
  wchar_t text[40]{};
  if (!StringFromGUID2(id, text, ARRAYSIZE(text))) return {};
  return text;
}

inline std::wstring Name(DWORD target, DWORD child, const GUID& id) {
  return L"NRNexus.PM." + std::to_wstring(target) + L"." + std::to_wstring(child) + L"." + Token(id);
}

// A realtime ETW logger can outlive its controller process. The subscription owner
// minted this GUID before launching the child; do not stop a reused name or any peer.
inline void Retire(DWORD target, DWORD child, const GUID& id) {
  if (!child || IsEqualGUID(id, GUID{})) return;
  struct Properties {
    EVENT_TRACE_PROPERTIES trace{};
    wchar_t names[2048]{};
  } properties;
  properties.trace.Wnode.BufferSize = sizeof(properties);
  properties.trace.LoggerNameOffset = offsetof(Properties, names);
  const auto name = Name(target, child, id);
  if (ControlTraceW(0, name.c_str(), &properties.trace, EVENT_TRACE_CONTROL_QUERY) == ERROR_SUCCESS
      && IsEqualGUID(properties.trace.Wnode.Guid, id)) {
    ControlTraceW(0, name.c_str(), &properties.trace, EVENT_TRACE_CONTROL_STOP);
  }
}

}  // namespace renodx::addons::dlss5::presentmon::ownership
