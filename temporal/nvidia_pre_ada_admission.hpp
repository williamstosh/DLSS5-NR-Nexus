/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Runtime admission for the pre-Ada (RTX 20/30) DLSS-G / Streamline path.
//
// The provider kernel preparation in nvidia_streamline_unlock.hpp makes the
// DLSS-G provider executable and multi-frame capable on sm_75/sm_86, but
// NVIDIA's runtime additionally refuses the adapter before that:
//
//   - NVAPI NvAPI_GPU_GetArchInfo (0xd8265d24) reports the real architecture
//     to the NGX core, the Streamline plugins and the provider;
//   - NGX GetFeatureRequirements reports the adapter unsupported or fails
//     while Streamline starts;
//   - slIsFeatureSupported(kFeatureDLSS_G) reports "no supported adapter" or
//     "adapter not supported".
//
// This header installs Detours hooks only while an armed pre-Ada target is
// active and only answers the runtime's own queries (admission scope or
// runtime module caller). Game-facing capability queries keep the real
// answer. It is included by the addon and the native fixture, not by the
// CPU-only unlock test (which has no Detours dependency). The admission
// sequence follows the public MIT work of mavismmg/MFGAdaUnlock-RenoDx
// (Copyright (c) 2026 ImDreamt); see THIRD_PARTY_NOTICES.md.

#include <windows.h>
#include <dxgi1_4.h>
#include <intrin.h>

#include <detours.h>
#include <nvsdk_ngx_defs.h>
#include <sl.h>
#include <tlhelp32.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "nvidia_streamline_unlock.hpp"

namespace renodx::addons::dlss5::temporal_backend::nvidia_unlock::pre_ada {

namespace detail_unlock = nvidia_unlock::detail;

inline constexpr uint32_t kAdaArchitecture = 0x190;
inline constexpr uint32_t kTuringArchitecture = 0x160;
inline constexpr uint32_t kAdapterUnsupportedBit = 4;  // NVSDK_NGX_FeatureSupportResult_AdapterUnsupported

// ---------------------------------------------------------------- logging
inline void Log(const char* message, bool warning = false) noexcept {
  detail_unlock::PreAdaAdmissionLog(message, warning);
}

template <size_t N>
inline void LogFormat(bool warning, const char* format, const auto&... args) noexcept {
  char text[N]{};
  std::snprintf(text, sizeof(text), format, args...);
  Log(text, warning);
}

// ------------------------------------------------------------ admission scope
inline thread_local int g_admission_depth = 0;

struct AdmissionScope {
  AdmissionScope() noexcept { ++g_admission_depth; }
  ~AdmissionScope() noexcept { --g_admission_depth; }
  AdmissionScope(const AdmissionScope&) = delete;
  AdmissionScope& operator=(const AdmissionScope&) = delete;
};

inline bool InAdmission() noexcept { return g_admission_depth > 0; }

inline bool PreAdaArmed() noexcept {
  return detail_unlock::g_platform.load(std::memory_order_acquire) == detail_unlock::kPlatformPreAda
      && detail_unlock::g_platform_target.load(std::memory_order_acquire) != detail_unlock::kTargetSmNone;
}

// --------------------------------------------------------- Detours helper
inline const uint8_t* FollowCodeJumps(const uint8_t* code) noexcept {
  for (int hop = 0; hop < 4; ++hop) {
    if (!detail_unlock::RangeReadable(code, 6)) break;
    if (code[0] == 0xE9) {
      int32_t offset = 0;
      std::memcpy(&offset, code + 1, sizeof(offset));
      code += 5 + offset;
    } else if (code[0] == 0xEB) {
      code += 2 + static_cast<int8_t>(code[1]);
    } else if (code[0] == 0xFF && code[1] == 0x25) {
      int32_t offset = 0;
      std::memcpy(&offset, code + 2, sizeof(offset));
      const uint8_t* slot = code + 6 + offset;
      if (!detail_unlock::RangeReadable(slot, sizeof(void*))) break;
      void* pointer = nullptr;
      std::memcpy(&pointer, slot, sizeof(pointer));
      code = static_cast<const uint8_t*>(pointer);
    } else {
      break;
    }
  }
  return code;
}

inline bool JumpsIntoSelf(const void* code) noexcept {
  const auto* start = static_cast<const uint8_t*>(code);
  const auto* end = FollowCodeJumps(start);
  if (end == start) return false;
  HMODULE self = nullptr, target = nullptr;
  constexpr DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
  return GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&JumpsIntoSelf), &self) && self != nullptr
      && GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(end), &target) && self == target;
}

struct ThreadCoverage {
  std::vector<HANDLE> handles;
  bool complete = false;
  void Close() noexcept {
    for (HANDLE handle : handles) CloseHandle(handle);
    handles.clear();
  }
  ~ThreadCoverage() { Close(); }
};

inline ThreadCoverage OpenOtherThreads() noexcept {
  ThreadCoverage coverage;
  const DWORD process = GetCurrentProcessId(), self = GetCurrentThreadId();
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return coverage;
  THREADENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  bool found = Thread32First(snapshot, &entry) != FALSE;
  DWORD last_error = found ? ERROR_SUCCESS : GetLastError();
  while (found) {
    if (entry.th32OwnerProcessID == process && entry.th32ThreadID != self) {
      HANDLE handle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE,
                                 entry.th32ThreadID);
      if (handle != nullptr) {
        coverage.handles.push_back(handle);
      } else if (GetLastError() != ERROR_INVALID_PARAMETER) {
        last_error = ERROR_ACCESS_DENIED;
        break;
      }
    }
    entry.dwSize = sizeof(entry);
    found = Thread32Next(snapshot, &entry) != FALSE;
    if (!found) last_error = GetLastError();
  }
  CloseHandle(snapshot);
  coverage.complete = last_error == ERROR_NO_MORE_FILES;
  return coverage;
}

