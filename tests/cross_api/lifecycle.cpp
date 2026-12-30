/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string_view>
#include <thread>

#include <windows.h>
#include <reshade.hpp>

#include "parity_receipt.hpp"

namespace {
const auto fixture_window = reinterpret_cast<HWND>(static_cast<uintptr_t>(42));
DWORD fixture_style = 0;
DWORD fixture_ex_style = 0;

DWORD FixtureOwner(HWND window, DWORD* pid) {
  *pid = window == fixture_window ? GetCurrentProcessId() : 0;
  return 1;
}
}  // namespace

// Only SourcePresentation sees a synthetic top-level HWND. No window or
// graphics device is needed to exercise the registered callbacks.
#define GetWindowThreadProcessId FixtureOwner
#define GetAncestor(window, mode) (window)
#pragma push_macro("GetWindowLongPtrW")
#undef GetWindowLongPtrW
#define GetWindowLongPtrW(window, index) (index == GWL_STYLE ? fixture_style : fixture_ex_style)
#include "../../bridge/source_presentation.hpp"
#pragma pop_macro("GetWindowLongPtrW")
#undef GetAncestor
#undef GetWindowThreadProcessId

// Record which window the real fullscreen policy elects, without installing
// an HWND hook. The placement controller itself is tested in source_borderless.
#include "../../bridge/source_borderless.hpp"
namespace renodx::addons::dlss5::bridge {
struct FixturePlacement : SourceBorderless {
  static inline HWND target = nullptr;
  static std::optional<Receipt> Select(const void*, HWND window, bool = false, SIZE = {}) {
    target = window;
    return std::nullopt;
  }
};
}
#define SourceBorderless FixturePlacement
#include "../../bridge/fullscreen.hpp"
#undef SourceBorderless

// Exercise the actual add-on entry points and event callbacks. This EXE
// supplies the ReShade exports they resolve, without loading a graphics layer.
#include "../../bridge/frontend.cpp"
#include <vulkan_test_api_stubs.hpp>

