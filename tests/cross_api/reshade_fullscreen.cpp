// Exercise the transformed ReShade methods with CPU doubles. No window, factory or driver is created.
#include <cassert>
#include <cstdlib>
#include <thread>

#include <d3d9.h>
#include <dxgi1_6.h>
#include "nexus_virtual_fullscreen.hpp"

namespace reshade {
namespace api {
struct swapchain {};
}  // namespace api
namespace log {
enum class level { info };
void message(level, const char*, ...) {}
}  // namespace log
enum class addon_event { set_fullscreen_state };
enum class Reply { pass, other_addon, nexus };
Reply reply = Reply::pass;
template <addon_event Event>
bool invoke_addon_event(api::swapchain* chain, bool fullscreen, HMONITOR) {
  if (reply == Reply::nexus) {
    assert(nexus_fullscreen::request::mark(chain) == fullscreen);
  }
  return reply != Reply::pass;
}
}  // namespace reshade

bool g_in_dxgi_runtime = false;
const auto fixture_window = reinterpret_cast<HWND>(static_cast<uintptr_t>(44));
HWND foreground = fixture_window;
DWORD owner_thread = GetCurrentThreadId();
struct TestOutput {
  void GetDesc(DXGI_OUTPUT_DESC* desc) { *desc = {}; }
};
struct TestDxgi {
  HRESULT set = S_OK;
  HRESULT get = S_OK;
  BOOL exclusive = FALSE;
  DXGI_SWAP_EFFECT effect = DXGI_SWAP_EFFECT_DISCARD;
  bool keep_exclusive = false;
  bool pending_callback = false;
  void (*on_set)() = nullptr;
  int transitions = 0;
  int targets = 0;
  HRESULT Present(UINT, UINT) {
    assert(g_in_dxgi_runtime && pending_callback && exclusive);
    return S_OK;
  }
  HRESULT Present1(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS*) {
    return Present(interval, flags);
  }
  HRESULT SetFullscreenState(BOOL value, TestOutput*) {
    assert(g_in_dxgi_runtime && !pending_callback);
    ++transitions;
    if (set == S_OK && !keep_exclusive) exclusive = value;
    if (on_set) on_set();
    return set;
  }
  HRESULT GetFullscreenState(BOOL* value, TestOutput** target) {
    if (value && get == S_OK) *value = exclusive;
    if (target && get == S_OK && !exclusive) *target = nullptr;
    return get;
  }
  HRESULT ResizeTarget(const DXGI_MODE_DESC*) {
    ++targets;
    return S_OK;
  }
  HRESULT GetDesc(DXGI_SWAP_CHAIN_DESC* value) {
    if (get == S_OK) {
      value->Windowed = !exclusive;
      value->OutputWindow = fixture_window;
      value->SwapEffect = effect;
    }
    return get;
  }
  HRESULT GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) {
    if (get == S_OK) value->Windowed = !exclusive;
    return get;
  }
};

struct DXGISwapChain {
  TestDxgi* _orig;
  reshade::api::swapchain* _impl;
  DXGI_SWAP_CHAIN_DESC _orig_desc = {};
  bool _is_desc_modified = false;
  bool _is_initialized = true;
  unsigned short _interface_version = 1;
  UINT _sync_interval = UINT_MAX;
  bool replace_request = false;
  nexus_fullscreen::state<DXGI_SWAP_CHAIN_FULLSCREEN_DESC> _nexus;
  std::atomic<ULONG> _nexus_requests{0};
  void nexus_confirm_creation(ULONG);
  void nexus_finish_present(const nexus_fullscreen::presentation&, HRESULT, UINT);
  HRESULT STDMETHODCALLTYPE Present(UINT, UINT);
  HRESULT STDMETHODCALLTYPE Present1(UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
  void on_present(UINT, const DXGI_PRESENT_PARAMETERS* = nullptr) {
    assert(!_orig->pending_callback && !g_in_dxgi_runtime);
    _orig->pending_callback = true;
    assert(nexus_fullscreen::presentation::select(_impl, fixture_window));
  }
  void on_finish_present(HRESULT, UINT) {
    assert(_orig->pending_callback && _orig->exclusive && !g_in_dxgi_runtime);
    _orig->pending_callback = false;
    if (replace_request) ++_nexus_requests;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*);
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, TestOutput*);
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL*, TestOutput**);
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC*);
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*);
  TestOutput output;
  void GetContainingOutput(TestOutput** target) { *target = &output; }
};