inline std::mutex& DetourMutex() noexcept {
  static std::mutex mutex;
  return mutex;
}

// `target` holds the address to hook and receives the trampoline on success.
inline bool InstallDetour(void** target, void* replacement) noexcept {
  if (target == nullptr || *target == nullptr || replacement == nullptr) return false;
  if (*target == replacement) return false;
  if (JumpsIntoSelf(*target)) return false;
  std::lock_guard lock(DetourMutex());
  if (DetourTransactionBegin() != NO_ERROR) return false;
  ThreadCoverage threads = OpenOtherThreads();
  bool ok = threads.complete;
  for (HANDLE handle : threads.handles) {
    if (DetourUpdateThread(handle) != NO_ERROR) ok = false;
  }
  if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR) ok = false;
  if (ok) ok = DetourAttach(target, replacement) == NO_ERROR;
  if (ok) ok = DetourTransactionCommit() == NO_ERROR;
  else DetourTransactionAbort();
  return ok;
}

// --------------------------------------------------------- caller detection
inline bool RuntimeModulePath(const wchar_t* path) noexcept {
  if (path == nullptr || path[0] == L'\0') return false;
  std::wstring lower(path);
  for (auto& character : lower) {
    if (character >= L'A' && character <= L'Z') character = static_cast<wchar_t>(character - L'A' + L'a');
  }
  if (lower.find(L"\\nvidia\\ngx\\models\\") != std::wstring::npos) return true;
  const size_t slash = lower.find_last_of(L"\\/");
  const std::wstring name = slash == std::wstring::npos ? lower : lower.substr(slash + 1);
  if (name == L"_nvngx.dll" || name == L"nvngx.dll") return true;
  if (name.compare(0, 11, L"nvngx_dlssg") == 0) return true;
  return name.size() > 7 && name.compare(0, 3, L"sl.") == 0 && name.compare(name.size() - 4, 4, L".dll") == 0;
}

inline bool CallerIsRuntime(const void* address) noexcept {
  if (address == nullptr) return false;
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(address), &module) || module == nullptr) return false;
  static SRWLOCK lock = SRWLOCK_INIT;
  static std::vector<std::pair<HMODULE, bool>> verdicts;
  AcquireSRWLockShared(&lock);
  for (const auto& [known, verdict] : verdicts) {
    if (known == module) {
      ReleaseSRWLockShared(&lock);
      return verdict;
    }
  }
  ReleaseSRWLockShared(&lock);
  wchar_t path[MAX_PATH]{};
  const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
  const bool verdict = length != 0 && length < MAX_PATH && RuntimeModulePath(path);
  AcquireSRWLockExclusive(&lock);
  if (verdicts.size() < 64) verdicts.emplace_back(module, verdict);
  ReleaseSRWLockExclusive(&lock);
  return verdict;
}

// ------------------------------------------------- NVAPI architecture answer
struct ArchInfo {
  uint32_t version;
  uint32_t architecture;
  uint32_t implementation;
  uint32_t revision;
};
using GetArchInfoFn = int(__cdecl*)(void* gpu, ArchInfo* info);
inline GetArchInfoFn g_real_arch_info = nullptr;
inline std::atomic_bool g_arch_hooked{false};
inline std::atomic_bool g_arch_installing{false};
inline std::atomic_bool g_arch_tried_with_load{false};
inline std::atomic_bool g_arch_missing_logged{false};

inline int __cdecl HookedArchInfo(void* gpu, ArchInfo* info) {
  const void* caller = _ReturnAddress();
  const auto real = g_real_arch_info;
  if (real == nullptr) return -1;
  const int result = real(gpu, info);
  if (result != 0 || info == nullptr || !PreAdaArmed()) return result;
  if (info->architecture < kTuringArchitecture || info->architecture >= kAdaArchitecture) return result;
  if (!InAdmission() && !CallerIsRuntime(caller)) return result;
  info->architecture = kAdaArchitecture;
  return result;
}

inline void EnsureArchHook(bool may_load) noexcept {
  if (g_arch_hooked.load(std::memory_order_acquire) || !PreAdaArmed()) return;
  if (g_arch_installing.exchange(true, std::memory_order_acq_rel)) return;
  struct Reset {
    ~Reset() { g_arch_installing.store(false, std::memory_order_release); }
  } reset;
  HMODULE nvapi = GetModuleHandleW(L"nvapi64.dll");
  if (nvapi == nullptr) {
    if (!may_load) return;
    nvapi = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (nvapi == nullptr) {
      if (!g_arch_missing_logged.exchange(true)) Log("nvapi64.dll is not available for the architecture answer", true);
      return;
    }
  }
  using QueryFn = void*(__cdecl*)(uint32_t);
  const auto query = reinterpret_cast<QueryFn>(GetProcAddress(nvapi, "nvapi_QueryInterface"));
  void* target = query != nullptr ? query(0xd8265d24) : nullptr;  // NvAPI_GPU_GetArchInfo
  if (target == nullptr) {
    if (!g_arch_missing_logged.exchange(true)) Log("NVAPI architecture query was not found", true);
    return;
  }
  g_real_arch_info = reinterpret_cast<GetArchInfoFn>(target);
  if (InstallDetour(reinterpret_cast<void**>(&g_real_arch_info), reinterpret_cast<void*>(&HookedArchInfo))) {
    g_arch_hooked.store(true, std::memory_order_release);
    detail_unlock::g_pre_ada_arch_hook.store(true, std::memory_order_release);
    detail_unlock::g_generation.fetch_add(1, std::memory_order_release);
    Log("NVAPI architecture answer installed");
  } else {
    Log("NVAPI architecture hook installation failed", true);
  }
}