namespace {
void Check(bool valid, const char* reason) {
  if (valid) return;
  std::fprintf(stderr, "Lifecycle check failed: %s\n", reason);
  std::exit(1);
}

std::map<Event, std::vector<void*>> callbacks;
bool registered = false;
using Setting = std::pair<std::string_view, std::string_view>;
std::map<Setting, char> config;
unsigned loads = 0;
unsigned errors = 0;
unsigned marks = 0;
unsigned interval_warnings = 0;
unsigned vk_acquired_notices = 0;
unsigned vk_window_notices = 0;
bool host_forced = false;
bool virtual_exclusive = false;
unsigned selections = 0;
bool dispatch_active = true;
const void* marked_subject = nullptr;

template <Event event>
auto Callback() {
  // Core lifecycle callbacks register after the optional source observers.
  auto* callback = callbacks.at(event).back();
  Check(callback != nullptr, "missing event");
  return reinterpret_cast<typename reshade::addon_event_traits<event>::decl>(callback);
}

struct Device final : nr::test::vk::DeviceApiStubs {
  api::device_api type = api::device_api::vulkan;
  GUID data_key{};
  uint64_t data = 0;
  std::atomic<unsigned> outputs = 0;
  api::device_api get_api() const override { return type; }
  void get_private_data(const uint8_t* key, uint64_t* value) const override {
    *value = !std::memcmp(key, &data_key, sizeof(GUID)) ? data : 0;
  }
  void set_private_data(const uint8_t* key, uint64_t value) override {
    Check(value || !outputs, "device cache removed before swapchains");
    Check(!data || !std::memcmp(key, &data_key, sizeof(GUID)), "independent layer and device cache keys");
    std::memcpy(&data_key, key, sizeof(GUID));
    data = value;
  }
};

struct Chain final : api::swapchain {
  explicit Chain(Device* device) : parent(device) {}
  Device* parent;
  HWND window = nullptr;
  uint64_t native = 0x100000001;
  std::atomic<uint64_t> state = 0;
  GUID metadata_key{};
  uint64_t metadata = 0;
  bool fail_allocation = false;
  uint64_t get_native() const override { return native; }
  static bool IsOutput(const uint8_t* key) { return !std::memcmp(key, &__uuidof(Output), sizeof(GUID)); }
  void get_private_data(const uint8_t* key, uint64_t* value) const override {
    *value = IsOutput(key) ? state.load() : !std::memcmp(key, &metadata_key, sizeof(GUID)) ? metadata : 0;
  }
  void set_private_data(const uint8_t* key, uint64_t value) override {
    if (!IsOutput(key)) {
      Check(!metadata || !std::memcmp(key, &metadata_key, sizeof(GUID)), "independent fullscreen and HDR keys");
      std::memcpy(&metadata_key, key, sizeof(GUID));
      metadata = value;
      return;
    }
    if (fail_allocation && value) throw std::bad_alloc();
    Check((value != 0) != (state != 0), "duplicate swapchain registration or detachment");
    if (value) ++parent->outputs;
    else --parent->outputs;
    state = value;
  }
  api::device* get_device() override { return parent; }
  void* get_hwnd() const override { return window; }
  api::resource get_back_buffer(uint32_t) override { return {}; }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(api::color_space) const override { return false; }
  api::color_space get_color_space() const override { return api::color_space::hdr10_pq; }
};

struct NativeChain final : IDXGISwapChain {
  ULONG references = 1;
  BOOL exclusive = FALSE;
  HRESULT result = S_OK;
  unsigned reads = 0;
  unsigned descriptions = 0;
  HRESULT desc_result = S_OK;
  DXGI_SWAP_CHAIN_DESC desc{};

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    *value = nullptr;
    if (iid != __uuidof(IUnknown) && iid != __uuidof(IDXGISwapChain)) return E_NOINTERFACE;
    *value = static_cast<IDXGISwapChain*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* active, IDXGIOutput** output) override {
    ++reads;
    *active = exclusive;
    if (output) *output = nullptr;
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* output) override {
    ++descriptions;
    *output = desc;
    return desc_result;
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
};

void CheckInterleaving(Chain& first, Chain& second) {
  const auto init = Callback<Event::init_swapchain>();
  const auto destroy = Callback<Event::destroy_swapchain>();
  init(&first, false);
  init(&first, false);
  Check(first.state && first.metadata && active_chains.size() == 1, "single source registration");
  auto* output = static_cast<api::swapchain&>(first).get_private_data<Output>();
  std::unique_lock busy(output->mutex);
  selected = output;
  output->finish_vk = true;
  // Hold a frame borrower across destroy. A second queue must still be able
  // to enter the registry before this borrower (or its GPU receipt) leaves.
  std::thread retire([&] { destroy(&first, true); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool detached = false;
  while (std::chrono::steady_clock::now() < deadline) {
    if (!first.state) {
      std::shared_lock gate(registry, std::try_to_lock);
      if (gate) {
        detached = !selected && active_chains.empty();
        break;
      }
    }
    std::this_thread::yield();
  }
  if (detached) {
    init(&second, false);
    Check(second.state && second.metadata && first.metadata, "second chain progresses during retirement");
  }
  busy.unlock();
  retire.join();
  Check(detached && !first.metadata && !first.state, "detached before blocking on the retiring output");
  destroy(&first, true);
  init(&first, true);
  Check(first.state && first.metadata && active_chains.size() == 2, "swapchain recreation");
}

void CheckMark(const void* expected) {
  Check(marked_subject == expected, "virtual fullscreen dispatch subject");
  marked_subject = nullptr;
}

void CheckControl() {
  bridge::FullscreenControl control;
  unsigned applied = 0;
  const auto apply = [&](uint32_t mode) {
    Check(control.request == -1 && mode <= bridge::FULLSCREEN_AUTO, "valid command consumed before apply");
    ++applied;
    return true;
  };
  Check(control.preference == 0 && control.request == -1, "fresh fullscreen session");
  control.Receive(apply);
  Check(!applied && !control.preference, "no initial command");
  control.request = 1;
  control.Receive(apply);
  Check(applied == 1 && control.preference == 1 && control.request == -1, "enable borderless");
  control.request = 2;
  control.Receive(apply);
  Check(applied == 2 && control.preference == 2 && control.request == -1, "source confirms Auto");
  for (const LONG invalid : {-2L, 3L}) {
    control.request = invalid;
    control.Receive(apply);
    Check(applied == 2 && control.preference == 2 && control.request == -1, "invalid command discarded");
  }
  control.request = 0;
  control.Receive([&](uint32_t mode) {
    Check(mode == 0 && control.preference == 2, "do not publish before successful application");
    ++applied;
    return false;
  });
  Check(applied == 3 && control.preference == 2 && control.request == -1, "failed apply retains preference");
  control.request = 0;
  control.Receive(apply);
  Check(applied == 4 && !control.preference && control.request == -1, "return to Follow");
  control.Receive(apply);
  Check(applied == 4 && !control.preference, "idle command is not replayed");
  std::printf("NR_RELEASE_PARITY cross-api-fullscreen control applied=%u invalid=discarded failed=retained "
              "final=%ld pending=%ld\n", applied, control.preference, control.request);
}

enum class Mode { FOLLOW, WINDOWED, BORDERLESS, AUTO };

void CheckFullscreen(Mode mode) {
  using Type = api::device_api;
  const bool windowed = mode != Mode::FOLLOW;
  const bool borderless = mode == Mode::BORDERLESS || mode == Mode::AUTO;
  Check(bridge::fullscreen_mode.load() == (mode == Mode::AUTO ? 2u : static_cast<uint32_t>(borderless)) && host_forced == borderless,
        "source and host mode preference");
  Check(callbacks.contains(Event::create_swapchain) && callbacks.contains(Event::set_fullscreen_state),
        "enabled source registers both presentation handlers");
  const auto create = Callback<Event::create_swapchain>();
  const auto fullscreen = Callback<Event::set_fullscreen_state>();
  api::swapchain_desc input{};
  input.back_buffer.usage = api::resource_usage::render_target;
  input.fullscreen_state = true;
  input.fullscreen_refresh_rate = 120;
  input.back_buffer_count = 3;
  input.present_flags = 2;
  Check(!create(Type::d3d11, input, nullptr) && !create(Type::d3d11, input, HWND_MESSAGE)
            && !fullscreen(nullptr, true, nullptr), "absent or unrelated source");
  CheckMark(nullptr);
  for (const auto type : {Type::d3d9, Type::d3d10, Type::d3d11, Type::d3d12}) {
    auto desc = input;
    Check(create(type, desc, fixture_window) == windowed && desc.fullscreen_state == !windowed
              && desc.fullscreen_refresh_rate == (windowed ? 0 : 120)
              && desc.sync_interval == UINT32_MAX && desc.back_buffer_count == 3 && desc.present_flags == 2,
          "exclusive request preserves synchronization and buffers");
    CheckMark(borderless ? &desc : nullptr);
    desc.fullscreen_state = false;
    desc.fullscreen_refresh_rate = 0;
    Check(!create(type, desc, fixture_window) && !desc.fullscreen_state, "windowed creation is not exclusive");
    CheckMark(nullptr);
  }
  for (const UINT interval : {2u, 3u, 4u}) {
    auto desc = input;
    desc.sync_interval = interval;
    const auto before = interval_warnings;
    Check(create(Type::d3d9, desc, fixture_window) == borderless && desc.fullscreen_state == !borderless
              && desc.sync_interval == (borderless ? 1u : interval)
              && interval_warnings == before + unsigned(borderless), "D3D9 synchronized interval fallback");
    CheckMark(borderless ? &desc : nullptr);
  }
  auto incompatible = input;
  incompatible.back_buffer.usage = api::resource_usage::copy_dest;
  Check(!create(Type::d3d11, incompatible, fixture_window) && incompatible.fullscreen_state, "non-renderable chain");
  Check(!create(Type::vulkan, input, fixture_window) && !create(Type::opengl, input, fixture_window),
        "unrelated APIs");
  CheckMark(nullptr);

  Device device;
  NativeChain native;
  Chain chain(&device);
  chain.window = fixture_window;
  chain.native = reinterpret_cast<uintptr_t>(static_cast<IDXGISwapChain*>(&native));
  Check(!fullscreen(&chain, true, nullptr), "non-DXGI fullscreen event");
  CheckMark(nullptr);
  for (const auto type : {Type::d3d10, Type::d3d11, Type::d3d12}) {
    device.type = type;
    native.exclusive = FALSE;
    native.result = S_OK;
    Check(fullscreen(&chain, true, nullptr) == windowed, "exclusive transition from native windowed state");
    CheckMark(borderless ? static_cast<api::swapchain*>(&chain) : nullptr);
    Check(!fullscreen(&chain, false, nullptr), "exit exclusive is never vetoed");
    CheckMark(nullptr);
    // Initialization notifications arrive outside the host's live dispatch.
    // Only the unmarked native-state fallback can answer these.
    dispatch_active = false;
    Check(fullscreen(&chain, true, nullptr) == windowed, "native windowed fallback without host dispatch");
    native.exclusive = TRUE;
    Check(!fullscreen(&chain, true, nullptr), "already exclusive");
    native.exclusive = FALSE;
    native.result = E_FAIL;
    Check(!fullscreen(&chain, true, nullptr), "native state unavailable");
    CheckMark(nullptr);
    dispatch_active = true;
  }
  Check(native.references == 1 && (windowed ? native.reads != 0 : native.reads == 0),
        "balanced native observation and no query in Follow");
}

void CheckBackBuffer() {
  using Policy = bridge::SourcePresentation;
  using Type = api::device_api;
  NativeChain native;
  const auto window = reinterpret_cast<HWND>(&native);
  native.desc.OutputWindow = window;
  native.desc.Windowed = TRUE;
  native.desc.BufferDesc.Width = 960;
  native.desc.BufferDesc.Height = 540;
  const auto observe = [&](HWND target) {
    return Policy::Observe(Type::d3d11, reinterpret_cast<uintptr_t>(&native), target);
  };
  Check(observe(nullptr).windowed && !native.descriptions, "no additional query without source size preservation");
  const auto valid = observe(window);
  Check(valid.windowed && valid.back_buffer.cx == 960 && valid.back_buffer.cy == 540 && native.descriptions == 1,
        "windowed native back buffer");
  Check(!observe(reinterpret_cast<HWND>(&native.desc)).back_buffer.cx, "unrelated DXGI HWND");
  native.desc.Windowed = FALSE;
  Check(!observe(window).back_buffer.cx, "inconsistent DXGI fullscreen descriptor");
  native.desc.Windowed = TRUE;
  native.desc_result = E_FAIL;
  const auto failed = observe(window);
  Check(failed.windowed && !failed.back_buffer.cx, "descriptor failure keeps native mode observation");
  native.exclusive = TRUE;
  Check(!observe(window).windowed && native.descriptions == 4 && native.references == 1,
        "no descriptor read in exclusive mode and no retained DXGI reference");
}

void CheckPresentation(HMODULE module) {
  using Policy = bridge::SourcePresentation;
  using Type = api::device_api;
  Check(Policy::ParseSwitch({ "1\0", 2 }) == 1 && Policy::ParseSwitch("0") == 0
            && Policy::ParseSwitch("invalid") == UINT32_MAX && Policy::ParseSwitch({ "0\0" "1\0", 4 }) == UINT32_MAX,
        "source option parsing");
  constexpr Setting mode{"RenoDX.DLSS5", "NRFullscreenMode"};
  constexpr Setting windowed{"NR-Nexus-Bridge", "SourceWindowed"};
  constexpr Setting borderless{"NR-Nexus-Bridge", "SourceBorderless"};
  constexpr Setting interval{"NR-Nexus-Bridge", "SourceSyncInterval"};
  config.clear();
  Check(AddonInit(module, module), "new install defaults to Auto");
  CheckFullscreen(Mode::AUTO);
  {
    Device device;
    device.type = Type::d3d11;
    NativeChain native;
    Chain chain(&device);
    chain.native = reinterpret_cast<uintptr_t>(static_cast<IDXGISwapChain*>(&native));
    chain.window = fixture_window;
    for (const auto style : {DWORD(WS_OVERLAPPEDWINDOW), DWORD(WS_POPUP | WS_VISIBLE)}) {
      fixture_style = style;
      bridge::Fullscreen::Mode(2);
      bridge::Fullscreen::Present(&chain, fixture_window);
      Check(!bridge::FixturePlacement::target, "Auto leaves both ordinary and already-borderless output unchanged");
    }
    virtual_exclusive = true;
    bridge::Fullscreen::Mode(2);
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(bridge::FixturePlacement::target == fixture_window, "Auto converts an actual virtual exclusive request");
    virtual_exclusive = false;
    Check(!bridge::Fullscreen::Set(&chain, false, nullptr), "game may leave its virtual exclusive mode");
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(!bridge::FixturePlacement::target, "Auto releases the target on exclusive exit");
    fixture_style = 0;
    bridge::Fullscreen::Release(&chain, false);
  }
  AddonUninit(module, module);
  config = {{mode, '2'}, {borderless, '0'}};
  Check(AddonInit(module, module), "explicit Auto wins over legacy");
  CheckFullscreen(Mode::AUTO);
  AddonUninit(module, module);
  config = {{borderless, '0'}};
  Check(AddonInit(module, module), "explicit legacy zero keeps Follow");
  CheckFullscreen(Mode::FOLLOW);
  AddonUninit(module, module);
  config = {{windowed, '1'}};
  Check(AddonInit(module, module), "legacy windowed");
  CheckFullscreen(Mode::WINDOWED);
  AddonUninit(module, module);
  config = {{borderless, '1'}};
  Check(AddonInit(module, module), "legacy borderless");
  CheckFullscreen(Mode::BORDERLESS);
  AddonUninit(module, module);
  config = {{mode, '0'}, {windowed, '1'}, {borderless, '1'}};
  Check(AddonInit(module, module), "explicit Follow overrides legacy switches");
  CheckFullscreen(Mode::FOLLOW);
  {
    Device device;
    device.type = Type::d3d11;
    NativeChain native;
    native.exclusive = TRUE;
    Chain chain(&device);
    chain.window = fixture_window;
    chain.native = reinterpret_cast<uintptr_t>(static_cast<IDXGISwapChain*>(&native));
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(!selections && !native.reads, "Follow never elects a transition");
    bridge::Fullscreen::Mode(1);
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(host_forced && selections == 1 && native.reads == 1 && native.exclusive,
          "defer native exclusive change to selected host chain");
    for (unsigned i = 0; i < 16; ++i) bridge::Fullscreen::Present(&chain, fixture_window);
    Check(selections == 1 && native.reads == 2, "one confirmation without repeated attempts");
    bridge::Fullscreen::Mode(0);
    Check(!host_forced, "live Follow revokes virtual state");
    bridge::Fullscreen::Mode(1);
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(host_forced && selections == 2 && native.reads == 3, "new policy retries the same chain");
    native.result = E_FAIL;
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(native.references == 1 && selections == 2 && native.reads == 4, "missing native proof is not a transition");
    bridge::Fullscreen::Release(&chain, false);
  }
  {
    Device device;
    Chain chain(&device);
    chain.window = fixture_window;
    // Match the private FSE receipt used by the legacy layer. Both the
    // independent WSI layer and the legacy layer feed the same observer.
    chain.metadata_key = {0x90d42704, 0xf15d, 0x475e, {0xa4, 0xe2, 0xe4, 0xbb, 0x84, 0xfe, 0x2b, 0xa6}};
    alignas(8) LONG64 receipt = 0x40;
    chain.metadata = reinterpret_cast<uintptr_t>(&receipt);
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(vk_acquired_notices == 1 && !vk_window_notices, "respect the previously acquired Vulkan chain");
    Check(!bridge::Fullscreen::Set(&chain, false, nullptr), "leave Vulkan release to WSI");
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(vk_acquired_notices == 2 && !vk_window_notices, "failed release is not proof of windowed mode");
    receipt = 0;
    Check(!bridge::Fullscreen::Set(&chain, false, nullptr), "observe Vulkan release without claiming it");
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(vk_window_notices == 1, "same chain is eligible again after release");
    Check(!bridge::Fullscreen::Set(&chain, true, nullptr), "do not consume Vulkan acquire");
    receipt = 0x40;
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(vk_acquired_notices == 3, "acquire invalidates the prior cached state");
    receipt = 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(275));
    bridge::Fullscreen::Present(&chain, fixture_window);
    Check(vk_window_notices == 2, "exclusive loss can occur without a mode notification");
    bridge::Fullscreen::Release(&chain, false);
  }
  AddonUninit(module, module);
  config = {{mode, '1'}, {windowed, '0'}, {borderless, '0'}};
  Check(AddonInit(module, module), "explicit borderless overrides legacy switches");
  CheckFullscreen(Mode::BORDERLESS);
  fixture_style = WS_POPUP | WS_VISIBLE;
  fixture_ex_style = WS_EX_TOOLWINDOW | WS_EX_APPWINDOW;
  Check(Policy::SourceWindow(fixture_window, true) && !Policy::SourceWindow(fixture_window),
        "transient primary tool window only at exclusive creation");
  fixture_ex_style |= WS_EX_NOACTIVATE;
  Check(!Policy::SourceWindow(fixture_window, true), "passive popup stays excluded");
  fixture_ex_style = WS_EX_TOOLWINDOW;
  Check(!Policy::SourceWindow(fixture_window, true), "ordinary tool popup stays excluded");
  fixture_ex_style = WS_EX_APPWINDOW | WS_EX_TOOLWINDOW;
  fixture_style = WS_CHILD | WS_VISIBLE;
  Check(!Policy::SourceWindow(fixture_window, true), "child remains excluded");
  fixture_style = fixture_ex_style = 0;
  AddonUninit(module, module);

  config = {{mode, '0'}, {interval, '0'}};
  Check(AddonInit(module, module) && callbacks.contains(Event::create_swapchain)
            && callbacks.contains(Event::set_fullscreen_state), "independent sync opt-in");
  const auto create = Callback<Event::create_swapchain>();
  api::swapchain_desc sync{};
  sync.back_buffer.usage = api::resource_usage::render_target;
  sync.fullscreen_state = true;
  Check(create(Type::d3d11, sync, fixture_window) && sync.sync_interval == 0 && sync.fullscreen_state,
        "sync request preserves exclusive mode");
  sync.sync_interval = 1;
  Check(!create(Type::d3d11, sync, fixture_window) && !create(Type::d3d9, sync, fixture_window)
            && sync.sync_interval == 1, "prior explicit interval");
  CheckMark(nullptr);
  struct Legacy {
    HRESULT GetPresentParameters(D3DPRESENT_PARAMETERS* parameters) {
      parameters->Windowed = TRUE;
      parameters->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
      return S_OK;
    }
  } legacy;
  const auto actual = Policy::Observe9(legacy);
  Check(actual.windowed && !std::strcmp(actual.interval, "0"), "D3D9 native interval");
  AddonUninit(module, module);

  config = {{mode, '1'}, {interval, '0'}};
  Check(AddonInit(module, module), "combined borderless and sync");
  sync.fullscreen_state = false;
  sync.sync_interval = UINT32_MAX;
  Check(Callback<Event::create_swapchain>()(Type::d3d11, sync, fixture_window)
            && !sync.fullscreen_state && sync.sync_interval == 0, "only sync changed on a windowed chain");
  CheckMark(nullptr);
  AddonUninit(module, module);
}
}  // namespace

#ifdef _M_IX86
#pragma comment(linker, "/EXPORT:ReShadeNexusVirtualFullscreenV1=_ReShadeNexusVirtualFullscreenV1@4")
#pragma comment(linker, "/EXPORT:ReShadeNexusSetFullscreenPolicyV1=_ReShadeNexusSetFullscreenPolicyV1@4")
#pragma comment(linker, "/EXPORT:ReShadeNexusReadVirtualFullscreenV1=_ReShadeNexusReadVirtualFullscreenV1@4")
#pragma comment(linker, "/EXPORT:ReShadeNexusSelectFullscreenV1=_ReShadeNexusSelectFullscreenV1@8")
#endif
extern "C" __declspec(dllexport) void WINAPI ReShadeNexusSetFullscreenPolicyV1(BOOL force) {
  Check(registered, "policy attached to live host");
  host_forced = force != FALSE;
}
extern "C" __declspec(dllexport) BOOL WINAPI ReShadeNexusReadVirtualFullscreenV1(api::swapchain*) {
  return virtual_exclusive;
}
extern "C" __declspec(dllexport) BOOL WINAPI ReShadeNexusSelectFullscreenV1(api::swapchain* chain, HWND window) {
  Check(registered && host_forced && chain && chain->get_hwnd() == window && window == fixture_window,
        "exact selected chain and window");
  ++selections;
  return TRUE;
}
extern "C" __declspec(dllexport) BOOL WINAPI ReShadeNexusVirtualFullscreenV1(const void* subject) {
  Check(registered && subject && !marked_subject, "one marked request per host dispatch");
  if (!dispatch_active) return FALSE;
  marked_subject = subject;
  ++marks;
  return TRUE;
}

extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void*, uint32_t version) {
  Check(!registered && version == RESHADE_API_VERSION, "host registration");
  registered = true;
  ++loads;
  return true;
}
extern "C" __declspec(dllexport) bool ReShadeUnregisterAddon(void*) {
  Check(registered && !selected && active_devices.empty() && active_chains.empty(), "host unregistration");
  Check(!host_forced, "release virtual fullscreen before unloading");
  Check(callbacks.empty(), "handler survived unload");
  registered = false;
  return true;
}
extern "C" __declspec(dllexport) bool ReShadeGetConfigValue(void*, api::effect_runtime*, const char* section,
                                                            const char* key, char* value, size_t* size) {
  Check(section && key && value && size && *size >= 3, "global scalar config read");
  const auto setting = config.find({section, key});
  if (setting == config.end()) {
    *size = 0;
    return false;
  }
  value[0] = setting->second;
  value[1] = 0;
  value[2] = 0;
  *size = 2;
  return true;
}
extern "C" __declspec(dllexport) void ReShadeRegisterEvent(Event event, void* handler) {
  auto& listeners = callbacks[event];
  Check(registered && handler && std::find(listeners.begin(), listeners.end(), handler) == listeners.end(), "event registration");
  listeners.push_back(handler);
}
extern "C" __declspec(dllexport) void ReShadeUnregisterEvent(Event event, void* handler) {
  auto& listeners = callbacks.at(event);
  Check(registered && std::erase(listeners, handler) == 1, "event unregistration");
  if (listeners.empty()) callbacks.erase(event);
}
extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int level, const char* message) {
  if (std::strstr(message, "VulkanFullscreen available=1")) {
    if (std::strstr(message, " acquired=1 ")) ++vk_acquired_notices;
    else ++vk_window_notices;
    return;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (std::string_view(message).starts_with("NR-BRIDGE exclusive request hwnd=")) {
    Check(std::strstr(message, "windowed_request=") != nullptr, "exclusive request log missing outcome");
    return;
  }
#endif
  if (level == static_cast<int>(Level::warning) && std::strstr(message, "windowed D3D9")) {
    ++interval_warnings;
    return;
  }
  if ((level == static_cast<int>(Level::info) || level == static_cast<int>(Level::warning))
      && std::strstr(message, " NRFullscreenMode=") && std::strstr(message, " native_windowed=")) return;
  if (level != static_cast<int>(Level::error)) std::fprintf(stderr, "Unexpected frontend log (%d): %s\n", level, message);
  Check(level == static_cast<int>(Level::error), "unexpected log");
  ++errors;
}

int main() {
  const auto module = GetModuleHandleW(nullptr);
  Check(GetProcAddress(module, "ReShadeNexusVirtualFullscreenV1") != nullptr, "host export by name");
  CheckControl();
  CheckBackBuffer();
  CheckPresentation(module);
  Device device;
  Chain first(&device), second(&device);
  config = {{{"NR-Nexus-Bridge", "UpgradeD3D9"}, '1'}};
  Check(AddonInit(module, module), "initial load");
  uint32_t version = 0x9000;
  Check(Callback<Event::create_device>()(api::device_api::d3d9, version) && version == 0x9001, "optional upgrade");
  CheckMark(&version);
  Callback<Event::init_device>()(&device);
  Callback<Event::init_device>()(&device);
  Check(device.data && active_devices.size() == 1, "device cache");
  first.fail_allocation = true;
  Callback<Event::init_swapchain>()(&first, false);
  Check(errors == 1 && !first.state && !first.metadata && active_chains.empty(), "failed publication rolls back");
  first.fail_allocation = false;
  CheckInterleaving(first, second);
  selected = static_cast<api::swapchain&>(second).get_private_data<Output>();
  AddonUninit(module, module);
  Check(!device.data && !first.state && !first.metadata && !second.state && !second.metadata, "early unload");

  config = {{{"NR-Nexus-Bridge", "Enabled"}, '0'}, {{"RenoDX.DLSS5", "NRFullscreenMode"}, '1'}};
  Check(AddonInit(module, module), "disabled reload");
  Callback<Event::init_swapchain>()(&first, false);
  Check(!first.state && !callbacks.contains(Event::init_device) && !callbacks.contains(Event::create_swapchain)
            && !callbacks.contains(Event::set_fullscreen_state), "disabled source");
  AddonUninit(module, module);

  config.clear();
  Check(AddonInit(module, module), "default reload");
  CheckFullscreen(Mode::AUTO);
  version = 0x9000;
  Check(!Callback<Event::create_device>()(api::device_api::d3d9, version) && version == 0x9000, "default upgrade off");
  CheckMark(nullptr);
  Callback<Event::init_device>()(&device);
  Callback<Event::init_swapchain>()(&first, false);
  Check(first.state && first.metadata && device.data, "new load defaults");
  Callback<Event::destroy_swapchain>()(&first, false);
  Callback<Event::destroy_device>()(&device);
  Check(!first.state && !first.metadata && !device.data, "ordered teardown");
  AddonUninit(module, module);
  std::printf("PASS bridge lifecycle evidence=CPU+MOCK bits=%zu loads=%u rollback=1 overlap=1 early=1 ordered=1 "
              "presentation=1 follow=1 config_priority=1 control=1 dispatch_marks=%u interval_warnings=%u\n",
              sizeof(void*) * 8, loads, marks, interval_warnings);
  std::puts("NR_RELEASE_PARITY cross-api-fullscreen settings default=auto explicit=overrides-legacy "
            "disabled=inactive sync=independent");
  std::printf("NR_RELEASE_PARITY cross-api-fullscreen d3d apis=9,10,11,12 upgrade=opt-in dispatch_marks=%u interval_warnings=%u "
              "native-unknown=passthrough exit=allowed\n", marks, interval_warnings);
  nr::test::cross_api::Receipt("cross-api-fullscreen");
}
