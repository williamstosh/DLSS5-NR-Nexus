/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "vulkan_test_api_stubs.hpp"

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Event = reshade::addon_event;
using Overlay = void (*)(reshade::api::effect_runtime*);
using namespace std::chrono_literals;

struct VulkanDevice final : nr::test::vk::DeviceApiStubs {
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(this); }
  reshade::api::device_api get_api() const override { return reshade::api::device_api::vulkan; }
  // No Vulkan WSI layer data is installed in this host fixture. ReShade's
  // get_private_data contract returns zero for a missing GUID.
  void get_private_data(const uint8_t[16], uint64_t* value) const override { *value = 0; }
};

constexpr Event VULKAN_DEVICE_EVENTS[] = {
    Event::reset_command_list,
    Event::begin_render_pass,
    Event::end_render_pass,
    Event::execute_secondary_command_list,
    Event::init_pipeline_layout,
    Event::destroy_pipeline_layout,
    Event::bind_pipeline,
    Event::bind_descriptor_tables,
    Event::push_descriptors,
    Event::push_constants,
};

struct HostRegistration {
  HMODULE module = nullptr;
  bool external = false;
  unsigned registered = 0;
  unsigned unregistered = 0;
  std::map<Event, std::vector<void*>> events;
  std::map<Event, void*> fullscreen_callbacks;
  std::vector<Overlay> overlays;
};

HostRegistration host;
std::string base_path;
unsigned frontend_clears = 0;
void* dev_reset_probe = nullptr;
void* dev_destroy_probe = nullptr;
std::map<Event, void*> dev_census_callbacks;

void Check(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "FAIL: %s\n", message);
  std::fflush(stderr);
  // A timed-out unload can still be executing DLL code. End this isolated host
  // before stack or process teardown could wait on that thread under loader lock.
  TerminateProcess(GetCurrentProcess(), 1);
  std::abort();
}

template <Event event, typename... Args>
void Dispatch(Args... args) {
  const auto entries = host.events.at(event);
  for (auto* entry : entries) {
    reinterpret_cast<typename reshade::addon_event_traits<event>::decl>(entry)(args...);
  }
}

void Present() {
  Dispatch<Event::present>(nullptr, nullptr, nullptr, nullptr, 0u, nullptr);
}

template <typename Predicate>
void WaitUntil(Predicate predicate, const char* failure) {
  const auto deadline = Clock::now() + 8s;
  while (!predicate()) {
    Check(Clock::now() < deadline, failure);
    std::this_thread::sleep_for(10ms);
  }
}

HMODULE LoadAddon(const fs::path& path) {
  // ReShade 6.8 skips the candidate by filename while its external registration remains.
  if (host.external) return host.module;
  const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  Check(module != nullptr, "LoadLibraryExW failed");
  const auto init = reinterpret_cast<bool (*)(HMODULE, HMODULE)>(GetProcAddress(module, "AddonInit"));
  if (init != nullptr) {
    Check(init(module, GetModuleHandleW(nullptr)), "AddonInit failed");
  }
  Check(host.module == module, "load did not register its module with the host");
  host.external = false;
  const auto probe = reinterpret_cast<void* (*)(Event)>(GetProcAddress(module, "FixtureDevProbeCallback"));
  Check(probe != nullptr, "fixture cannot identify its optional common DEV probe callbacks");
  dev_reset_probe = probe(Event::reset_command_list);
  dev_destroy_probe = probe(Event::destroy_device);
  Check((dev_reset_probe == nullptr) == (dev_destroy_probe == nullptr), "inconsistent DEV probe identity");
  if (dev_reset_probe != nullptr) {
    const auto& reset = host.events.at(Event::reset_command_list);
    const auto& destroy = host.events.at(Event::destroy_device);
    Check(std::count(reset.begin(), reset.end(), dev_reset_probe) == 1
              && std::count(destroy.begin(), destroy.end(), dev_destroy_probe) == 1,
        "expected one actual registration of each DEV probe callback");
  }
  const auto census = reinterpret_cast<void* (*)(Event)>(GetProcAddress(module, "FixtureDevCensusCallback"));
  Check(census != nullptr, "fixture cannot identify SDK-owned DEV census callbacks");
  dev_census_callbacks.clear();
  for (const auto event : {Event::reset_command_list, Event::execute_secondary_command_list,
      Event::begin_render_pass, Event::end_render_pass, Event::push_descriptors,
      Event::dispatch, Event::destroy_swapchain}) {
    auto* callback = census(event);
    Check((callback == nullptr) == (dev_reset_probe == nullptr), "inconsistent DEV census identity");
    if (callback != nullptr) {
      const auto& callbacks = host.events.at(event);
      Check(std::count(callbacks.begin(), callbacks.end(), callback) == 1,
          "expected one actual registration of DEV census callback");
      dev_census_callbacks.emplace(event, callback);
    }
  }
  return module;
}