// ----------------------------------------------------------- Streamline hooks
struct InterposerSlot {
  std::atomic<uintptr_t> module{0};
  void* real_support = nullptr;
  void* real_init = nullptr;
  std::atomic_bool support_hooked{false};
  std::atomic_bool init_hooked{false};
  std::atomic_bool support_retried{false};
};
inline constexpr size_t kInterposerSlots = 8;
inline std::array<InterposerSlot, kInterposerSlots> g_interposers{};
using SupportFn = sl::Result (*)(sl::Feature, const sl::AdapterInfo&);
using InitFn = sl::Result (*)(const sl::Preferences&, uint64_t);

inline bool IsNvidiaAdapter(const sl::AdapterInfo& adapter) noexcept {
  if (adapter.deviceLUID == nullptr || adapter.deviceLUIDSizeInBytes != sizeof(LUID)) {
    return adapter.vkPhysicalDevice != nullptr;
  }
  LUID luid{};
  std::memcpy(&luid, adapter.deviceLUID, sizeof(luid));
  using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
  const HMODULE module = GetModuleHandleW(L"dxgi.dll");
  const auto create = module != nullptr
      ? reinterpret_cast<CreateFactoryFn>(GetProcAddress(module, "CreateDXGIFactory1")) : nullptr;
  if (create == nullptr) return false;
  IDXGIFactory4* factory = nullptr;
  if (FAILED(create(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory))) || factory == nullptr) return false;
  IDXGIAdapter1* found = nullptr;
  const HRESULT listed = factory->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&found));
  bool nvidia = false;
  if (SUCCEEDED(listed) && found != nullptr) {
    DXGI_ADAPTER_DESC1 description{};
    nvidia = SUCCEEDED(found->GetDesc1(&description)) && description.VendorId == 0x10DE;
    found->Release();
  }
  factory->Release();
  return nvidia;
}

template <size_t I>
inline sl::Result HookedSupport(sl::Feature feature, const sl::AdapterInfo& adapter) {
  auto* slot = &g_interposers[I];
  const auto real = reinterpret_cast<SupportFn>(slot->real_support);
  if (real == nullptr) return sl::Result::eErrorNotInitialized;
  const sl::Result native = real(feature, adapter);
  if (!PreAdaArmed() || feature != sl::kFeatureDLSS_G) return native;
  if (native != sl::Result::eErrorNoSupportedAdapterFound && native != sl::Result::eErrorAdapterNotSupported) {
    return native;
  }
  if (!IsNvidiaAdapter(adapter)) return native;
  EnsureArchHook(false);
  sl::Result retried = native;
  {
    AdmissionScope scope;
    retried = real(feature, adapter);
  }
  if (retried == sl::Result::eOk && !slot->support_retried.exchange(true, std::memory_order_acq_rel)) {
    LogFormat<160>(false, "Streamline DLSS-G admission: %d -> ok",
                   static_cast<int>(native));
  }
  return retried;
}

template <size_t I>
inline sl::Result HookedInit(const sl::Preferences& preferences, uint64_t sdk_version) {
  const auto real = reinterpret_cast<InitFn>(g_interposers[I].real_init);
  if (real == nullptr) return sl::Result::eErrorNotInitialized;
  if (!PreAdaArmed()) return real(preferences, sdk_version);
  EnsureArchHook(false);
  AdmissionScope scope;
  return real(preferences, sdk_version);
}

template <size_t I>
inline void InstallInterposerSlot(size_t index, HMODULE module) noexcept {
  if constexpr (I < kInterposerSlots) {
    if (I != index) {
      InstallInterposerSlot<I + 1>(index, module);
      return;
    }
    auto* slot = &g_interposers[I];
    if (!slot->support_hooked.load(std::memory_order_acquire) && slot->real_support != nullptr) {
      if (InstallDetour(&slot->real_support, reinterpret_cast<void*>(&HookedSupport<I>))) {
        slot->support_hooked.store(true, std::memory_order_release);
        detail_unlock::g_pre_ada_support_hooks.fetch_add(1, std::memory_order_relaxed);
        Log("Streamline slIsFeatureSupported admission hook installed");
      }
    }
    if (!slot->init_hooked.load(std::memory_order_acquire) && slot->real_init != nullptr) {
      if (InstallDetour(&slot->real_init, reinterpret_cast<void*>(&HookedInit<I>))) {
        slot->init_hooked.store(true, std::memory_order_release);
        detail_unlock::g_pre_ada_init_hooks.fetch_add(1, std::memory_order_relaxed);
        Log("Streamline slInit admission scope installed");
      }
    }
    detail_unlock::g_generation.fetch_add(1, std::memory_order_release);
  }
}