struct Test9 {
  D3DPRESENT_PARAMETERS actual = {};
  HRESULT result = D3D_OK;
  HRESULT GetPresentParameters(D3DPRESENT_PARAMETERS* value) {
    if (result == D3D_OK) *value = actual;
    return result;
  }
  HRESULT GetDisplayMode(D3DDISPLAYMODE*) { return result; }
  HRESULT GetDisplayModeEx(D3DDISPLAYMODEEX*, D3DDISPLAYROTATION*) { return result; }
};

struct Direct3DSwapChain9 : reshade::api::swapchain {
  Test9* _orig;
  bool _extended_interface = true;
  struct nexus_mode {
    D3DDISPLAYMODEEX display;
    UINT refresh_rate;
  };
  nexus_fullscreen::state<nexus_mode> _nexus;
  void nexus_confirm_creation(const D3DPRESENT_PARAMETERS&, const D3DDISPLAYMODEEX*, ULONG);
  HRESULT STDMETHODCALLTYPE GetPresentParameters(D3DPRESENT_PARAMETERS*);
  HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE*);
  HRESULT STDMETHODCALLTYPE GetDisplayModeEx(D3DDISPLAYMODEEX*, D3DDISPLAYROTATION*);
};

// Compile the staged implementations, including the exact x86 export aliases.
#define RESHADE_ADDON 2
#define IDXGIOutput TestOutput
#define IDXGISwapChain1 TestDxgi
#define IDirect3DSwapChain9Ex Test9
#define GetForegroundWindow() foreground
#define GetAncestor(window, mode) (window)
#define GetWindowThreadProcessId(window, process) owner_thread
#define IsWindowVisible(window) TRUE
#define IsIconic(window) FALSE
#include "fullscreen_methods.inc"
#undef IsIconic
#undef IsWindowVisible
#undef GetWindowThreadProcessId
#undef GetAncestor
#undef GetForegroundWindow
#undef IDirect3DSwapChain9Ex
#undef IDXGISwapChain1
#undef IDXGIOutput