DWORD WINAPI UnloadAddon(void* argument) {
  const auto module = static_cast<HMODULE>(argument);
  const bool was_external = host.external;
  const auto uninit = reinterpret_cast<void (*)(HMODULE, HMODULE)>(GetProcAddress(module, "AddonUninit"));
  Check(uninit != nullptr, "AddonUninit export missing");
  uninit(module, GetModuleHandleW(nullptr));
  if (!was_external) {
    Check(FreeLibrary(module) == TRUE, "host FreeLibrary failed");
    if (host.module == module) {
      host.external = true;
    }
  }
  return 0;
}

void UnloadWithinBound(HMODULE module) {
  const auto start = Clock::now();
  const auto thread = CreateThread(nullptr, 0, UnloadAddon, module, 0, nullptr);
  Check(thread != nullptr, "could not launch host unload thread");
  Check(WaitForSingleObject(thread, 2000) == WAIT_OBJECT_0,
      "AddonUninit and FreeLibrary did not return within 2 seconds");
  CloseHandle(thread);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
  std::printf("host unload returned in %lld ms\n", static_cast<long long>(elapsed));
}

void WatchFrontends(HMODULE module) {
  using Watch = void (*)(void (*)(const void*) noexcept);
  const auto watch = reinterpret_cast<Watch>(GetProcAddress(module, "FixtureWatchFrontends"));
  Check(watch != nullptr, "missing frontend observer");
  watch([](const void*) noexcept { ++frontend_clears; });
}

void UnloadAtExit() {
  const auto uninit = reinterpret_cast<void (*)(HMODULE, HMODULE)>(GetProcAddress(host.module, "AddonUninit"));
  Check(uninit != nullptr, "missing AddonUninit at exit");
  uninit(host.module, GetModuleHandleW(nullptr));
  Check(host.unregistered == 1, "missing host unregister at exit");
  Check(frontend_clears == 0, "process exit called the retired companion");
  constexpr char receipt[] = "PASS process exit\n";
  DWORD written = 0;
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), receipt, sizeof(receipt) - 1, &written, nullptr);
}

struct AddonApi {
  explicit AddonApi(HMODULE module)
      : configure(reinterpret_cast<decltype(configure)>(GetProcAddress(module, "FixtureConfigure"))),
        start_download(reinterpret_cast<decltype(start_download)>(GetProcAddress(module, "FixtureStartDownload"))),
        request_hud(reinterpret_cast<decltype(request_hud)>(GetProcAddress(module, "FixtureRequestHud"))),
        read_transfer(reinterpret_cast<decltype(read_transfer)>(GetProcAddress(module, "FixtureReadTransfer"))),
        read_callbacks(reinterpret_cast<decltype(read_callbacks)>(GetProcAddress(module, "FixtureReadCallbacks"))) {
    Check(configure && start_download && request_hud && read_transfer && read_callbacks, "test fixture ABI missing");
  }

  bool (*configure)(uint16_t, const char*, const wchar_t*);
  HANDLE (*start_download)();
  void (*request_hud)();
  const char* (*read_transfer)(uint64_t*, uint64_t*);
  size_t (*read_callbacks)(uint64_t*);
};

std::string_view Transfer(const AddonApi& addon) {
  uint64_t received = 0;
  uint64_t total = 0;
  return addon.read_transfer(&received, &total);
}