inline void InstallInterposerHooks(HMODULE module) noexcept {
  if (module == nullptr || !PreAdaArmed()) return;
  const auto base = reinterpret_cast<uintptr_t>(module);
  for (size_t index = 0; index < g_interposers.size(); ++index) {
    auto& slot = g_interposers[index];
    if (slot.module.load(std::memory_order_acquire) == base) {
      // Already claimed: retry any hook that failed before.
      InstallInterposerSlot<0>(index, module);
      return;
    }
  }
  void* support = reinterpret_cast<void*>(GetProcAddress(module, "slIsFeatureSupported"));
  void* init = reinterpret_cast<void*>(GetProcAddress(module, "slInit"));
  if (support == nullptr && init == nullptr) return;
  for (size_t index = 0; index < g_interposers.size(); ++index) {
    auto& slot = g_interposers[index];
    uintptr_t expected = 0;
    if (!slot.module.compare_exchange_strong(expected, base, std::memory_order_acq_rel, std::memory_order_acquire)) {
      continue;
    }
    slot.real_support = support;
    slot.real_init = init;
    slot.support_hooked.store(false, std::memory_order_release);
    slot.init_hooked.store(false, std::memory_order_release);
    slot.support_retried.store(false, std::memory_order_release);
    InstallInterposerSlot<0>(index, module);
    return;
  }
}

// -------------------------------------------------------- NGX requirements
using RequirementsD3DFn = NVSDK_NGX_Result(NVSDK_CONV*)(
    IDXGIAdapter*, const NVSDK_NGX_FeatureDiscoveryInfo*, NVSDK_NGX_FeatureRequirement*);
using RequirementsVulkanFn = NVSDK_NGX_Result(NVSDK_CONV*)(
    void*, void*, const NVSDK_NGX_FeatureDiscoveryInfo*, NVSDK_NGX_FeatureRequirement*);

inline constexpr uint8_t kNgxKindNone = 0, kNgxKindD3D = 1, kNgxKindVulkan = 2;
inline constexpr size_t kNgxHookSlots = 12;

struct NgxHookSlot {
  std::atomic<uintptr_t> module{0};
  const char* name = nullptr;
  uint8_t kind = kNgxKindNone;
  void* real = nullptr;
  std::atomic_bool hooked{false};
};
inline std::array<NgxHookSlot, kNgxHookSlots> g_ngx_hooks{};
inline std::atomic_bool g_requirements_answered{false};
inline std::atomic_bool g_requirements_relaxed{false};
inline std::atomic_bool g_provider_present_cached{false};

inline bool FileExists(const std::wstring& path) noexcept {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline bool ProviderPathPresent() noexcept {
  if (GetModuleHandleW(L"nvngx_dlssg.dll") != nullptr) return true;
  wchar_t exe[32768]{};
  const DWORD exe_length = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
  if (exe_length != 0 && exe_length < std::size(exe)) {
    std::wstring directory(exe, exe_length);
    const size_t slash = directory.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
      directory.resize(slash + 1);
      if (FileExists(directory + L"nvngx_dlssg.dll")) return true;
    }
  }
  wchar_t data[MAX_PATH]{};
  const DWORD data_length = GetEnvironmentVariableW(L"ProgramData", data, MAX_PATH);
  if (data_length == 0 || data_length >= MAX_PATH) return false;
  const std::wstring root = std::wstring(data) + L"\\NVIDIA\\NGX\\models\\dlssg\\versions\\";
  WIN32_FIND_DATAW entry{};
  HANDLE versions = FindFirstFileW((root + L"*").c_str(), &entry);
  if (versions == INVALID_HANDLE_VALUE) return false;
  bool present = false;
  do {
    if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0) continue;
      const std::wstring files = root + entry.cFileName + L"\\files\\";
      WIN32_FIND_DATAW file{};
      HANDLE listing = FindFirstFileW((files + L"*").c_str(), &file);
      if (listing != INVALID_HANDLE_VALUE) {
        do {
          if ((file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            present = true;
            break;
          }
        } while (FindNextFileW(listing, &file));
        FindClose(listing);
      }
      if (present) break;
    }
  } while (FindNextFileW(versions, &entry));
  FindClose(versions);
  return present;
}

inline bool ProviderPresent() noexcept {
  if (g_provider_present_cached.load(std::memory_order_acquire)) return true;
  if (!ProviderPathPresent()) return false;
  g_provider_present_cached.store(true, std::memory_order_release);
  return true;
}

