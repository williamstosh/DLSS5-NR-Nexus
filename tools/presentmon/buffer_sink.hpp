#pragma once
// Called on the Windows ProcessTrace thread, after each completed ETW buffer.
struct PMTraceSession;  // The upstream session header is unguarded; this callback crosses translation units.
namespace nexus {
void OnBuffer(PMTraceSession& session);
}
