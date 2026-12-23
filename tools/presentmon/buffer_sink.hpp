#pragma once
#include <guiddef.h>
// Called on the Windows ProcessTrace thread, after each completed ETW buffer.
struct PMTraceSession;  // The upstream session header is unguarded; this callback crosses translation units.
namespace nexus {
extern GUID session_guid;
void OnBuffer(PMTraceSession& session);
}