inline NVSDK_NGX_Result AdjustRequirements(NVSDK_NGX_Result result,
    const NVSDK_NGX_FeatureDiscoveryInfo* info, NVSDK_NGX_FeatureRequirement* out,
    const void* caller) noexcept {
  if (!PreAdaArmed() || info == nullptr || info->FeatureID != NVSDK_NGX_Feature_FrameGeneration) return result;
  if (NVSDK_NGX_FAILED(result)) {
    const uint32_t code = static_cast<uint32_t>(result);
    const uint32_t base = code & 0xFFF00000u;
    const bool feature_missing = code == 0xBAD00001u || code == 0xBAD00004u;
    const bool identifier_rejected = code == 0xBAD00005u;
    if (out == nullptr || base != 0xBAD00000u || (!feature_missing && !identifier_rejected)) return result;
    const bool start = InAdmission() || CallerIsRuntime(caller);
    if (!start || !ProviderPresent()) return result;
    *out = {};
    out->FeatureSupported = NVSDK_NGX_FeatureSupportResult_Supported;
    out->MinHWArchitecture = kTuringArchitecture;
    std::snprintf(out->MinOSVersion, sizeof(out->MinOSVersion), "10.0.0");
    if (!g_requirements_answered.exchange(true, std::memory_order_acq_rel)) {
      Log("NGX frame generation requirements answered supported (Turing minimum)");
    }
    return NVSDK_NGX_Result_Success;
  }
  if (out != nullptr) {
    const uint32_t bits = static_cast<uint32_t>(out->FeatureSupported);
    if ((bits & kAdapterUnsupportedBit) != 0) {
      out->FeatureSupported = static_cast<NVSDK_NGX_Feature_Support_Result>(bits & ~kAdapterUnsupportedBit);
      out->MinHWArchitecture = kTuringArchitecture;
      if (!g_requirements_relaxed.exchange(true, std::memory_order_acq_rel)) {
        Log("NGX frame generation requirements: adapter refusal cleared");
      }
    }
  }
  return result;
}

template <size_t I>
inline NVSDK_NGX_Result NVSDK_CONV HookedRequirementsD3D(
    IDXGIAdapter* adapter, const NVSDK_NGX_FeatureDiscoveryInfo* info, NVSDK_NGX_FeatureRequirement* out) {
  const auto real = reinterpret_cast<RequirementsD3DFn>(g_ngx_hooks[I].real);
  if (real == nullptr) return NVSDK_NGX_Result_FAIL_InvalidParameter;
  if (!PreAdaArmed() || info == nullptr || info->FeatureID != NVSDK_NGX_Feature_FrameGeneration) {
    return real(adapter, info, out);
  }
  const void* caller = _ReturnAddress();
  EnsureArchHook(false);
  NVSDK_NGX_Result result;
  {
    AdmissionScope scope;
    result = real(adapter, info, out);
  }
  return AdjustRequirements(result, info, out, caller);
}

template <size_t I>
inline NVSDK_NGX_Result NVSDK_CONV HookedRequirementsVulkan(void* instance, void* physical,
    const NVSDK_NGX_FeatureDiscoveryInfo* info, NVSDK_NGX_FeatureRequirement* out) {
  const auto real = reinterpret_cast<RequirementsVulkanFn>(g_ngx_hooks[I].real);
  if (real == nullptr) return NVSDK_NGX_Result_FAIL_InvalidParameter;
  if (!PreAdaArmed() || info == nullptr || info->FeatureID != NVSDK_NGX_Feature_FrameGeneration) {
    return real(instance, physical, info, out);
  }
  const void* caller = _ReturnAddress();
  EnsureArchHook(false);
  NVSDK_NGX_Result result;
  {
    AdmissionScope scope;
    result = real(instance, physical, info, out);
  }
  return AdjustRequirements(result, info, out, caller);
}

template <size_t I>
inline bool AttachNgxD3DAt(size_t index, void** target) noexcept {
  if constexpr (I < kNgxHookSlots) {
    if (I == index) {
      return InstallDetour(target, reinterpret_cast<void*>(&HookedRequirementsD3D<I>));
    }
    return AttachNgxD3DAt<I + 1>(index, target);
  }
  return false;
}

template <size_t I>
inline bool AttachNgxVulkanAt(size_t index, void** target) noexcept {
  if constexpr (I < kNgxHookSlots) {
    if (I == index) {
      return InstallDetour(target, reinterpret_cast<void*>(&HookedRequirementsVulkan<I>));
    }
    return AttachNgxVulkanAt<I + 1>(index, target);
  }
  return false;
}

inline void InstallNgxExport(HMODULE module, const char* name, uint8_t kind) noexcept {
  const auto base = reinterpret_cast<uintptr_t>(module);
  for (auto& slot : g_ngx_hooks) {
    if (slot.module.load(std::memory_order_acquire) == base && slot.name == name) {
      if (!slot.hooked.load(std::memory_order_acquire) && slot.real != nullptr) {
        const size_t index = static_cast<size_t>(&slot - g_ngx_hooks.data());
        const bool ok = kind == kNgxKindVulkan ? AttachNgxVulkanAt<0>(index, &slot.real)
                                               : AttachNgxD3DAt<0>(index, &slot.real);
        if (ok) {
          slot.hooked.store(true, std::memory_order_release);
          detail_unlock::g_pre_ada_requirements_hooks.fetch_add(1, std::memory_order_relaxed);
          detail_unlock::g_generation.fetch_add(1, std::memory_order_release);
          Log("NGX feature requirements admission hook installed");
        }
      }
      return;
    }
  }
  void* target = reinterpret_cast<void*>(GetProcAddress(module, name));
  if (target == nullptr) return;
  for (size_t index = 0; index < g_ngx_hooks.size(); ++index) {
    auto& slot = g_ngx_hooks[index];
    uintptr_t expected = 0;
    if (!slot.module.compare_exchange_strong(expected, base, std::memory_order_acq_rel, std::memory_order_acquire)) {
      continue;
    }
    slot.name = name;
    slot.kind = kind;
    slot.real = target;
    slot.hooked.store(false, std::memory_order_release);
    const bool ok = kind == kNgxKindVulkan ? AttachNgxVulkanAt<0>(index, &slot.real)
                                           : AttachNgxD3DAt<0>(index, &slot.real);
    if (ok) {
      slot.hooked.store(true, std::memory_order_release);
      detail_unlock::g_pre_ada_requirements_hooks.fetch_add(1, std::memory_order_relaxed);
      detail_unlock::g_generation.fetch_add(1, std::memory_order_release);
      Log("NGX feature requirements admission hook installed");
    } else {
      slot.module.store(0, std::memory_order_release);
      LogFormat<160>(true, "NGX feature requirements hook failed for %s", name);
    }
    return;
  }
}