void StartRuntime(const AddonApi& addon, VulkanDevice* device) {
  // The direct fullscreen observer attaches last, after the permanent NR,
  // output, camera and Scene Feed raster callbacks. Its lifecycle is independent of EnableHooks.
  struct FullscreenRegistration {
    Event event;
    const char* name;
    size_t common_before_attach;
    size_t dev_before_attach;
  };
  constexpr FullscreenRegistration fullscreen_events[] = {
      {Event::init_device, "init_device", 1, 0},
      {Event::destroy_device, "destroy_device", 3, 1},
      {Event::create_swapchain, "create_swapchain", 0, 0},
      {Event::init_swapchain, "init_swapchain", 2, 0},
      {Event::set_fullscreen_state, "set_fullscreen_state", 0, 1},
      {Event::present, "present", 2, 0},
      {Event::destroy_swapchain, "destroy_swapchain", 2, 1},
  };
  Check(host.fullscreen_callbacks.empty(), "previous fullscreen observers still tracked");
  for (const auto& registration : fullscreen_events) {
    const auto& callbacks = host.events[registration.event];
    const size_t expected = registration.common_before_attach + 1
        + (dev_destroy_probe == nullptr ? 0 : registration.dev_before_attach);
    if (callbacks.size() != expected) {
      std::fprintf(stderr, "%s: expected %zu callbacks, found %zu\n", registration.name, expected, callbacks.size());
    }
    Check(callbacks.size() == expected, "expected existing and direct fullscreen callbacks");
    for (auto* callback : callbacks) {
      Check(std::count(callbacks.begin(), callbacks.end(), callback) == 1,
          "a permanent or fullscreen callback was registered twice");
    }
    host.fullscreen_callbacks.emplace(registration.event, callbacks.back());
    std::printf("fullscreen lifecycle %s: %zu distinct callbacks\n", registration.name, callbacks.size());
  }
  Check(host.events[Event::init_effect_runtime].size() == 2
          && host.events[Event::destroy_effect_runtime].size() == 2
          && host.events[Event::reshade_present].size() == 4
          && host.events[Event::reshade_overlay].size() == 1
          && host.overlays.size() == 1,
      "expected the device, runtime, present and permanent host GUI callbacks");
  // The two permanent Scene Feed observers are registered, but safe mode
  // must not reach the native dispatch recording or replace the game pass.
  struct DispatchDevice final : nr::test::vk::DeviceApiStubs {
    explicit DispatchDevice(reshade::api::device_api type) : api(type) {}
    reshade::api::device_api get_api() const override { return api; }
    reshade::api::device_api api;
  };
  struct DispatchList final : nr::test::vk::CommandListApiStubs {
    explicit DispatchList(reshade::api::device* value) : device(value) {}
    reshade::api::device* get_device() override { return device; }
    reshade::api::device* device;
  };
  const auto dispatch = host.events.find(Event::dispatch);
  Check(dispatch != host.events.end() && dispatch->second.size() == 2 + dev_census_callbacks.count(Event::dispatch),
      "expected permanent Scene Feed and optional DEV census dispatch observers in safe mode");
  for (auto* callback : dispatch->second) {
    Check(std::count(dispatch->second.begin(), dispatch->second.end(), callback) == 1,
        "a permanent Scene Feed dispatch observer was registered twice");
    const auto invoke = reinterpret_cast<reshade::addon_event_traits<Event::dispatch>::decl>(callback);
    for (const auto api : {reshade::api::device_api::d3d11, reshade::api::device_api::d3d12}) {
      DispatchDevice device(api);
      DispatchList commands(&device);
      // Only get_device/get_api are provided. Native-resource or recording
      // access throws through the existing fixture stubs.
      Check(!invoke(&commands, 8, 8, 1), "safe mode replaced a compute dispatch");
    }
  }
  std::puts("safe mode: distinct Scene Feed and optional DEV census observers, no DX11/DX12 dispatch replacement or native access");
  uint64_t before = 0;
  Check(addon.read_callbacks(&before) == 0, "previous runtime still registered");
  const auto device_baseline = host.events;
  Dispatch<Event::init_device>(device);
  for (const auto event : VULKAN_DEVICE_EVENTS) {
    const auto before_event = device_baseline.find(event);
    const auto& callbacks = host.events.at(event);
    const auto previous_count = (before_event == device_baseline.end() ? 0 : before_event->second.size());
    Check(callbacks.size() == previous_count + 1, "Vulkan device callback missing or duplicated after init_device");
    Check(std::count(callbacks.begin(), callbacks.end(), callbacks.back()) == 1,
        "Vulkan device registered an existing callback twice");
  }
  // Present adds the pending update HUD beside the permanent host GUI
  // callback, without needing a real effect runtime or ImGui.
  const auto host_overlay = host.events.at(Event::reshade_overlay).front();
  addon.request_hud();
  Present();
  const auto hud = host.events.at(Event::reshade_overlay);
  Check(hud.size() == 2 && std::count(hud.begin(), hud.end(), host_overlay) == 1,
      "pending update HUD did not add exactly one distinct overlay beside the host GUI");
  addon.request_hud();
  Present();
  Check(host.events.at(Event::reshade_overlay) == hud, "second eligible present changed the HUD registration");
  // Null runtime and surfaces exercise the host ticks without graphics resources.
  Dispatch<Event::init_effect_runtime>(nullptr);
  Present();
  uint64_t after = 0;
  Check(addon.read_callbacks(&after) == 1 && after == before + 3, "callbacks did not execute in the active generation");
  std::printf("generation %u: HUD and %zu Vulkan event registrations each present once\n",
      host.registered, std::size(VULKAN_DEVICE_EVENTS));
}

