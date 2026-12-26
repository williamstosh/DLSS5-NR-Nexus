/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <psapi.h>
#if defined(_M_X64)
#include <intrin.h>
#endif

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace renodx::addons::dlss5::bridge::wgl_host {

// Limit the call boundary to ordinary, resolved Win32 imports on the source.
// No instruction patching, no system-wide registration, no delayed imports,
// and no chaining onto third-party replacements.
class Imports {
 public:
  // Diagnostic for an import that was present but could not be bound. A
  // later lookup for an optional function must not erase that information.
  const char* Rejection() const noexcept { return rejection_; }

  template <typename Function>
  bool Attach(HMODULE owner, const char* library, const char* name, Function original,
              Function replacement) noexcept {
    if (!owner || !original || !replacement || count_ == std::size(slots_)) return false;
    auto* location = Find(owner, library, name);
    if (!location) return false;
    Slot slot{owner, location, std::bit_cast<void*>(original), std::bit_cast<void*>(replacement)};
    if (const char* reason = Replace(slot, slot.original, slot.replacement)) {
      rejection_ = reason;
      return false;
    }
    slots_[count_++] = slot;
    return true;
  }

  static bool Binds(HMODULE owner, const char* library, const char* name, HMODULE module) noexcept {
    if (!owner || !module) return false;
    const auto target = GetProcAddress(module, name);
    const auto* location = Find(owner, library, name);
    return target && location && !std::memcmp(location, &target, sizeof(target));
  }

  void Detach() noexcept {
    while (count_) {
      const auto& slot = slots_[--count_];
      Replace(slot, slot.replacement, slot.original);
    }
  }

 private:
  struct Slot {
    HMODULE owner;
    BYTE* location;
    void* original;
    void* replacement;
  };

  static BYTE* Find(HMODULE owner, const char* library, const char* name) noexcept {
    MODULEINFO info{};
    if (!K32GetModuleInformation(GetCurrentProcess(), owner, &info, sizeof(info))) return nullptr;
    const auto* base = reinterpret_cast<const BYTE*>(owner);
    const auto read = [&]<typename T>(DWORD rva) -> const T* {
      if (rva > info.SizeOfImage || sizeof(T) > info.SizeOfImage - rva || rva % alignof(T)) return nullptr;
      return reinterpret_cast<const T*>(base + rva);
    };
    const auto matches = [&](DWORD rva, const char* expected) {
      const size_t length = std::strlen(expected) + 1;
      return rva < info.SizeOfImage && length <= info.SizeOfImage - rva &&
             _strnicmp(reinterpret_cast<const char*>(base + rva), expected, length) == 0;
    };
    const auto* dos = read.template operator()<IMAGE_DOS_HEADER>(0);
    if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return nullptr;
    const auto* nt = read.template operator()<IMAGE_NT_HEADERS>(static_cast<DWORD>(dos->e_lfanew));
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC ||
        nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) return nullptr;
    const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress || directory.VirtualAddress > info.SizeOfImage ||
        directory.Size > info.SizeOfImage - directory.VirtualAddress) return nullptr;
    const auto* table = read.template operator()<IMAGE_IMPORT_DESCRIPTOR>(directory.VirtualAddress);
    if (!table) return nullptr;
    for (size_t index = 0; index < directory.Size / sizeof(*table) && table[index].Name; ++index) {
      const auto& entry = table[index];
      if (!matches(entry.Name, library) || !entry.FirstThunk || !entry.OriginalFirstThunk) continue;
      // Some PE32+ linkers place both arrays on DWORD rather than QWORD
      // boundaries. Read the name bytes without assuming native alignment.
      const auto last = entry.FirstThunk > entry.OriginalFirstThunk ? entry.FirstThunk : entry.OriginalFirstThunk;
      if (last >= info.SizeOfImage || entry.FirstThunk % alignof(DWORD)) return nullptr;
      const auto end = (info.SizeOfImage - last) / sizeof(uintptr_t);
      for (size_t i = 0; i < end; ++i) {
        uintptr_t offset = 0;
        std::memcpy(&offset, base + entry.OriginalFirstThunk + i * sizeof(offset), sizeof(offset));
        if (!offset) break;
        if (IMAGE_SNAP_BY_ORDINAL(offset) || offset >= info.SizeOfImage - sizeof(WORD) ||
            !matches(static_cast<DWORD>(offset) + sizeof(WORD), name)) continue;
        return const_cast<BYTE*>(base + entry.FirstThunk + i * sizeof(offset));
      }
    }
    return nullptr;
  }

  static const char* Replace(const Slot& slot, void* expected, void* replacement) noexcept {
    MEMORY_BASIC_INFORMATION page{};
    if (!VirtualQuery(slot.location, &page, sizeof(page)) || page.AllocationBase != slot.owner ||
        page.State != MEM_COMMIT || page.Type != MEM_IMAGE ||
        (page.Protect != PAGE_READONLY && page.Protect != PAGE_READWRITE && page.Protect != PAGE_WRITECOPY) ||
        sizeof(void*) > page.RegionSize - (slot.location - static_cast<BYTE*>(page.BaseAddress))) return "protection";
    if (std::memcmp(slot.location, &expected, sizeof(expected)) != 0) return "owner";
    const bool aligned = reinterpret_cast<uintptr_t>(slot.location) % alignof(void*) == 0;
#if defined(_M_X64)
    // Some older Win64 OpenGL applications were linked with DWORD alignment.
    // A slot at 4 mod 16 fits entirely in one aligned compare-exchange. The
    // surrounding bytes participate in the comparison and are never changed.
    const auto before = reinterpret_cast<uintptr_t>(expected);
    const auto after = reinterpret_cast<uintptr_t>(replacement);
    const bool wide = !aligned && (before >> 32) != (after >> 32);
    if (wide && (reinterpret_cast<uintptr_t>(slot.location) % 16 != 4 ||
                 !IsProcessorFeaturePresent(PF_COMPARE_EXCHANGE128))) return "alignment";
#else
    if (!aligned) return "alignment";
#endif
    DWORD old = 0;
    if (!VirtualProtect(slot.location, sizeof(void*), PAGE_READWRITE, &old)) return "read-only";
    bool changed = false;
    if (aligned) {
      changed = InterlockedCompareExchangePointer(reinterpret_cast<void**>(slot.location), replacement, expected) == expected;
    }
#if defined(_M_X64)
    else if (wide) {
      // The complete block is inside the same verified image page. A
      // concurrent owner changing any slot wins, including during detach.
      auto* block = slot.location - 4;
      alignas(16) LONG64 snapshot[2]{};
      std::memcpy(snapshot, block, sizeof(snapshot));
      const auto* bytes = reinterpret_cast<const BYTE*>(snapshot);
      if (std::memcmp(bytes + 4, &expected, sizeof(expected)) == 0) {
        LONG64 updated[2]{snapshot[0], snapshot[1]};
        std::memcpy(reinterpret_cast<BYTE*>(updated) + 4, &replacement, sizeof(replacement));
        changed = _InterlockedCompareExchange128(reinterpret_cast<volatile LONG64*>(block),
                                                 updated[1], updated[0], snapshot) != 0;
      }
    }
    else if (std::memcmp(slot.location, &expected, sizeof(expected)) == 0) {
      changed = InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(slot.location),
                                           static_cast<LONG>(after), static_cast<LONG>(before)) == static_cast<LONG>(before);
    }
#endif
    DWORD ignored = 0;
    VirtualProtect(slot.location, sizeof(void*), old, &ignored);
    return changed ? nullptr : "changed";
  }

  Slot slots_[12]{};
  size_t count_ = 0;
  const char* rejection_ = "none";
};

}  // namespace renodx::addons::dlss5::bridge::wgl_host