inline void InstallNgxHooks(HMODULE module) noexcept {
  if (module == nullptr || !PreAdaArmed()) return;
  InstallNgxExport(module, "NVSDK_NGX_D3D11_GetFeatureRequirements", kNgxKindD3D);
  InstallNgxExport(module, "NVSDK_NGX_D3D12_GetFeatureRequirements", kNgxKindD3D);
  InstallNgxExport(module, "NVSDK_NGX_VULKAN_GetFeatureRequirements", kNgxKindVulkan);
}

// ------------------------------------------------------- module load hooks
using LoadLibraryExWFn = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);
using LoadLibraryWFn = HMODULE(WINAPI*)(LPCWSTR);
inline void* g_real_load_library_ex_w = nullptr;
inline void* g_real_load_library_w = nullptr;
inline std::atomic_bool g_load_ex_hooked{false};
inline std::atomic_bool g_load_w_hooked{false};
inline thread_local bool g_in_load_handler = false;

inline std::wstring ModuleFilePath(HMODULE module) noexcept {
  wchar_t short_path[MAX_PATH]{};
  DWORD length = GetModuleFileNameW(module, short_path, static_cast<DWORD>(std::size(short_path)));
  if (length == 0) return {};
  if (length < std::size(short_path)) return std::wstring(short_path, length);
  std::vector<wchar_t> large(32768);
  length = GetModuleFileNameW(module, large.data(), static_cast<DWORD>(large.size()));
  if (length == 0 || length >= large.size()) return {};
  return std::wstring(large.data(), length);
}

inline bool NameIs(const std::wstring& path, const wchar_t* basename) noexcept {
  const size_t slash = path.find_last_of(L"\\/");
  const std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
  if (name.size() != wcslen(basename)) return false;
  for (size_t index = 0; index < name.size(); ++index) {
    wchar_t left = name[index], right = basename[index];
    if (left >= L'A' && left <= L'Z') left = static_cast<wchar_t>(left - L'A' + L'a');
    if (right >= L'A' && right <= L'Z') right = static_cast<wchar_t>(right - L'A' + L'a');
    if (left != right) return false;
  }
  return true;
}

inline void HandleLoadedModule(HMODULE module, const wchar_t* requested_name) noexcept {
  if (module == nullptr || !PreAdaArmed() || g_in_load_handler) return;
  struct Guard {
    bool& flag;
    explicit Guard(bool& value) : flag(value) { flag = true; }
    ~Guard() { flag = false; }
  } guard(g_in_load_handler);
  std::wstring path = ModuleFilePath(module);
  if (path.empty() && requested_name != nullptr) path = requested_name;
  if (path.empty()) return;
  if (NameIs(path, L"sl.interposer.dll")) {
    InstallInterposerHooks(module);
    return;
  }
  if (NameIs(path, L"_nvngx.dll") || NameIs(path, L"nvngx.dll")) {
    InstallNgxHooks(module);
    EnsureArchHook(false);
    return;
  }
  if (NameIs(path, L"nvapi64.dll")) {
    EnsureArchHook(false);
    return;
  }
  if (NameIs(path, L"sl.dlss_g.dll") || detail_unlock::IsPluginPath(path.c_str(), path.size())) {
    detail_unlock::TryPatchPlugin(module, path.c_str(), path.size());
    return;
  }
  if (detail_unlock::IsProviderPath(path.c_str(), path.size())) {
    detail_unlock::TryPatchProvider(module, path.c_str(), path.size());
  }
}

inline HMODULE WINAPI HookedLoadLibraryExW(LPCWSTR file_name, HANDLE file, DWORD flags) {
  const auto real = reinterpret_cast<LoadLibraryExWFn>(g_real_load_library_ex_w);
  const HMODULE module = real != nullptr ? real(file_name, file, flags) : nullptr;
  constexpr DWORD kDataOnly = LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE
      | LOAD_LIBRARY_AS_IMAGE_RESOURCE;
  if (module != nullptr && (flags & kDataOnly) == 0) HandleLoadedModule(module, file_name);
  return module;
}

inline HMODULE WINAPI HookedLoadLibraryW(LPCWSTR file_name) {
  const auto real = reinterpret_cast<LoadLibraryWFn>(g_real_load_library_w);
  const HMODULE module = real != nullptr ? real(file_name) : nullptr;
  if (module != nullptr) HandleLoadedModule(module, file_name);
  return module;
}

