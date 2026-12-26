/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <dxgi1_4.h>
#include <psapi.h>

#include <algorithm>
#include <cstdint>
#include <type_traits>

namespace renodx::addons::dlss5::bridge {

// Capture the application's actual range at the source. A 64-bit observer
// querying WOW64 would otherwise also see the native process address space.
struct AddressSpace {
  uint64_t end = 0;  // Exclusive, including the source's Windows address restrictions.
  uint32_t begin = 0;
  uint16_t pointer_bits = 0;
  enum : uint16_t { IMAGE_KNOWN = 1, LARGE_ADDRESS_AWARE = 2 };
  uint16_t flags = 0;
};

struct ProcessMemory {
  uint64_t total_bytes = 0;
  uint64_t free_bytes = 0;
  uint64_t largest_free_bytes = 0;  // Largest MEM_FREE interval, before allocation alignment.
  uint64_t private_commit_bytes = 0;
  uint64_t working_set_bytes = 0;
  uint64_t committed_bytes = 0;  // MEM_COMMIT regions, including shared mappings.
  uint32_t free_regions = 0;
  uint32_t fragmentation_permille = 0;  // 1 - largest free region / total free.
  uint32_t pid = 0;
  enum : uint32_t { COUNTERS = 1, ADDRESS_SPACE = 2, FRAGMENTATION = 4 };
  uint32_t valid = 0;
};

struct GpuMemory {
  uint64_t local_usage = 0;
  uint64_t local_budget = 0;
  uint64_t nonlocal_usage = 0;
  uint64_t nonlocal_budget = 0;
  uint32_t pid = 0;
  enum : uint32_t { LOCAL = 1, NONLOCAL = 2 };
  uint32_t valid = 0;
};

static_assert(std::is_trivially_copyable_v<AddressSpace> && sizeof(AddressSpace) == 16);
static_assert(std::is_trivially_copyable_v<ProcessMemory> && sizeof(ProcessMemory) == 64);
static_assert(std::is_trivially_copyable_v<GpuMemory> && sizeof(GpuMemory) == 40);

inline AddressSpace CurrentAddressSpace() {
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  AddressSpace space{
      .end = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(info.lpMaximumApplicationAddress)) + 1,
      .begin = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(info.lpMinimumApplicationAddress)),
      .pointer_bits = sizeof(void*) * 8,
  };
  // Read only this process's loaded image. An unavailable header does not
  // invalidate the address range or require opening the game executable.
  const auto* image = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
  IMAGE_DOS_HEADER dos{};
  if (image == nullptr || !ReadProcessMemory(GetCurrentProcess(), image, &dos, sizeof(dos), nullptr)
      || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos))
      || reinterpret_cast<uintptr_t>(image) + static_cast<uint64_t>(dos.e_lfanew) + sizeof(IMAGE_NT_HEADERS) > space.end) {
    return space;
  }
  IMAGE_NT_HEADERS nt{};
  if (ReadProcessMemory(GetCurrentProcess(), image + dos.e_lfanew, &nt, sizeof(nt), nullptr)
      && nt.Signature == IMAGE_NT_SIGNATURE && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR_MAGIC) {
    space.flags = AddressSpace::IMAGE_KNOWN;
    if ((nt.FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0) {
      space.flags |= AddressSpace::LARGE_ADDRESS_AWARE;
    }
  }
  return space;
}

// Low-frequency worker only. QUERY_INFORMATION suffices for the VA walk;
// never read source memory or use the game render thread to scan its VADs.
inline ProcessMemory SampleProcessMemory(HANDLE process, const AddressSpace& space) {
  ProcessMemory result{.pid = GetProcessId(process)};
  if (result.pid == 0) return result;
  PROCESS_MEMORY_COUNTERS_EX counters{.cb = sizeof(counters)};
  if (GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
    result.private_commit_bytes = counters.PrivateUsage;
    result.working_set_bytes = counters.WorkingSetSize;
    result.valid |= ProcessMemory::COUNTERS;
  }

  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  if ((space.pointer_bits != 32 && space.pointer_bits != 64) || space.pointer_bits > sizeof(void*) * 8
      || (space.pointer_bits == 32 && space.end > (1ull << 32))
      || space.begin != reinterpret_cast<uintptr_t>(info.lpMinimumApplicationAddress)
      || space.end <= space.begin || space.end - 1 > reinterpret_cast<uintptr_t>(info.lpMaximumApplicationAddress)) {
    return result;
  }

  auto snapshot = result;
  for (uint64_t cursor = space.begin; cursor < space.end;) {
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQueryEx(process, reinterpret_cast<const void*>(static_cast<uintptr_t>(cursor)), &region, sizeof(region))) {
      return result;
    }
    const uint64_t base = reinterpret_cast<uintptr_t>(region.BaseAddress);
    if (base > cursor || region.RegionSize <= cursor - base) return result;
    const auto bytes = (std::min)(space.end - cursor, region.RegionSize - (cursor - base));
    if (region.State == MEM_FREE) {
      snapshot.free_bytes += bytes;
      snapshot.largest_free_bytes = (std::max)(snapshot.largest_free_bytes, bytes);
      ++snapshot.free_regions;
    } else if (region.State == MEM_COMMIT) {
      snapshot.committed_bytes += bytes;
    }
    cursor += bytes;
  }
  snapshot.total_bytes = space.end - space.begin;
  snapshot.valid |= ProcessMemory::ADDRESS_SPACE;
  if (snapshot.free_bytes != 0) {
    snapshot.fragmentation_permille = static_cast<uint32_t>(
        (snapshot.free_bytes - snapshot.largest_free_bytes) * 1000 / snapshot.free_bytes);
    snapshot.valid |= ProcessMemory::FRAGMENTATION;
  }
  return snapshot;
}

// DXGI reports only the calling process on this adapter/node. Never use
// the carrier's budget as an estimate for the game, even on the same LUID.
inline GpuMemory SampleGpuMemory(IDXGIAdapter3* adapter, uint32_t node = 0) {
  GpuMemory result{.pid = GetCurrentProcessId()};
  if (adapter == nullptr) return result;
  DXGI_QUERY_VIDEO_MEMORY_INFO info{};
  if (SUCCEEDED(adapter->QueryVideoMemoryInfo(node, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
    result.local_usage = info.CurrentUsage;
    result.local_budget = info.Budget;
    result.valid |= GpuMemory::LOCAL;
  }
  if (SUCCEEDED(adapter->QueryVideoMemoryInfo(node, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info))) {
    result.nonlocal_usage = info.CurrentUsage;
    result.nonlocal_budget = info.Budget;
    result.valid |= GpuMemory::NONLOCAL;
  }
  return result;
}

}  // namespace renodx::addons::dlss5::bridge
