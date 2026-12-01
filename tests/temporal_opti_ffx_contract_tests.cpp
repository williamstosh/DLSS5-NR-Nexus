/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <intrin.h>
#include <windows.h>
#include <include/reshade.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>

#include <ffx_api/ffx_framegeneration.h>
#include "temporal/opti_ffx.hpp"

namespace {
namespace opti = renodx::addons::dlss5::temporal_backend::opti_ffx;
namespace xefg = renodx::addons::dlss5::fg::xefg;
using Enable = int32_t (*)(void*, uint32_t);
using Invoke = int32_t (*)(Enable, void*, uint32_t);
uint32_t observed = 0, enabled_value = 0;
void* caller = nullptr;
opti::internal::MemoryUsage input_reply;

uint32_t QueryInput(void**, opti::internal::Header* header) {
  *reinterpret_cast<opti::internal::QueryMemory*>(header)->memory = input_reply;
  return 0;
}

int32_t RealEnable(void*, uint32_t enabled) {
  enabled_value = enabled;
  caller = _ReturnAddress();
  return 31;
}
int32_t ObservedEnable(void*, uint32_t) {
  ++observed;
  return 47;
}
static_assert(sizeof(opti::internal::Header) == sizeof(ffxApiHeader));
static_assert(offsetof(opti::internal::Header, next) == offsetof(ffxApiHeader, pNext));
static_assert(sizeof(opti::internal::MemoryUsage) == sizeof(FfxApiEffectMemoryUsage));
static_assert(sizeof(opti::internal::QueryMemory) == sizeof(ffxQueryDescFrameGenerationGetGPUMemoryUsage));
static_assert(offsetof(opti::internal::QueryMemory, memory) == offsetof(ffxQueryDescFrameGenerationGetGPUMemoryUsage, gpuMemoryUsageFrameGeneration));
}  // namespace

int wmain(int count, wchar_t** arguments) {
  if (count != 2)
    return 2;
  const auto library = LoadLibraryExW(arguments[1], nullptr,
                                      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (library == nullptr)
    return 3;
  const auto invoke =
      reinterpret_cast<Invoke>(GetProcAddress(library, "InvokeSdkEnable"));
  void* original = reinterpret_cast<void*>(&RealEnable);
  const auto forward =
      reinterpret_cast<Enable>(xefg::internal::CreateSdkEnableDispatch(
          &original, reinterpret_cast<void*>(&ObservedEnable)));
  if (invoke == nullptr || forward == nullptr)
    return 4;
  void* handle = reinterpret_cast<void*>(uintptr_t{19});
  if (invoke(forward, handle, 1) != 47 || observed != 1)
    return 5;
  xefg::internal::source_temporal_sdk_context =
      reinterpret_cast<uintptr_t>(handle);
  if (invoke(forward, reinterpret_cast<void*>(uintptr_t{20}), 1) != 47 || observed != 2)
    return 6;
  if (invoke(forward, handle, 0x12345678u) != 31 || enabled_value != 0x12345678u || observed != 2)
    return 7;
  HMODULE actual_caller = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(caller), &actual_caller)
      || actual_caller != library)
    return 8;
  if (invoke(forward, handle, 0) != 47 || observed != 3)
    return 9;
  xefg::internal::source_temporal_sdk_context = 0;
  if (invoke(forward, handle, 0) != 47 || observed != 4)
    return 10;
  if (opti::internal::ReadPublicFfxTable(library, arguments[1])) return 14;
  const auto entry = reinterpret_cast<void*>(invoke);
  const opti::internal::PublicFfxTable loader{.opti = library,
      .opti_entries = {entry, entry, entry, entry, entry}};
  auto split = loader;
  split.library = GetModuleHandleW(nullptr);
  if (!opti::internal::SameOptiPublicEntries(loader, split)) return 15;
  split.opti_entries.back() = reinterpret_cast<void*>(&QueryInput);
  if (opti::internal::SameOptiPublicEntries(loader, split)) return 16;
  split = loader;
  split.opti = GetModuleHandleW(nullptr);
  if (opti::internal::SameOptiPublicEntries(loader, split)) return 17;
  FreeLibrary(library);
  opti::internal::state.installed = true;
  opti::internal::state.query = QueryInput;
  input_reply = {.total = 32768, .aliasable = 32768};
  if (!opti::UsesPublicFfxInput()) return 11;
  input_reply.total = 4096;
  if (opti::UsesPublicFfxInput()) return 12;
  input_reply = {.total = 32768, .aliasable = 4096};
  if (opti::UsesPublicFfxInput()) return 13;
  opti::internal::state.installed = false;
  opti::internal::state.query = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr uint32_t dev = 1;
#else
  constexpr uint32_t dev = 0;
#endif
  std::cout << "PASS temporal opti ffx evidence=CPU+MOCK cases=12 dev=" << dev << '\n';
  return 0;
}