int main() {
  _set_error_mode(_OUT_TO_STDERR);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  const auto module = GetModuleHandleW(nullptr);
  const auto gate = reinterpret_cast<decltype(&ReShadeNexusVirtualFullscreenV1)>(
      GetProcAddress(module, "ReShadeNexusVirtualFullscreenV1"));
  const auto read = reinterpret_cast<decltype(&ReShadeNexusReadVirtualFullscreenV1)>(
      GetProcAddress(module, "ReShadeNexusReadVirtualFullscreenV1"));
  const auto policy = reinterpret_cast<decltype(&ReShadeNexusSetFullscreenPolicyV1)>(
      GetProcAddress(module, "ReShadeNexusSetFullscreenPolicyV1"));
  const auto select_chain = reinterpret_cast<decltype(&ReShadeNexusSelectFullscreenV1)>(
      GetProcAddress(module, "ReShadeNexusSelectFullscreenV1"));
  assert(gate && read && policy && select_chain && !gate(nullptr) && !read(nullptr));
  reshade::api::swapchain first, second;
  {
    nexus_fullscreen::presentation disabled(&first);
    assert(!select_chain(&first, fixture_window));
  }
  policy(TRUE);
  auto generation = nexus_fullscreen::policy.load();
  bool tagged = false;
  assert(!gate(&first));
  assert(nexus_fullscreen::dispatch(&first, true, &tagged, [&] {
    assert(!gate(&second));
    std::thread([&] { assert(!gate(&first)); }).join();
    bool nested = true;
    assert(!nexus_fullscreen::dispatch(&second, true, &nested, [&] {
      assert(!gate(&first) && gate(&second));
      return false;
    }));
    assert(!nested);
    return gate(&first);
  }));
  assert(tagged && !gate(&first) && !read(&first));
  nexus_fullscreen::dispatch(&first, false, &tagged, [&] { return gate(&first); });
  assert(!tagged);
  assert(!nexus_fullscreen::dispatch(&first, true, nullptr, [&] { return gate(&first); }));

  using reshade::Reply;
  TestDxgi real;
  DXGISwapChain chain{&real, &first};
  chain._orig_desc.Windowed = -1;
  chain._orig_desc.BufferDesc.RefreshRate = {60000, 1001};
  real.exclusive = TRUE;
  chain.nexus_confirm_creation(generation);
  assert(!read(&first));
  real.exclusive = FALSE;
  chain.nexus_confirm_creation(generation);
  assert(read(&first) && !read(&second));
  BOOL full = FALSE;
  TestOutput* output = nullptr;
  assert(chain.GetFullscreenState(&full, &output) == S_OK && full && output == &chain.output);
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC mode = {};
  assert(chain.GetFullscreenDesc(&mode) == S_OK && !mode.Windowed && mode.RefreshRate.Denominator == 1001);
  DXGI_MODE_DESC target = {};
  target.RefreshRate = {120, 1};
  assert(chain.ResizeTarget(nullptr) == DXGI_ERROR_INVALID_CALL);
  assert(chain.ResizeTarget(&target) == S_OK && real.targets == 0);
  DXGI_SWAP_CHAIN_DESC desc = {};
  assert(chain.GetDesc(&desc) == S_OK && !desc.Windowed && desc.BufferDesc.RefreshRate.Numerator == 120);
  assert(real.GetDesc(&desc) == S_OK && desc.Windowed);
  real.set = E_FAIL;
  assert(chain.SetFullscreenState(FALSE, nullptr) == E_FAIL && read(&first));
  real.set = S_OK;
  assert(chain.SetFullscreenState(FALSE, nullptr) == S_OK && !read(&first));
  assert(chain.ResizeTarget(&target) == S_OK && real.targets == 1);
  reshade::reply = Reply::other_addon;
  assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && !read(&first));
  assert(chain.GetFullscreenState(&full, nullptr) == S_OK && full);
  assert(chain.GetFullscreenDesc(&mode) == S_OK && mode.Windowed);
  reshade::reply = Reply::pass;
  assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && real.exclusive && !read(&first));
  reshade::reply = Reply::nexus;
  real.set = E_FAIL;
  assert(chain.SetFullscreenState(TRUE, nullptr) == E_FAIL && real.exclusive && !read(&first));
  real.set = S_OK;
  assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && !real.exclusive && read(&first));
  const int calls = real.transitions;
  assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && real.transitions == calls);
  real.get = E_FAIL;
  mode.Windowed = TRUE;
  assert(chain.GetFullscreenDesc(&mode) == E_FAIL && mode.Windowed);
  assert(chain.SetFullscreenState(TRUE, nullptr) == E_FAIL && !read(&first));
  real.get = S_OK;
  assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && read(&first));

  Test9 physical;
  reshade::api::swapchain* previous;
  {
    Direct3DSwapChain9 nine;
    nine._orig = &physical;
    previous = &nine;
    D3DPRESENT_PARAMETERS original = {}, reported = {};
    original.BackBufferWidth = 1920;
    original.BackBufferHeight = 1080;
    original.FullScreen_RefreshRateInHz = 85;
    original.BackBufferFormat = D3DFMT_X8R8G8B8;
    nine.nexus_confirm_creation(original, nullptr, generation);
    assert(!read(&nine));
    physical.actual.Windowed = TRUE;
    nine.nexus_confirm_creation(original, nullptr, generation);
    assert(read(&nine) && read(&first));
    assert(nine.GetPresentParameters(&reported) == D3D_OK && !reported.Windowed && reported.FullScreen_RefreshRateInHz == 85);
    assert(physical.actual.Windowed && !physical.actual.FullScreen_RefreshRateInHz);
    D3DDISPLAYMODE display = {};
    assert(nine.GetDisplayMode(&display) == D3D_OK && display.Width == 1920 && display.RefreshRate == 85);
    policy(FALSE);
    assert(!read(&first) && !read(&nine));
    assert(chain.GetFullscreenState(&full, &output) == S_OK && !full && !output);
    assert(chain.GetDesc(&desc) == S_OK && desc.Windowed);
    assert(chain.GetFullscreenDesc(&mode) == S_OK && mode.Windowed);
    assert(chain.ResizeTarget(&target) == S_OK && real.targets == 2);
    assert(nine.GetPresentParameters(&reported) == D3D_OK && reported.Windowed);
    policy(TRUE);
    chain.nexus_confirm_creation(generation);
    nine.nexus_confirm_creation(original, nullptr, generation);
    assert(!read(&first) && !read(&nine) && !chain._nexus.update(mode));
    generation = nexus_fullscreen::policy.load();
    chain.nexus_confirm_creation(generation);
    assert(read(&first));
    physical.result = D3DERR_DEVICELOST;
    nine.nexus_confirm_creation(original, nullptr, generation);
    assert(!read(&nine) && read(&first));
    physical.result = D3D_OK;
    D3DDISPLAYMODEEX ex = {sizeof(ex), 1280, 720, 75, D3DFMT_X8R8G8B8, D3DSCANLINEORDERING_PROGRESSIVE};
    nine.nexus_confirm_creation(original, &ex, generation);
    D3DDISPLAYMODEEX result = {};
    assert(nine.GetDisplayModeEx(&result, nullptr) == D3D_OK && result.RefreshRate == 75 &&
           result.Height == 720 && result.ScanLineOrdering == D3DSCANLINEORDERING_PROGRESSIVE);
  }
  assert(!read(previous) && read(&first));
  reshade::reply = Reply::pass;
  assert(chain.SetFullscreenState(FALSE, nullptr) == S_OK && !read(&first));
  assert(!select_chain(&first, fixture_window));
  real.exclusive = TRUE;
  {
    nexus_fullscreen::presentation frame(&first);
    assert(!select_chain(&second, fixture_window) && !select_chain(&first, nullptr));
    {
      nexus_fullscreen::presentation nested(&second);
      assert(!select_chain(&second, fixture_window) && !select_chain(&first, fixture_window));
    }
    const int before = real.transitions;
    assert(select_chain(&first, HWND_MESSAGE));
    chain.nexus_finish_present(frame, S_OK, 0);
    assert(select_chain(&first, fixture_window));
    chain.nexus_finish_present(frame, S_OK, DXGI_PRESENT_DO_NOT_WAIT);
    chain.nexus_finish_present(frame, S_OK, DXGI_PRESENT_TEST);
    chain.nexus_finish_present(frame, DXGI_STATUS_OCCLUDED, 0);
    real.effect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    chain.nexus_finish_present(frame, S_OK, 0);
    real.effect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    chain.nexus_finish_present(frame, S_OK, 0);
    real.effect = DXGI_SWAP_EFFECT_DISCARD;
    foreground = nullptr;
    chain.nexus_finish_present(frame, S_OK, 0);
    foreground = fixture_window;
    std::thread([&] {
      assert(!select_chain(&first, fixture_window));
      chain.nexus_finish_present(frame, S_OK, 0);
    }).join();
    chain._orig_desc.Windowed = TRUE;
    chain.nexus_finish_present(frame, S_OK, 0);
    chain._orig_desc.Windowed = -1;
    assert(real.transitions == before && real.exclusive && !read(&first));
    real.set = DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
    chain.nexus_finish_present(frame, S_OK, 0);
    assert(real.exclusive && !read(&first));
    real.set = S_OK;
    real.keep_exclusive = true;
    chain.nexus_finish_present(frame, S_OK, 0);
    assert(real.exclusive && !read(&first));
    real.keep_exclusive = false;
    chain.nexus_finish_present(frame, S_OK, 0);
    assert(!real.exclusive && read(&first) && !g_in_dxgi_runtime);
    policy(FALSE);
    assert(!read(&first) && chain.GetFullscreenState(&full, nullptr) == S_OK && !full);
    assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && real.exclusive);
    policy(TRUE);
    chain.nexus_finish_present(frame, S_OK, 0);
    assert(real.exclusive && !read(&first));
  }
  chain.replace_request = true;
  assert(chain.Present(1, 0) == S_OK && real.exclusive && !read(&first));
  chain.replace_request = false;
  assert(chain.Present(1, 0) == S_OK && !real.exclusive && read(&first));
  assert(!select_chain(&first, fixture_window) && !g_in_dxgi_runtime);
  policy(FALSE);
  assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && real.exclusive);
  policy(TRUE);
  DXGI_PRESENT_PARAMETERS parameters = {};
  assert(chain.Present1(1, 0, &parameters) == S_OK && !real.exclusive && read(&first));
  assert(!select_chain(&first, fixture_window) && !g_in_dxgi_runtime);
  policy(FALSE);
  assert(chain.SetFullscreenState(TRUE, nullptr) == S_OK && real.exclusive);
  policy(TRUE);
  {
    nexus_fullscreen::presentation frame(&first);
    assert(select_chain(&first, fixture_window));
    real.on_set = [] { ReShadeNexusSetFullscreenPolicyV1(FALSE); };
    chain.nexus_finish_present(frame, S_OK, 0);
    assert(!real.exclusive && !read(&first) && !g_in_dxgi_runtime);
  }
  return 0;
}