inline bool EnsureLoadLibraryHooks() noexcept {
  bool changed = false;
  HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
  if (kernel32 == nullptr) return false;
  if (!g_load_ex_hooked.load(std::memory_order_acquire)) {
    void* target = reinterpret_cast<void*>(GetProcAddress(kernel32, "LoadLibraryExW"));
    if (target != nullptr) {
      g_real_load_library_ex_w = target;
      if (InstallDetour(&g_real_load_library_ex_w, reinterpret_cast<void*>(&HookedLoadLibraryExW))) {
        g_load_ex_hooked.store(true, std::memory_order_release);
        changed = true;
        Log("LoadLibraryExW module admission hook installed");
      }
    }
  }
  if (!g_load_w_hooked.load(std::memory_order_acquire)) {
    void* target = reinterpret_cast<void*>(GetProcAddress(kernel32, "LoadLibraryW"));
    if (target != nullptr) {
      g_real_load_library_w = target;
      if (InstallDetour(&g_real_load_library_w, reinterpret_cast<void*>(&HookedLoadLibraryW))) {
        g_load_w_hooked.store(true, std::memory_order_release);
        changed = true;
        Log("LoadLibraryW module admission hook installed");
      }
    }
  }
  return changed;
}

// --------------------------------------------------------------- uninstall
inline bool DetachOne(void** target, void* replacement) noexcept {
  if (target == nullptr || *target == nullptr || replacement == nullptr) return false;
  std::lock_guard lock(DetourMutex());
  if (DetourTransactionBegin() != NO_ERROR) return false;
  ThreadCoverage threads = OpenOtherThreads();
  bool ok = threads.complete;
  for (HANDLE handle : threads.handles) {
    if (DetourUpdateThread(handle) != NO_ERROR) ok = false;
  }
  if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR) ok = false;
  if (ok) ok = DetourDetach(target, replacement) == NO_ERROR;
  if (ok) ok = DetourTransactionCommit() == NO_ERROR;
  else DetourTransactionAbort();
  return ok;
}

template <size_t I>
inline bool DetachInterposerSupportAt(size_t index, void** target) noexcept {
  if constexpr (I < kInterposerSlots) {
    if (I == index) return DetachOne(target, reinterpret_cast<void*>(&HookedSupport<I>));
    return DetachInterposerSupportAt<I + 1>(index, target);
  }
  return false;
}

template <size_t I>
inline bool DetachInterposerInitAt(size_t index, void** target) noexcept {
  if constexpr (I < kInterposerSlots) {
    if (I == index) return DetachOne(target, reinterpret_cast<void*>(&HookedInit<I>));
    return DetachInterposerInitAt<I + 1>(index, target);
  }
  return false;
}

template <size_t I>
inline bool DetachNgxD3DAt(size_t index, void** target) noexcept {
  if constexpr (I < kNgxHookSlots) {
    if (I == index) return DetachOne(target, reinterpret_cast<void*>(&HookedRequirementsD3D<I>));
    return DetachNgxD3DAt<I + 1>(index, target);
  }
  return false;
}

template <size_t I>
inline bool DetachNgxVulkanAt(size_t index, void** target) noexcept {
  if constexpr (I < kNgxHookSlots) {
    if (I == index) return DetachOne(target, reinterpret_cast<void*>(&HookedRequirementsVulkan<I>));
    return DetachNgxVulkanAt<I + 1>(index, target);
  }
  return false;
}

// Explicit add-on unload only. Provider/plugin image edits stay in memory as
// documented process-lifetime edits; the entry-point hooks must not outlive
// this module.
// Runs under the loader lock from the unlock module's unload notification:
// only atomics and plain stores, no loader or heap calls. A module mapped
// again at this base is claimed and hooked anew by the LoadLibrary hook.
inline void OnModuleUnloaded(uintptr_t base) noexcept {
  if (base == 0) return;
  const auto decrement = [](std::atomic_uint32_t& value) noexcept {
    uint32_t current = value.load(std::memory_order_relaxed);
    while (current != 0 && !value.compare_exchange_weak(current, current - 1,
                                                        std::memory_order_acq_rel)) {
    }
  };
  for (auto& slot : g_interposers) {
    if (slot.module.load(std::memory_order_acquire) != base) continue;
    if (slot.support_hooked.exchange(false, std::memory_order_acq_rel)) {
      decrement(detail_unlock::g_pre_ada_support_hooks);
    }
    if (slot.init_hooked.exchange(false, std::memory_order_acq_rel)) {
      decrement(detail_unlock::g_pre_ada_init_hooks);
    }
    slot.support_retried.store(false, std::memory_order_release);
    slot.real_support = nullptr;
    slot.real_init = nullptr;
    slot.module.store(0, std::memory_order_release);
  }
  for (auto& slot : g_ngx_hooks) {
    if (slot.module.load(std::memory_order_acquire) != base) continue;
    if (slot.hooked.exchange(false, std::memory_order_acq_rel)) {
      decrement(detail_unlock::g_pre_ada_requirements_hooks);
    }
    slot.name = nullptr;
    slot.kind = kNgxKindNone;
    slot.real = nullptr;
    slot.module.store(0, std::memory_order_release);
  }
  detail_unlock::g_generation.fetch_add(1, std::memory_order_release);
}

