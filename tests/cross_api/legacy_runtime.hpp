/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cwchar>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>

#include "source_frame.hpp"

namespace nr::test::source {

// The source may use exactly its own staged translator or the Windows
// implementation. A bad local image must not turn into a successful system run.
class LegacyRuntime {
  using File = std::unique_ptr<void, decltype(&CloseHandle)>;

 public:
  LegacyRuntime(const wchar_t* name, std::wstring_view policy) {
    Check(policy == L"local" || policy == L"system" || policy == L"auto", "--runtime local|system|auto");
    const auto nearby = LocalPath(name);
    if (policy != L"system") {
      const auto attributes = GetFileAttributesW(nearby.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES) {
        Check(policy == L"auto" && GetLastError() == ERROR_FILE_NOT_FOUND, "missing or inaccessible local graphics DLL");
      } else {
        Check(!(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)), "invalid local graphics DLL");
        local_ = true;
      }
    }
    const auto path = local_ ? nearby : SystemPath(name);
    auto input = Open(path);
    Check(input != nullptr, "open graphics DLL");
    Validate(input.get());
    const DWORD flags = LOAD_LIBRARY_SEARCH_SYSTEM32 | (local_ ? LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR : 0);
    library_.reset(LoadLibraryExW(path.c_str(), nullptr, flags));
    Check(library_ != nullptr, "load graphics DLL");
    // WOW64 may spell System32 as SysWOW64. Hold the validated file through
    // LoadLibrary and compare file identities, not just loader path strings.
    const auto actual = Path(library_.get());
    auto loaded = Open(actual);
    BY_HANDLE_FILE_INFORMATION expected{}, found{};
    Check(loaded != nullptr && GetFileInformationByHandle(input.get(), &expected)
              && GetFileInformationByHandle(loaded.get(), &found)
              && found.dwVolumeSerialNumber == expected.dwVolumeSerialNumber
              && found.nFileIndexHigh == expected.nFileIndexHigh && found.nFileIndexLow == expected.nFileIndexLow
              && (!local_ || !_wcsicmp(actual.c_str(), nearby.c_str())), "graphics DLL identity mismatch");
  }

  HMODULE Module() const noexcept { return library_.get(); }
  const char* Kind() const noexcept { return local_ ? "local" : "system"; }
  static bool IsLocal(HMODULE module, const wchar_t* name) {
    return module && !_wcsicmp(Path(module).c_str(), LocalPath(name).c_str());
  }

 private:
  static std::wstring Path(HMODULE module) {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    Check(length && length < path.size(), "module path");
    path.resize(length);
    return path;
  }

  static std::wstring LocalPath(const wchar_t* name) {
    Check(name && *name && !wcspbrk(name, L"\\/:") && wcslen(name) > 4 && !_wcsicmp(name + wcslen(name) - 4, L".dll"), "graphics DLL basename");
    auto path = Path(nullptr);
    const auto slash = path.find_last_of(L'\\');
    Check(slash != std::wstring::npos, "source executable directory");
    path.resize(slash + 1);
    return path + name;
  }

  static std::wstring SystemPath(const wchar_t* name) {
    std::wstring directory(32768, L'\0');
    const auto length = GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
    Check(length && length < directory.size(), "Windows system directory");
    directory.resize(length);
    return directory + L"\\" + name;
  }

  static File Open(const std::wstring& path) {
    auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    return File(handle == INVALID_HANDLE_VALUE ? nullptr : handle, &CloseHandle);
  }

  static void Validate(HANDLE input) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS nt{};
    DWORD count = 0;
    Check(ReadFile(input, &dos, sizeof(dos), &count, nullptr) && count == sizeof(dos)
              && dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew >= static_cast<LONG>(sizeof(dos)), "graphics DLL DOS header");
    LARGE_INTEGER offset{.QuadPart = dos.e_lfanew};
    constexpr WORD machine = sizeof(void*) == 8 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386;
    Check(SetFilePointerEx(input, offset, nullptr, FILE_BEGIN)
              && ReadFile(input, &nt, sizeof(nt), &count, nullptr) && count == sizeof(nt)
              && nt.Signature == IMAGE_NT_SIGNATURE && (nt.FileHeader.Characteristics & IMAGE_FILE_DLL)
              && nt.FileHeader.Machine == machine && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR_MAGIC,
          "graphics DLL format or architecture mismatch");
  }

  std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> library_{nullptr, &FreeLibrary};
  bool local_ = false;
};

}  // namespace nr::test::source
