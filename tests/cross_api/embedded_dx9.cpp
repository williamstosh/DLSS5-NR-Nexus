/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

#if defined(NR_TEST_EMBEDDED_RENDERER)
// Two real import boundaries, without loading a graphics driver or a game.
extern "C" __declspec(dllexport) void Direct3DCreate9() {}
extern "C" __declspec(dllexport) DWORD Query(LPCWSTR name, LPWSTR buffer, DWORD capacity) {
  return GetEnvironmentVariableW(name, buffer, capacity);
}
#else
#include "../../bridge/official_dx9/embedded.hpp"
#include "parity_receipt.hpp"

#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace bridge = renodx::addons::dlss5::bridge;
namespace adapter = bridge::embedded_dx9;

namespace {
constexpr wchar_t KEY[] = L"DXVK_FORCE_WINDOWED";
constexpr wchar_t OTHER[] = L"DXVK_FORCE_WINDOWED_OTHER";
using Query = DWORD (*)(LPCWSTR, LPWSTR, DWORD);
Query renderer = nullptr;
bool forced = false;
bool recurse = false;
std::atomic_uint checks{0}, reports{0};

void Check(bool value, const char* reason) {
  if (!value) {
    std::fprintf(stderr, "FAIL %s\n", reason);
    std::exit(1);
  }
}

wchar_t Read() {
  wchar_t value[MAX_PATH]{};
  Check(renderer(KEY, value, MAX_PATH) == 1 && !value[1], "renderer query");
  return value[0];
}

bool Policy() noexcept {
  ++checks;
  SetLastError(ERROR_NOT_READY);
  return forced;
}

void Report(DWORD capacity, DWORD result) noexcept {
  ++reports;
  Check(result == (capacity < 2 ? 2u : 1u), "receipt length");
  if (recurse) {
    recurse = false;
    Check(Read() == L'0', "nested call must follow original");
    std::thread([] { Check(Read() == L'1', "unrelated thread must retain its own policy"); }).join();
  }
  SetLastError(ERROR_ALREADY_EXISTS);
}
}  // namespace

int main() {
  const auto image = LoadLibraryExW(L"dxvk_d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
  Check(image != nullptr, "renderer fixture");
  renderer = std::bit_cast<Query>(GetProcAddress(image, "Query"));
  Check(renderer && Read() == L'0', "initial renderer value");
  bridge::wgl_host::Imports imports;
  Check(!adapter::Attach(imports, GetModuleHandleW(nullptr), Policy), "wrong owner");
  Check(!adapter::Attach(imports, image, nullptr), "no explicit policy");
  Check(adapter::Attach(imports, image, Policy, Report), "attach");
  Check(!adapter::Attach(imports, image, Policy), "duplicate binding");
  Check(Read() == L'0' && checks == 1 && !reports, "default follows original");
  forced = true;
  wchar_t buffer[MAX_PATH]{};
  Check(renderer(OTHER, buffer, MAX_PATH) == 1 && buffer[0] == L'1' && checks == 1 && !reports, "other key");
  Check(!renderer(L"NR_EMBEDDED_FIXTURE_ABSENT", buffer, MAX_PATH) && GetLastError() == ERROR_ENVVAR_NOT_FOUND,
        "missing key preserves error");
  for (const DWORD capacity : {0u, 1u, 2u, static_cast<unsigned>(MAX_PATH)}) {
    SetLastError(ERROR_CANCELLED);
    const auto expected = GetEnvironmentVariableW(OTHER, capacity ? buffer : nullptr, capacity);
    const auto error = GetLastError();
    buffer[0] = buffer[1] = buffer[2] = L'x';
    SetLastError(ERROR_CANCELLED);
    const auto actual = renderer(KEY, capacity ? buffer : nullptr, capacity);
    Check(actual == expected && GetLastError() == error, "Win32 capacity and error semantics");
    Check(buffer[2] == L'x' && (capacity < 2 || (buffer[0] == L'1' && !buffer[1])), "one terminated character");
  }
  Check(GetEnvironmentVariableW(KEY, buffer, MAX_PATH) == 1 && buffer[0] == L'0', "unrelated caller and process environment");
  recurse = true;
  Check(Read() == L'1' && reports == 6 && checks == 7, "nested and simultaneous queries");
  forced = false;
  Check(Read() == L'0' && reports == 6, "disabled after activation");
  forced = true;
  imports.Detach();
  Check(Read() == L'0' && reports == 6, "detach leaves original import");
  Check(adapter::Attach(imports, image, Policy) && Read() == L'1' && reports == 6, "reattach without receipt");
  imports.Detach();
  Check(Read() == L'0' && FreeLibrary(image), "clean shutdown");
  nr::test::cross_api::Receipt("embedded-dx9");
}
#endif
