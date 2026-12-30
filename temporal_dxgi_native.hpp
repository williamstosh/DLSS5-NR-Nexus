/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>

namespace renodx::addons::dlss5::temporal_dxgi {

struct SourceSize {
  UINT width = 0, height = 0;
};

// SourceSize is an upper-left crop of the allocated buffer, not a resize or
// display-space transform. Query on each source observation: SetSourceSize
// can change it without replacing a buffer or the physical presenter.
inline std::optional<SourceSize> ReadSourceSize(IUnknown* swapchain, UINT buffer_width, UINT buffer_height) {
  if (swapchain == nullptr || buffer_width == 0 || buffer_height == 0) return std::nullopt;
  Microsoft::WRL::ComPtr<IDXGISwapChain2> source;
  const auto result = swapchain->QueryInterface(IID_PPV_ARGS(&source));
  if (result == E_NOINTERFACE) return SourceSize{buffer_width, buffer_height};
  if (FAILED(result) || source == nullptr) return std::nullopt;
  SourceSize size;
  if (FAILED(source->GetSourceSize(&size.width, &size.height))
      || size.width == 0 || size.height == 0 || size.width > buffer_width || size.height > buffer_height) {
    return std::nullopt;
  }
  return size;
}

inline std::array<wchar_t, MAX_PATH> SystemDxgiPath() {
  std::array<wchar_t, MAX_PATH> system{};
  const auto system_size = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
  constexpr wchar_t suffix[] = L"\\dxgi.dll";
  if (system_size == 0 || system_size + std::size(suffix) > system.size()) return {};
  std::memcpy(system.data() + system_size, suffix, sizeof(suffix));
  return system;
}

// Read the native vtable slot from its original PE image when another add-on
// has replaced the live slot. The function body, including a cached method
// pointer into it, is the hook target; no shared vtable is temporarily undone.
inline void* NativeFactoryMethod(IUnknown* factory, size_t index, bool require_system_dxgi = false) {
  void** table = nullptr;
  SIZE_T read = 0;
  if (factory == nullptr || !ReadProcessMemory(GetCurrentProcess(), factory, &table, sizeof(table), &read)
      || read != sizeof(table)) return nullptr;
  MEMORY_BASIC_INFORMATION memory{};
  if (VirtualQuery(table + index, &memory, sizeof(memory)) == 0 || memory.Type != MEM_IMAGE) return nullptr;
  const auto module = static_cast<HMODULE>(memory.AllocationBase);
  std::array<wchar_t, 32768> path{};
  const auto path_size = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
  if (path_size == 0 || path_size == path.size()) return nullptr;
  if (require_system_dxgi) {
    const auto system = SystemDxgiPath();
    if (_wcsicmp(path.data(), system.data()) != 0) return nullptr;
  }
  const HANDLE file = CreateFileW(path.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return nullptr;
  const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
  CloseHandle(file);
  if (mapping == nullptr) return nullptr;
  const auto bytes = static_cast<const uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
  CloseHandle(mapping);
  if (bytes == nullptr) return nullptr;
  void* result = nullptr;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes);
  if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes + dos->e_lfanew);
    if (nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
      const auto slot_rva = reinterpret_cast<uintptr_t>(table + index) - reinterpret_cast<uintptr_t>(module);
      const auto* sections = IMAGE_FIRST_SECTION(nt);
      for (uint32_t section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index) {
        const auto& section = sections[section_index];
        if (slot_rva < section.VirtualAddress || slot_rva + sizeof(uint64_t) > section.VirtualAddress + section.SizeOfRawData) continue;
        uint64_t original = 0;
        std::memcpy(&original, bytes + section.PointerToRawData + slot_rva - section.VirtualAddress, sizeof(original));
        if (original < nt->OptionalHeader.ImageBase || original - nt->OptionalHeader.ImageBase >= nt->OptionalHeader.SizeOfImage) break;
        const auto target_rva = original - nt->OptionalHeader.ImageBase;
        for (uint32_t target_index = 0; target_index < nt->FileHeader.NumberOfSections; ++target_index) {
          const auto& target = sections[target_index];
          if (target_rva >= target.VirtualAddress && target_rva < target.VirtualAddress + target.Misc.VirtualSize
              && (target.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
            result = reinterpret_cast<uint8_t*>(module) + target_rva;
            break;
          }
        }
        break;
      }
    }
  }
  UnmapViewOfFile(bytes);
  return result;
}

}  // namespace renodx::addons::dlss5::temporal_dxgi