inline void Uninstall() noexcept {
  detail_unlock::g_unload_sink.store(nullptr, std::memory_order_release);
  g_in_load_handler = true;
  for (size_t index = 0; index < g_ngx_hooks.size(); ++index) {
    auto& slot = g_ngx_hooks[index];
    if (slot.hooked.load(std::memory_order_acquire) && slot.real != nullptr) {
      const bool ok = slot.kind == kNgxKindVulkan ? DetachNgxVulkanAt<0>(index, &slot.real)
                                                   : DetachNgxD3DAt<0>(index, &slot.real);
      if (!ok) LogFormat<128>(true, "NGX requirements hook %llu detach failed",
                              static_cast<unsigned long long>(index));
    }
    slot.hooked.store(false, std::memory_order_release);
    slot.module.store(0, std::memory_order_release);
    slot.name = nullptr;
    slot.kind = kNgxKindNone;
    slot.real = nullptr;
  }
  for (size_t index = 0; index < g_interposers.size(); ++index) {
    auto& slot = g_interposers[index];
    if (slot.support_hooked.load(std::memory_order_acquire) && slot.real_support != nullptr) {
      DetachInterposerSupportAt<0>(index, &slot.real_support);
    }
    if (slot.init_hooked.load(std::memory_order_acquire) && slot.real_init != nullptr) {
      DetachInterposerInitAt<0>(index, &slot.real_init);
    }
    slot.support_hooked.store(false, std::memory_order_release);
    slot.init_hooked.store(false, std::memory_order_release);
    slot.support_retried.store(false, std::memory_order_release);
    slot.module.store(0, std::memory_order_release);
    slot.real_support = nullptr;
    slot.real_init = nullptr;
  }
  if (g_arch_hooked.load(std::memory_order_acquire) && g_real_arch_info != nullptr) {
    DetachOne(reinterpret_cast<void**>(&g_real_arch_info), reinterpret_cast<void*>(&HookedArchInfo));
  }
  g_arch_hooked.store(false, std::memory_order_release);
  g_real_arch_info = nullptr;
  if (g_load_ex_hooked.load(std::memory_order_acquire) && g_real_load_library_ex_w != nullptr) {
    DetachOne(&g_real_load_library_ex_w, reinterpret_cast<void*>(&HookedLoadLibraryExW));
  }
  if (g_load_w_hooked.load(std::memory_order_acquire) && g_real_load_library_w != nullptr) {
    DetachOne(&g_real_load_library_w, reinterpret_cast<void*>(&HookedLoadLibraryW));
  }
  g_load_ex_hooked.store(false, std::memory_order_release);
  g_load_w_hooked.store(false, std::memory_order_release);
  g_real_load_library_ex_w = nullptr;
  g_real_load_library_w = nullptr;
  detail_unlock::g_pre_ada_arch_hook.store(false, std::memory_order_release);
  detail_unlock::g_pre_ada_support_hooks.store(0, std::memory_order_relaxed);
  detail_unlock::g_pre_ada_requirements_hooks.store(0, std::memory_order_relaxed);
  detail_unlock::g_pre_ada_init_hooks.store(0, std::memory_order_relaxed);
  detail_unlock::g_generation.fetch_add(1, std::memory_order_release);
  g_in_load_handler = false;
}

// -------------------------------------------------------------- entry points
// Idempotent: installs every admission hook for the armed target and retries
// any installation that failed earlier. Returns true when a new hook attached.
inline bool Arm(uint8_t target_sm) noexcept {
  if (target_sm != detail_unlock::kTargetSmTuring && target_sm != detail_unlock::kTargetSmAmpere) return false;
  if (!PreAdaArmed()) return false;
  detail_unlock::g_unload_sink.store(&OnModuleUnloaded, std::memory_order_release);
  mfgunlock::ampere::architecture::Configure(target_sm == detail_unlock::kTargetSmTuring
      ? mfgunlock::ampere::Architecture::kTuring : mfgunlock::ampere::Architecture::kAmpere);
  bool changed = EnsureLoadLibraryHooks();
  const bool arch_before = g_arch_hooked.load(std::memory_order_acquire);
  EnsureArchHook(true);
  if (!arch_before && g_arch_hooked.load(std::memory_order_acquire)) changed = true;
  const auto support_before = detail_unlock::g_pre_ada_support_hooks.load(std::memory_order_relaxed);
  const auto init_before = detail_unlock::g_pre_ada_init_hooks.load(std::memory_order_relaxed);
  const auto requirements_before = detail_unlock::g_pre_ada_requirements_hooks.load(std::memory_order_relaxed);
  if (HMODULE interposer = GetModuleHandleW(L"sl.interposer.dll")) InstallInterposerHooks(interposer);
  for (const wchar_t* name : {L"_nvngx.dll", L"nvngx.dll"}) {
    if (HMODULE ngx = GetModuleHandleW(name)) InstallNgxHooks(ngx);
  }
  if (detail_unlock::g_pre_ada_support_hooks.load(std::memory_order_relaxed) != support_before
      || detail_unlock::g_pre_ada_init_hooks.load(std::memory_order_relaxed) != init_before
      || detail_unlock::g_pre_ada_requirements_hooks.load(std::memory_order_relaxed) != requirements_before) {
    changed = true;
  }
  if (changed) detail_unlock::g_generation.fetch_add(1, std::memory_order_release);
  return changed;
}

// Called from the addon's refresh path to retry a failed installation and
// prepare modules that were already loaded before the hooks went in.
inline void EnsureInstalled() noexcept {
  if (!PreAdaArmed()) return;
  const bool changed = Arm(detail_unlock::g_platform_target.load(std::memory_order_acquire));
  if (changed) detail_unlock::ScanLoadedModules();
}

}  // namespace renodx::addons::dlss5::temporal_backend::nvidia_unlock::pre_ada