unsigned PhysicalUnloads(const fs::path& path) {
  std::ifstream log(path);
  Check(log.good(), "production last-gasp log missing");
  const auto this_pid = " pid=" + std::to_string(GetCurrentProcessId()) + " ";
  unsigned unloads = 0;
  for (std::string line; std::getline(log, line);) {
    if (line.starts_with("[exit] ") && line.ends_with(" unload") && line.find(this_pid) != std::string::npos) {
      ++unloads;
    }
  }
  return unloads;
}

}  // namespace

extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void* module, uint32_t version) {
  if (host.module != nullptr || module == nullptr || version != RESHADE_API_VERSION) return false;
  host.module = static_cast<HMODULE>(module);
  ++host.registered;
  return true;
}

extern "C" __declspec(dllexport) void ReShadeUnregisterAddon(void* module) {
  if (host.module != module) return;
  for (const auto event : VULKAN_DEVICE_EVENTS) {
    const auto callbacks = host.events.find(event);
    // Common DEV recorder and census callbacks are SDK registration-owned;
    // all private camera and Vulkan listeners must already be gone.
    std::vector<void*> expected;
    if (event == Event::reset_command_list && dev_reset_probe != nullptr) {
      expected.push_back(dev_reset_probe);
    }
    if (const auto census = dev_census_callbacks.find(event); census != dev_census_callbacks.end()) {
      expected.push_back(census->second);
    }
    const std::vector<void*> empty;
    const auto& remaining = callbacks == host.events.end() ? empty : callbacks->second;
    Check(remaining.size() == expected.size()
              && std::is_permutation(remaining.begin(), remaining.end(), expected.begin(), expected.end()),
        "only identified SDK-owned DEV callbacks may remain before add-on unregister");
  }
  // Live unload must detach the independent window observer before the SDK
  // retires all callbacks. The dedicated process-exit path has no live runtime.
  for (const auto& [event, callback] : host.fullscreen_callbacks) {
    const auto callbacks = host.events.find(event);
    Check(callbacks == host.events.end()
              || std::find(callbacks->second.begin(), callbacks->second.end(), callback) == callbacks->second.end(),
        "fullscreen callback remained before add-on unregister");
  }
  host.fullscreen_callbacks.clear();
  host.module = nullptr;
  host.external = false;
  host.events.clear();
  host.overlays.clear();
  ++host.unregistered;
}

extern "C" __declspec(dllexport) void ReShadeRegisterEvent(Event event, void* callback) {
  Check(host.module != nullptr, "SDK event registered before add-on registration");
  host.events[event].push_back(callback);
}

extern "C" __declspec(dllexport) void ReShadeUnregisterEvent(Event event, void* callback) {
  const auto entries = host.events.find(event);
  if (entries != host.events.end()) {
    std::erase(entries->second, callback);
  }
}

extern "C" __declspec(dllexport) void ReShadeRegisterOverlay(const char*, Overlay callback) {
  Check(host.module != nullptr, "SDK overlay registered before add-on registration");
  host.overlays.push_back(callback);
}

extern "C" __declspec(dllexport) void ReShadeUnregisterOverlay(const char*, Overlay callback) {
  std::erase(host.overlays, callback);
}

extern "C" __declspec(dllexport) const imgui_function_table* ReShadeGetImGuiFunctionTable(uint32_t version) {
  static const imgui_function_table table{};
  return (version == IMGUI_VERSION_NUM ? &table : nullptr);
}

extern "C" __declspec(dllexport) bool ReShadeGetBasePath(char* path, size_t* size) {
  const size_t required = base_path.size() + 1;
  if (path != nullptr && *size >= required) {
    std::memcpy(path, base_path.c_str(), required);
  }
  *size = required;
  return true;
}

extern "C" __declspec(dllexport) bool ReShadeGetConfigValue(
    void*, reshade::api::effect_runtime*, const char* section, const char* key, char* value, size_t* size) {
  if (section == nullptr || std::string_view(section) != "RenoDX.DLSS5") return false;
  const auto setting = std::string_view(key);
  if (setting != "EnableHooks" && setting != "NRVkStateRestore") return false;
  const bool fits = (value == nullptr || *size >= 2);
  if (value != nullptr && fits) {
    std::memcpy(value, setting == "EnableHooks" ? "0" : "1", 2);
  }
  *size = 2;
  return fits;
}

extern "C" __declspec(dllexport) void ReShadeSetConfigValue(
    void*, reshade::api::effect_runtime*, const char*, const char*, const char*) {}

extern "C" __declspec(dllexport) void ReShadeSetConfigArray(
    void*, reshade::api::effect_runtime*, const char*, const char*, const char*, size_t) {}

extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char* message) {
  std::puts(message);
}

int wmain(int argc, wchar_t** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const auto scratch = fs::current_path();
  const auto utf8_path = scratch.u8string();
  base_path.assign(utf8_path.begin(), utf8_path.end());
  Check(SetEnvironmentVariableW(L"LOCALAPPDATA", scratch.c_str()) == TRUE, "could not isolate profile storage");
  if (argc == 3) {
    WatchFrontends(LoadAddon(argv[1]));
    const auto dependency = LoadLibraryW(argv[2]);
    Check(dependency != nullptr, "failed to load exit host");
    const auto arm = reinterpret_cast<void (*)(void (*)())>(GetProcAddress(dependency, "OnHostExit"));
    Check(arm != nullptr, "missing host exit trigger");
    arm(UnloadAtExit);
    ExitProcess(0);
  }
  Check(argc == 5, "expected DLL path, loopback port, case and gate directory");
  const fs::path dll = argv[1];
  wchar_t* port_end = nullptr;
  const auto port = std::wcstoul(argv[2], &port_end, 10);
  Check(*port_end == L'\0' && port > 0 && port <= 65535, "invalid loopback port");
  const std::wstring_view case_name = argv[3];
  const bool cold_load = (case_name == L"gate-cold");
  const bool body_gate = (case_name != L"gate-headers");
  Check(cold_load || case_name == L"gate-body" || !body_gate, "unexpected gate case");
  std::string route;
  for (const auto character : case_name) {
    route.push_back(static_cast<char>(character));
  }
  const fs::path gate_directory = argv[4];
  const auto entered = gate_directory / (route + ".entered");
  const auto release = gate_directory / (route + ".release");
  const auto downloads = scratch / "downloads";
  fs::create_directory(downloads);
  const auto lastgasp = dll.parent_path() / "RenoDX-DLSS5-crash.log";

  const auto old_module = LoadAddon(dll);
  const AddonApi old_addon(old_module);
  const auto original_events = host.events;
  const auto original_overlays = host.overlays;
  Check(host.registered == 1 && host.unregistered == 0 && PhysicalUnloads(lastgasp) == 0,
      "expected one initial SDK registration and a loaded image");
  Check(old_addon.configure(static_cast<uint16_t>(port), route.c_str(), downloads.c_str()), "loopback configuration failed");
  VulkanDevice old_device;
  StartRuntime(old_addon, &old_device);
  const auto active_events = host.events;
  WaitUntil([&] { return Transfer(old_addon) == "available"; }, "startup release check did not complete");
  const auto worker = old_addon.start_download();
  Check(worker != nullptr, "could not start or observe the real download worker");
  WaitUntil([&] { return fs::exists(entered); }, "download did not reach the server gate");
  uint64_t before = 0;
  uint64_t expected = 0;
  WaitUntil([&] {
    const std::string_view state = old_addon.read_transfer(&before, &expected);
    return state == "downloading" && expected != 0 && (body_gate ? before > 0 && before < expected : before == 0);
  }, "download did not reach the expected gated progress");
  std::printf("%s gate closed, progress=%llu/%llu\n", route.c_str(),
      static_cast<unsigned long long>(before), static_cast<unsigned long long>(expected));

  Dispatch<Event::destroy_effect_runtime>(nullptr);
  Dispatch<Event::destroy_device>(&old_device);
  WatchFrontends(old_module);
  UnloadWithinBound(old_module);
  Check(frontend_clears == 2, "live unload did not clear both frontend registrations");
  Check(!fs::exists(release) && WaitForSingleObject(worker, 0) == WAIT_TIMEOUT,
      "worker stopped while the server gate remained closed");
  Check(GetModuleHandleW(dll.filename().c_str()) == old_module && PhysicalUnloads(lastgasp) == 0,
      "worker failed to keep the original image mapped after host FreeLibrary");
  Check(!host.external && host.module == nullptr && host.unregistered == 1 && host.events.empty() && host.overlays.empty(),
      "old SDK registration survived host unload and would be treated as external");

  HMODULE new_module = nullptr;
  VulkanDevice new_device;
  if (!cold_load) {
    new_module = LoadAddon(dll);
    Check(new_module == old_module && host.registered == 2 && host.unregistered == 1
            && host.events == original_events && host.overlays == original_overlays,
        "warm AddonInit did not restore the complete SDK registration exactly once");
    const AddonApi new_addon(new_module);
    StartRuntime(new_addon, &new_device);
    Check(host.events == active_events, "warm generation did not restore the active SDK callback set exactly once");
    uint64_t progress = 0;
    uint64_t total = 0;
    Check(std::string_view(new_addon.read_transfer(&progress, &total)) == "downloading"
            && progress >= before && progress < total && total == expected
            && !fs::exists(release) && WaitForSingleObject(worker, 0) == WAIT_TIMEOUT,
        "new registration did not retain the gated download and its progress");
  }

  {
    std::ofstream signal(release);
    signal << "release\n";
    Check(signal.good(), "could not release the server gate");
  }
  Check(WaitForSingleObject(worker, 8000) == WAIT_OBJECT_0, "old worker did not finish after gate release");
  CloseHandle(worker);
  const auto output = fs::directory_iterator(downloads);
  Check(output != fs::directory_iterator{} && output->path().extension() == ".zip" && output->file_size() == expected
          && std::next(output) == fs::directory_iterator{},
      "download did not publish the entire ZIP as the sole output");

  if (cold_load) {
    // The host registration is already retired. A deferred log writer may
    // still hold this image until its last accepted batch is written.
    Check(!host.external && host.module == nullptr && host.registered == 1 && host.unregistered == 1
              && host.events.empty() && host.overlays.empty(),
        "old SDK registration remained or was reactivated before cold load");
    WaitUntil([&] {
      return GetModuleHandleW(dll.filename().c_str()) == nullptr && PhysicalUnloads(lastgasp) == 1;
    }, "old image did not physically unload before cold load");
    new_module = LoadAddon(dll);
    const AddonApi new_addon(new_module);
    Check(Transfer(new_addon) == "idle", "cold image inherited the previous in-memory update service");
    Check(new_addon.configure(static_cast<uint16_t>(port), route.c_str(), downloads.c_str()), "cold loopback configuration failed");
    StartRuntime(new_addon, &new_device);
    WaitUntil([&] { return Transfer(new_addon) == "available"; }, "cold runtime did not run its startup check");
  } else {
    Check(GetModuleHandleW(dll.filename().c_str()) == new_module && PhysicalUnloads(lastgasp) == 0
            && host.module == new_module && host.registered == 2 && host.unregistered == 1
            && host.events == active_events && host.overlays == original_overlays,
        "old worker exit detached or retired the new generation");
    const AddonApi new_addon(new_module);
    uint64_t received = 0;
    uint64_t total = 0;
    Check(std::string_view(new_addon.read_transfer(&received, &total)) == "completed"
            && received == expected && total == expected,
        "old worker result was not published to the active generation");
    uint64_t presents = 0;
    Check(new_addon.read_callbacks(&presents) == 1, "new runtime was retired by the old worker");
    Present();
    uint64_t next = 0;
    Check(new_addon.read_callbacks(&next) == 1 && next == presents + 1, "new present callback stopped after worker exit");
  }

  Dispatch<Event::destroy_effect_runtime>(nullptr);
  Dispatch<Event::destroy_device>(&new_device);
  UnloadWithinBound(new_module);
  Check(!host.external && host.registered == 2 && host.unregistered == 2 && host.module == nullptr
          && host.events.empty() && host.overlays.empty(),
      "final host unload did not immediately retire the second SDK registration");
  const auto drain_start = Clock::now();
  WaitUntil([&] {
    return GetModuleHandleW(dll.filename().c_str()) == nullptr && PhysicalUnloads(lastgasp) == (cold_load ? 2u : 1u);
  }, "final image did not physically unload after asynchronous retirement");
  const auto drain_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - drain_start).count();
  std::printf("physical unload confirmed in %lld ms after host return\n", static_cast<long long>(drain_elapsed));
  std::printf("PASS %s: sdk_generations=2 physical_unloads=%u zip_bytes=%llu\n", route.c_str(),
      cold_load ? 2u : 1u, static_cast<unsigned long long>(expected));
}
