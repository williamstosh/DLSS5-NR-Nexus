/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/source_borderless.hpp"

#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "parity_receipt.hpp"

namespace boundary = renodx::addons::dlss5::bridge::borderless;
template class boundary::Controller<boundary::Desktop>;

namespace {
using boundary::Bounds;
using boundary::Same;

void Require(bool pass, const char* reason) {
  if (pass) return;
  std::fprintf(stderr, "FAIL %s\n", reason);
  std::exit(1);
}

struct Window {
  DWORD owner = 9;
  bool foreground = true;
  bool eligible = true;
  bool constrain = false;
  bool fixed_size = false;
  uintptr_t marker = 0;
  SUBCLASSPROC guard = nullptr;
  uintptr_t guard_id = 0;
  DWORD frame = 0;
  int positions = 0;
  Bounds bounds{0x14080000, 0, {462, 185, 3378, 1908}, {462, 185, 3378, 1908}, {0, 0, 3840, 2160}};

  HWND Handle() noexcept { return reinterpret_cast<HWND>(this); }
};

struct Ticket {
  HOOKPROC callback = nullptr;
  MSG message{};
};

struct Mock {
  static inline DWORD thread = 4;
  static inline int scopes = 0, posted = 0;
  static inline bool reject = false, reject_once = false, busy = false, reachable = true;
  static inline bool refuse_guard = false, same_screen = true;
  static inline bool decorated = false;
  static inline bool reject_dpi = false, reject_read = false, reject_style = false, reject_position = false;
  static inline unsigned clocks = 0;
  static inline uint64_t tick = 1;
  static inline UINT dpi = 288;
  static inline RECT desktop{-2560, -250, 3840, 2160};
  static inline RECT clip = desktop;
  static inline Ticket pending;
  static inline void (*reenter)() = nullptr;
  static inline void (*on_style)() = nullptr;
  static inline void (*forward)(LPARAM) = nullptr;

  struct PhysicalPixels {
    PhysicalPixels() { Require(++scopes == 1, "non-recursive DPI scope"); }
    explicit operator bool() const noexcept { return !reject_dpi; }
    ~PhysicalPixels() { --scopes; }
  };
  static DWORD Thread() { return thread; }
  static uint64_t Clock() { ++clocks; return tick; }
  static bool Busy() { return busy; }
  static bool Reachable(const RECT&) { return reachable; }
  static UINT Dpi(HWND hwnd) { Get(hwnd); return dpi; }
  static bool Adjust(HWND hwnd, DWORD style, DWORD, UINT scale, RECT* frame, RECT* work) {
    auto& window = Get(hwnd);
    Require(style == window.bounds.style && dpi == scale, "adjust with restored style and original DPI");
    if (!decorated) return false;
    *work = window.bounds.monitor;
    work->bottom -= 40;
    *frame = {-8, -31, frame->right + 8, frame->bottom + 8};
    return true;
  }
  static bool Clip(RECT* cursor, RECT* area) {
    *cursor = clip;
    *area = desktop;
    return true;
  }
  static DWORD Owner(HWND hwnd) { return reinterpret_cast<Window*>(hwnd)->owner; }
  static bool Foreground(HWND hwnd) { return reinterpret_cast<Window*>(hwnd)->foreground; }
  static bool Eligible(HWND hwnd) { return Get(hwnd).eligible; }
  static Window& Get(HWND hwnd) {
    Require(thread == Owner(hwnd) && scopes == 1, "owner thread in physical pixels");
    return *reinterpret_cast<Window*>(hwnd);
  }
  static bool Read(HWND hwnd, Bounds* bounds) {
    if (reject_read) return false;
    *bounds = Get(hwnd).bounds;
    return true;
  }
  static bool Style(HWND hwnd, int field, DWORD value) {
    if (reject_style) return false;
    auto& bounds = Get(hwnd).bounds;
    (field == GWL_STYLE ? bounds.style : bounds.extended) = value;
    if (auto callback = std::exchange(on_style, nullptr)) callback();
    return true;
  }
  static bool Position(HWND hwnd, const RECT* frame, bool constrained = false) {
    auto& window = Get(hwnd);
    ++window.positions;
    if (reject_position) return false;
    if (frame) {
      if (window.fixed_size && !constrained && Same(*frame, window.bounds.monitor)) return true;
      window.bounds.frame = window.bounds.client = *frame;
      if (decorated && !(window.bounds.style & WS_POPUP)) {
        window.bounds.client = {frame->left + 8, frame->top + 31, frame->right - 8, frame->bottom - 8};
      }
      if (window.constrain && Same(*frame, window.bounds.monitor)) --window.bounds.client.right;
    }
    if (auto callback = std::exchange(reenter, nullptr)) callback();
    return true;
  }
  static bool Mark(HWND hwnd, uintptr_t id) {
    if (Get(hwnd).marker) return false;
    Get(hwnd).marker = id;
    return true;
  }
  static bool Owns(HWND hwnd, uintptr_t id) { return Get(hwnd).marker == id; }
  static void Forget(HWND hwnd) { Get(hwnd).marker = 0; }
  static bool Guard(HWND hwnd, SUBCLASSPROC callback, uintptr_t id, DWORD frame) {
    auto& window = Get(hwnd);
    Require(!window.guard && window.marker == id && window.foreground && window.eligible, "only guard the selected owner");
    if (refuse_guard) return false;
    window.guard = callback;
    window.guard_id = id;
    window.frame = frame;
    return true;
  }
  static void Unguard(HWND hwnd, SUBCLASSPROC callback, uintptr_t id) {
    auto& window = Get(hwnd);
    Require(window.guard == callback && window.guard_id == id, "detach own guard");
    window.guard = nullptr;
  }
  static LRESULT Forward(HWND, UINT, WPARAM, LPARAM data) {
    if (auto callback = std::exchange(forward, nullptr)) callback(data);
    return 85;
  }
  static bool SameScreen(HWND, const WINDOWPOS&) { return same_screen; }
  static void Send(Window& window, UINT message, WPARAM param, void* data, LRESULT expected = 85) {
    Require(window.guard != nullptr, "guard installed");
    const auto previous = std::exchange(thread, window.owner);
    const auto scope = std::exchange(scopes, 1);
    Require(window.guard(window.Handle(), message, param, reinterpret_cast<LPARAM>(data),
                         window.guard_id, window.frame) == expected, "unexpected subclass result");
    scopes = scope;
    thread = previous;
  }
  static HHOOK Post(HWND hwnd, DWORD owner, WPARAM tag, LPARAM serial, HOOKPROC callback) {
    Require(!pending.callback && owner == Owner(hwnd) && owner, "single valid owner message");
    ++posted;
    if (reject || std::exchange(reject_once, false)) return nullptr;
    pending = {callback, {hwnd, WM_NULL, tag, serial}};
    return reinterpret_cast<HHOOK>(&pending);
  }
  static void Cancel(HHOOK) { pending = {}; }
  static LRESULT Next(int, WPARAM, LPARAM) { return 0; }
  static void Fire(Ticket ticket = pending, WPARAM flags = PM_REMOVE, DWORD caller = 0) {
    Require(ticket.callback != nullptr, "missing message");
    const auto previous = std::exchange(thread, caller ? caller : Owner(ticket.message.hwnd));
    ticket.callback(HC_ACTION, flags, reinterpret_cast<LPARAM>(&ticket.message));
    Require(!scopes, "DPI restored");
    thread = previous;
  }
};

using Controller = boundary::Controller<Mock>;
int first, second;

void Poll(Window& window) {
  Mock::tick += 500;
  for (int i = 0; i < 8; ++i) Controller::Select(&first, window.Handle());
}

void PhysicalBounds() {
  Window a;
  const auto initial = a.bounds;
  Controller::Select(nullptr, a.Handle());
  Require(!Mock::pending.callback, "ignore missing swapchain");
  a.foreground = false;
  Controller::Select(&first, a.Handle());
  Require(!Mock::pending.callback, "ignore inactive window");
  a.foreground = true;
  Poll(a);
  a.foreground = false;
  Mock::Fire();
  Require(!Mock::pending.callback && !a.positions, "focus lost before owner dispatch");
  a.foreground = true;
  Poll(a);
  Mock::Fire(Mock::pending, PM_NOREMOVE);
  Mock::Fire(Mock::pending, PM_REMOVE, 4);
  Require(!a.positions, "ignore peek and wrong thread");
  Mock::Fire();
  auto receipt = Controller::Select(&first, a.Handle());
  Require(receipt && receipt->result == S_OK && Same(receipt->original, initial.client)
              && Same(receipt->target, initial.monitor) && Same(receipt->client, initial.monitor)
              && (a.bounds.style & WS_POPUP) && a.marker && receipt->dpi == 288 && receipt->positioned
              && std::string_view(receipt->clip) == "virtual-screen", "exact 3840x2160 physical client");
  const auto posted = Mock::posted;
  const auto clocks = Mock::clocks;
  Controller::Release(&second, false);
  for (int i = 0; i < 512; ++i) {
    a.foreground = !a.foreground;
    Require(!Controller::Select(&first, a.Handle()), "one receipt per selection");
  }
  Require(posted == Mock::posted && a.positions == 1 && Mock::clocks - clocks <= 65 && !a.guard, "no per-frame contention");
  Mock::thread = a.owner;
  Mock::reject = true;
  Controller::Shutdown();
  Mock::reject = false;
  Mock::thread = 4;
  Require(!Mock::pending.callback && !a.marker && Same(a.bounds.frame, initial.frame)
              && a.bounds.style == initial.style, "synchronous owner shutdown");
}

void Rebind() {
  Window a, b;
  b.owner = 8;
  b.bounds.extended = WS_EX_CLIENTEDGE;
  b.bounds.monitor = {-2560, -250, 0, 1190};
  Controller::Select(&first, a.Handle());
  const auto stale = Mock::pending;
  Controller::Select(&second, b.Handle());
  Mock::Fire(stale);
  Mock::Fire();
  Require(!a.positions && Same(b.bounds.client, b.bounds.monitor) && !b.bounds.extended, "retarget to second screen");
  b.bounds.extended |= WS_EX_TOPMOST;
  const RECT moved{10, 15, 1550, 920};
  b.bounds.frame = moved;
  Controller::Shutdown();
  Require(b.marker && Mock::pending.callback, "non-owner shutdown defers");
  Mock::Fire();
  Require(!b.marker && Same(b.bounds.frame, moved) && b.bounds.extended == (WS_EX_TOPMOST | WS_EX_CLIENTEDGE),
          "preserve external move and unrelated style");
}

void DynamicModes() {
  Window a;
  Mock::clip = a.bounds.client;
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  auto result = Controller::Select(&first, a.Handle());
  Require(result && std::string_view(result->clip) == "previous-client"
              && Same(result->cursor_clip, Mock::clip), "old client clip observed, not changed");
  Poll(a);
  Mock::Fire();
  Require(!Controller::Select(&first, a.Handle()) && a.positions == 1, "stable recheck does not write or report");
  a.bounds.monitor = {0, 0, 2560, 1440};
  Mock::dpi = 192;
  Mock::clip = a.bounds.monitor;
  Poll(a);
  Mock::Fire();
  result = Controller::Select(&first, a.Handle());
  Require(result && std::string_view(result->reason) == "recheck" && result->dpi == 192
              && std::string_view(result->clip) == "client" && Same(result->client, a.bounds.monitor),
          "display mode change");
  a.foreground = false;
  a.bounds.monitor = {-2560, -250, 0, 1190};
  const RECT moved{-2480, 120, -832, 1100};
  a.bounds.frame = a.bounds.client = moved;
  Mock::clip = {-1350, 410, -1349, 411};
  Poll(a);
  Require(!Mock::pending.callback, "no background enforcement");
  a.foreground = true;
  Mock::busy = true;
  Poll(a);
  Mock::Fire();
  Require(Same(a.bounds.frame, moved), "do not interrupt interactive move");
  Mock::busy = false;
  Poll(a);
  Mock::Fire();
  result = Controller::Select(&first, a.Handle());
  Require(result && std::string_view(result->clip) == "custom" && Same(result->client, a.bounds.monitor),
          "refocus and move to secondary monitor");
  const RECT resized{-2096, 112, -816, 832};
  a.bounds.frame = a.bounds.client = resized;
  a.bounds.style = WS_VISIBLE | WS_OVERLAPPEDWINDOW;
  Controller::Release(&first, true);
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  result = Controller::Select(&first, a.Handle());
  Require(result && std::string_view(result->reason) == "reset" && Same(result->client, a.bounds.monitor),
          "game reset immediately requests owner check");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  result = Controller::Select(nullptr, nullptr);
  Require(result && std::string_view(result->reason) == "restore" && Same(a.bounds.frame, resized)
              && a.bounds.style == (WS_VISIBLE | WS_OVERLAPPEDWINDOW) && !a.marker,
          "return to latest game placement on mode exit");
  Mock::clip = Mock::desktop;
}

void ReentrantTransitions() {
  static Window a;
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  Controller::Select(nullptr, nullptr);
  Mock::on_style = [] {
    a.bounds.frame = a.bounds.client = {45, 95, 1250, 1010};
    Controller::Select(&first, a.Handle());
  };
  Mock::Fire();
  const RECT external{45, 95, 1250, 1010};
  Require(Same(a.bounds.frame, external), "reentrant selection cancels obsolete restore");
  Mock::Fire();
  Require(Same(a.bounds.client, a.bounds.monitor), "latest request applies");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Require(Same(a.bounds.frame, external) && !a.marker, "preserve reentrant external placement");
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  Mock::reachable = false;
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Mock::reachable = true;
  Require(Same(a.bounds.frame, a.bounds.monitor) && !a.marker, "do not move to disconnected display");
}

void FixedSize() {
  Window a;
  a.bounds.style = WS_VISIBLE | WS_CLIPSIBLINGS;
  a.bounds.extended = WS_EX_CLIENTEDGE;
  a.fixed_size = true;
  const auto initial = a.bounds;
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  auto applied = Controller::Select(&first, a.Handle());
  Require(applied && applied->result == S_OK && applied->constrained && a.positions == 2
              && Same(a.bounds.client, a.bounds.monitor) && a.bounds.style == initial.style
              && !a.bounds.extended, "honor plain legacy style and resolve size negotiation");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Require(Same(a.bounds.frame, initial.frame) && a.bounds.style == initial.style
              && a.bounds.extended == initial.extended && !a.marker, "restore legacy frame");
}

void SourceSize() {
  static Window a;
  const RECT source{960, 573, 2880, 1653};
  a.bounds.frame = a.bounds.client = source;
  const auto leave = [&] {
    Controller::Select(nullptr, nullptr);
    Mock::Fire();
    Require(!a.guard && !a.marker && Same(a.bounds.client, source), "restore without a size filter");
  };
  Controller::Select(&first, a.Handle(), true, {1920, 1080});
  Mock::reenter = [] {
    WINDOWPOS p{a.Handle(), nullptr, 0, 0, 3840, 2160, SWP_FRAMECHANGED};
    Mock::Send(a, WM_SIZE, SIZE_RESTORED, reinterpret_cast<void*>(MAKELPARAM(3840, 2160)));
    const auto pass_size = [] {
      Mock::forward = [](LPARAM) {
        Mock::Send(a, WM_SIZE, SIZE_RESTORED, reinterpret_cast<void*>(MAKELPARAM(3840, 2160)));
      };
    };
    auto other = p;
    other.hwnd = nullptr;
    pass_size();
    Mock::Send(a, WM_WINDOWPOSCHANGED, 0, &other);
    other = p;
    --other.cx;
    pass_size();
    Mock::Send(a, WM_WINDOWPOSCHANGED, 0, &other);
    Mock::forward = [](LPARAM) {
      auto* target = reinterpret_cast<void*>(MAKELPARAM(3840, 2160));
      Mock::Send(a, WM_SIZE, SIZE_MINIMIZED, target);
      Mock::Send(a, WM_SIZE, SIZE_MAXIMIZED, target);
      Mock::Send(a, WM_SIZE, SIZE_RESTORED, reinterpret_cast<void*>(MAKELPARAM(1920, 1080)));
      for (auto message : {WM_MOVE, WM_DPICHANGED, WM_ACTIVATE, WM_SYSCOMMAND, WM_WINDOWPOSCHANGED}) {
        Mock::forward = [](LPARAM) {
          Mock::Send(a, WM_SIZE, SIZE_RESTORED, reinterpret_cast<void*>(MAKELPARAM(3840, 2160)));
        };
        Mock::Send(a, message, 0, nullptr);
      }
      Mock::Send(a, WM_SIZE, SIZE_RESTORED, target, 0);
      Mock::Send(a, WM_SIZE, SIZE_RESTORED, target);
    };
    Mock::Send(a, WM_WINDOWPOSCHANGED, 0, &p);
  };
  Mock::Fire();
  auto applied = Controller::Select(&first, a.Handle(), true, {1920, 1080});
  Require(applied && applied->result == S_OK && applied->size_scoped && applied->size_observed
              && applied->size_filtered && Same(applied->client, a.bounds.monitor) && !a.guard,
          "one exact resize notification filtered while the physical client fills the monitor");
  a.bounds.frame = a.bounds.client = source;
  Controller::Release(&first, true);
  Controller::Select(&first, a.Handle(), true);
  Mock::Fire();
  applied = Controller::Select(&first, a.Handle(), true);
  Require(applied && applied->result == S_OK && !applied->size_scoped && !a.guard, "no native size after reset");
  leave();

  const auto unfiltered = [&](bool enabled, const char* reason) {
    Controller::Select(&first, a.Handle(), enabled, {1920, 1080});
    Mock::Fire();
    applied = Controller::Select(&first, a.Handle(), enabled, {1920, 1080});
    Require(applied && applied->result == S_OK && !applied->size_scoped && !a.guard, reason);
    leave();
  };
  unfiltered(false, "default placement");
  --a.bounds.client.right;
  unfiltered(true, "different aspect ratio");
  Mock::same_screen = false;
  unfiltered(true, "other display");
  Mock::same_screen = true;
  Mock::refuse_guard = true;
  unfiltered(true, "subclass refusal leaves ordinary positioning intact");
  Mock::refuse_guard = false;
  Controller::Select(&first, a.Handle(), true, {1920, 1080});
  unfiltered(false, "option disabled before owner dispatch");

  Controller::Select(&first, a.Handle(), true, {1920, 1080});
  Mock::reenter = [] {
    WINDOWPOS p{a.Handle(), nullptr, 0, 0, 3840, 2160, SWP_FRAMECHANGED};
    Mock::forward = [](LPARAM) {
      Controller::Select(&second, a.Handle(), true, {1920, 1080});
      Mock::Send(a, WM_SIZE, SIZE_RESTORED, reinterpret_cast<void*>(MAKELPARAM(3840, 2160)));
    };
    Mock::Send(a, WM_WINDOWPOSCHANGED, 0, &p);
  };
  Mock::Fire();
  applied = Controller::Select(&second, a.Handle(), true, {1920, 1080});
  Require(applied && applied->size_scoped && applied->size_observed && !applied->size_filtered && !a.guard,
          "same HWND rebound to another chain during placement");
  leave();

  Controller::Select(&first, a.Handle(), true, {1920, 1080});
  Mock::reject_position = true;
  Mock::Fire();
  Mock::reject_position = false;
  const auto failed = Controller::Select(&first, a.Handle(), true, {1920, 1080});
  Require(failed && FAILED(failed->result) && failed->size_scoped && !failed->size_observed && !failed->size_filtered
              && !a.guard && Same(a.bounds.client, source), "position failure propagates with the subclass detached");
  leave();

  Controller::Select(&first, a.Handle(), true, {1920, 1080});
  Mock::reenter = [] { Mock::Send(a, WM_NCDESTROY, 0, nullptr); };
  Mock::Fire();
  applied = Controller::Select(&first, a.Handle(), true, {1920, 1080});
  Require(applied && FAILED(applied->result) && applied->size_scoped && !a.guard && !a.marker,
          "destroy during placement invalidates the lease and detaches once");
  Controller::Select(nullptr, nullptr);
}

void SourceRebuild() {
  static Window a;
  const auto place = [](SIZE source, bool filtered) {
    Require(!a.guard, "no subclass during the game's own resize");
    Controller::Release(&first, true);
    Controller::Select(&first, a.Handle(), true, source);
    if (filtered) {
      Mock::reenter = [] {
        WINDOWPOS p{a.Handle(), nullptr, 0, 0, 3840, 2160, SWP_FRAMECHANGED};
        Mock::forward = [](LPARAM) {
          Mock::Send(a, WM_SIZE, SIZE_RESTORED, reinterpret_cast<void*>(MAKELPARAM(3840, 2160)), 0);
        };
        Mock::Send(a, WM_WINDOWPOSCHANGED, 0, &p);
      };
    }
    Mock::Fire();
    const auto applied = Controller::Select(&first, a.Handle(), true, source);
    Require(applied && applied->result == S_OK && std::string_view(applied->reason) == "reset"
                && applied->size_scoped == filtered && applied->size_filtered == filtered
                && !a.guard && !applied->constrained && Same(a.bounds.client, a.bounds.monitor),
            "validated reset applies exactly once without a persistent guard");
  };
  const auto start = [] {
    a = {};
    a.bounds.frame = a.bounds.client = a.bounds.monitor;
    Controller::Select(&first, a.Handle(), true, {3840, 2160});
    Mock::Fire();
    const auto first_apply = Controller::Select(&first, a.Handle(), true, {3840, 2160});
    Require(first_apply && first_apply->result == S_OK && !first_apply->size_scoped, "native-size initial lease");
  };
  start();
  Mock::decorated = true;
  for (const SIZE dims : {SIZE{960, 540}, SIZE{960, 540}, SIZE{1280, 720}}) {
    a.bounds.frame = a.bounds.client = {3840 - dims.cx, 2160 - dims.cy, 3840, 2160};
    place(dims, true);
  }
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  const auto restored = Controller::Select(nullptr, nullptr);
  Require(restored && restored->result == S_OK && !a.marker && !a.guard
              && Same(a.bounds.frame, {2544, 1361, 3840, 2120}) && Same(a.bounds.client, {2552, 1392, 3832, 2112}),
          "restore resized decorated window with its real client area inside the work area");
  Mock::decorated = false;

  start();
  a.bounds.frame = a.bounds.client = {0, 0, 996, 643};
  place({960, 540}, false);
  a.bounds.frame = a.bounds.client = {0, 0, 960, 540};
  ++Mock::dpi;
  place({960, 540}, false);
  a.bounds.frame = a.bounds.client = {0, 0, 1280, 720};
  place({960, 540}, false);
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  --Mock::dpi;
  Require(!a.marker && !a.guard && Same(a.bounds.frame, {0, 0, 1280, 720}), "ordinary restore on uncertain sizing");
}

void StartupFrame() {
  static Window a;
  Controller::Select(&first, a.Handle());
  Mock::on_style = [] {
    a.bounds.frame = {-2, -2, 1026, 770};
    a.bounds.client = {0, 0, 1024, 768};
    a.bounds.style = WS_VISIBLE | WS_CLIPSIBLINGS;
    a.bounds.extended = WS_EX_CLIENTEDGE;
  };
  Mock::Fire();
  const auto first_try = Controller::Select(&first, a.Handle());
  Require(first_try && first_try->reframed && !a.marker && !Mock::pending.callback, "respect synchronous startup reframe");
  Poll(a);
  Mock::reenter = [] {
    WINDOWPOS p{a.Handle(), nullptr, 0, 0, 1024, 768, 0};
    Mock::Send(a, WM_WINDOWPOSCHANGING, 0, &p);
    if (!(p.flags & SWP_NOSIZE)) a.bounds.client = {0, 0, 1024, 768};
  };
  Mock::Fire();
  const auto second_try = Controller::Select(&first, a.Handle());
  Require(second_try && second_try->result == S_OK && second_try->constrained && a.guard && Same(a.bounds.client, a.bounds.monitor),
          "retry against settled startup frame");
  STYLESTRUCT edge{0, WS_EX_CLIENTEDGE | WS_EX_TOPMOST};
  Mock::Send(a, WM_STYLECHANGING, static_cast<WPARAM>(GWL_EXSTYLE), &edge);
  Require(edge.styleNew == WS_EX_TOPMOST, "legacy client edge cannot shrink successful reframe");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  const RECT adopted{-2, -2, 1026, 770};
  Require(!a.guard && Same(a.bounds.frame, adopted) && (a.bounds.extended & WS_EX_CLIENTEDGE), "restore game-owned placement");
}

void ExactSnapback() {
  static Window a;
  constexpr RECT legacy{0, 0, 1024, 768};
  const auto shrink = [] {
    WINDOWPOS p{a.Handle(), nullptr, 0, 0, 1024, 768, SWP_NOACTIVATE};
    if (a.guard) {
      Mock::Send(a, WM_WINDOWPOSCHANGING, 0, &p);
    }
    if (!(p.flags & SWP_NOSIZE)) {
      a.bounds.frame = a.bounds.client = {0, 0, 1024, 768};
    }
  };
  const auto start = [&] {
    a = {};
    a.bounds.style = WS_VISIBLE | WS_CLIPSIBLINGS;
    a.bounds.frame = a.bounds.client = legacy;
    a.fixed_size = true;
    Controller::Select(&first, a.Handle());
    Mock::reenter = shrink;
    Mock::tick += 500;
    Mock::Fire();
    const auto attempt = Controller::Select(&first, a.Handle());
    Require(attempt && FAILED(attempt->result) && attempt->constrained && attempt->reframed
                && std::string_view(attempt->step) == "snapback" && Same(attempt->observed_client, legacy)
                && Same(a.bounds.frame, legacy) && a.positions == 2 && a.marker && !a.guard,
            "repeated exact legacy frame remains a failed placement, with identity retained");
    for (int i = 0; i < 16; ++i) {
      Controller::Select(&first, a.Handle());
    }
    Require(!Mock::pending.callback, "do not retry synchronously after a slow size callback");
  };
  start();
  a.foreground = false;
  Poll(a);
  Require(!Mock::pending.callback, "deferred conflict never activates a background game");
  a.foreground = true;
  Poll(a);
  a.foreground = false;
  Mock::Fire();
  Require(!a.guard && a.positions == 2, "focus lost before deferred placement");
  a.foreground = true;
  Poll(a);
  Mock::reenter = shrink;
  Mock::Fire();
  const auto retry = Controller::Select(&first, a.Handle());
  Require(retry && retry->result == S_OK && retry->constrained && a.guard && a.positions == 3
              && Same(a.bounds.client, a.bounds.monitor) && Same(a.bounds.frame, a.bounds.monitor),
          "guard resolves nested resize at 3840x2160 on the next foreground dispatch");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Require(!a.guard && !a.marker && Same(a.bounds.frame, legacy), "restore the original 1024x768 placement");

  start();
  Poll(a);
  a.bounds.frame = a.bounds.client = {50, 100, 1074, 868};
  Mock::Fire();
  Require(!a.guard && Same(a.bounds.client, a.bounds.monitor), "a move invalidates the old size conflict");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Require(a.bounds.frame.left == 50 && a.bounds.frame.top == 100 && !a.marker, "preserve the intervening move");

  start();
  Poll(a);
  a.marker = 0;
  Mock::Fire();
  Require(!a.guard && a.positions == 2, "no delayed write on a recycled HWND");
  Controller::Select(nullptr, nullptr);

  for (const bool refuse : {false, true}) {
    start();
    Poll(a);
    Mock::refuse_guard = refuse;
    Mock::reenter = [] { a.bounds.frame = a.bounds.client = {0, 0, 1024, 768}; };
    Mock::Fire();
    Mock::refuse_guard = false;
    const auto failure = Controller::Select(&first, a.Handle());
    Poll(a);
    Require(failure && FAILED(failure->result) && !failure->reframed && !a.guard && !a.marker
                && !Mock::pending.callback && a.positions == (refuse ? 4 : 3),
            "persistent snapback exhausts the single deferred retry even if the subclass is bypassed");
    Controller::Select(nullptr, nullptr);
  }

  a.constrain = true;
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  const auto clipped = Controller::Select(&first, a.Handle());
  Poll(a);
  Require(clipped && FAILED(clipped->result) && clipped->constrained && !clipped->reframed
              && Same(a.bounds.frame, legacy) && !a.marker && !a.guard && !Mock::pending.callback,
          "clipping after size negotiation still rolls back without a retry");
  Controller::Select(nullptr, nullptr);
}

void CompetingWriter() {
  static Window a;
  const RECT legacy{20, 87, 660, 567};
  const auto conflict = [&] {
    Controller::Select(&first, a.Handle());
    Mock::Fire();
    Require(!a.guard, "no guard on initial placement");
    for (int i = 0; i < 2; ++i) {
      a.bounds.frame = a.bounds.client = legacy;
      a.bounds.style = WS_VISIBLE | WS_OVERLAPPEDWINDOW;
      Poll(a);
      Mock::Fire();
      Require(Same(a.bounds.frame, a.bounds.monitor), "recheck corrects competing placement");
      if (!i) Require(!a.guard, "one external resize stays unguarded");
    }
  };
  conflict();
  constexpr auto geometry = SWP_NOSIZE | SWP_NOMOVE;
  const auto change = [&](UINT extra = 0) {
    WINDOWPOS p{a.Handle(), HWND_TOPMOST, 20, 87, 640, 480, SWP_NOACTIVATE | extra};
    Mock::Send(a, WM_WINDOWPOSCHANGING, 0, &p);
    Require(p.hwndInsertAfter == HWND_TOPMOST && (p.flags & SWP_NOACTIVATE), "preserve placement flags");
    return p.flags & geometry;
  };
  Mock::forward = [](LPARAM data) { reinterpret_cast<WINDOWPOS*>(data)->flags = SWP_NOACTIVATE; };
  Require(change() == geometry, "block same-screen resize after game procedure");
  STYLESTRUCT style{a.bounds.style, WS_VISIBLE | WS_CAPTION | WS_DISABLED};
  Mock::Send(a, WM_STYLECHANGING, static_cast<WPARAM>(GWL_STYLE), &style);
  Require(style.styleNew == (WS_VISIBLE | WS_POPUP | WS_DISABLED), "merge only controlled style bits");
  style.styleNew = WS_VISIBLE | WS_MINIMIZE | WS_CAPTION;
  Mock::Send(a, WM_STYLECHANGING, static_cast<WPARAM>(GWL_STYLE), &style);
  Require(style.styleNew & WS_CAPTION, "allow minimize transition");
  a.foreground = false;
  Require(!change(), "inactive owner yields");
  a.foreground = true;
  a.eligible = false;
  Require(!change(), "minimized owner yields");
  a.eligible = true;
  Mock::busy = true;
  Require(!change(), "menu and drag yield");
  Mock::busy = false;
  Mock::same_screen = false;
  Require(!change(), "allow moving to another monitor");
  Mock::same_screen = true;
  Require(!change(SWP_HIDEWINDOW) && !change(SWP_SHOWWINDOW), "allow visibility changes");
  for (const auto message : {WM_DPICHANGED, WM_ACTIVATE, WM_ACTIVATEAPP, WM_NCACTIVATE, WM_KILLFOCUS, WM_SETFOCUS}) {
    Mock::forward = [](LPARAM) {
      WINDOWPOS nested{a.Handle(), nullptr, 0, 0, 920, 640, 0};
      Mock::Send(a, WM_WINDOWPOSCHANGING, 0, &nested);
      Require(!nested.flags, "allow nested DPI and focus transitions");
    };
    Mock::Send(a, message, 0, nullptr);
  }
  Mock::forward = [](LPARAM) { Controller::Select(nullptr, nullptr); };
  Require(!change(), "selection withdrawn in window procedure");
  Mock::Fire();
  Require(!a.guard && !a.marker && Same(a.bounds.frame, legacy), "restore latest game placement after conflict");
  conflict();
  Mock::Send(a, WM_NCDESTROY, 0, nullptr);
  Require(!a.guard && !a.marker, "retire during non-client destroy");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Mock::refuse_guard = true;
  conflict();
  Require(!a.guard, "subclass unavailable leaves the ordinary path intact");
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Mock::refuse_guard = false;
}

void RestoreFailures() {
  Window a;
  const auto initial = a.bounds;
  for (auto* fault : {&Mock::reject_read, &Mock::reject_style, &Mock::reject_position, &Mock::reject_dpi}) {
    Controller::Select(&first, a.Handle());
    Mock::Fire();
    const auto marker = a.marker;
    Controller::Select(nullptr, nullptr);
    *fault = true;
    Mock::Fire();
    Require(marker && a.marker == marker && Mock::pending.callback, "preserve lease through failed restore");
    *fault = false;
    Mock::Fire();
    Require(!Mock::pending.callback && !a.marker && Same(a.bounds.frame, initial.frame)
                && a.bounds.style == initial.style, "complete remaining restore work");
  }
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  Mock::reject_once = true;
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Require(!a.marker && Same(a.bounds.frame, initial.frame), "retry transient restore post failure");
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  Mock::reject_position = true;
  Controller::Select(nullptr, nullptr);
  Mock::Fire();
  Mock::Fire();
  Require(a.marker && !Mock::pending.callback, "permanent failure does not spin");
  Mock::reject_position = false;
  Controller::Shutdown();
  Mock::Fire();
  Require(!a.marker && Same(a.bounds.frame, initial.frame), "shutdown resumes incomplete placement");
}

void Recovery() {
  Window a;
  const auto before = a.bounds;
  a.owner = 0;
  Controller::Select(&first, a.Handle());
  Require(!Mock::pending.callback, "foreign window");
  a.owner = 9;
  a.eligible = false;
  Poll(a);
  Mock::Fire();
  Require(!a.positions && !a.marker && !Mock::pending.callback, "ineligible secondary window");
  Controller::Release(&first, false);
  a.eligible = true;
  Controller::Select(&first, a.Handle());
  Mock::reenter = [] { Controller::Release(&first, false); };
  Mock::Fire();
  Mock::Fire();
  Require(!a.marker && Same(a.bounds.frame, before.frame) && a.positions == 2, "reentrant destroy after resize");
  a.constrain = true;
  Controller::Select(&first, a.Handle());
  Mock::reenter = [] { Controller::Release(&first, true); };
  Mock::Fire();
  auto failed = Controller::Select(&first, a.Handle());
  Require(failed && FAILED(failed->result) && !a.marker && Same(a.bounds.frame, before.frame)
              && a.bounds.style == before.style && !Mock::pending.callback, "clipped client rollback");
  Poll(a);
  Require(!Mock::pending.callback, "no retry loop from synchronous resize on failed apply");
  Controller::Release(&first, false);
  a.constrain = false;
  Controller::Select(&first, a.Handle());
  Mock::Fire();
  a.marker = 0;
  const auto positions = a.positions;
  Controller::Release(&first, false);
  Mock::Fire();
  Require(a.positions == positions, "do not restore a recycled HWND");
  Mock::reject = true;
  auto refused = Controller::Select(&first, a.Handle());
  Require(refused && FAILED(refused->result) && !Mock::pending.callback, "failed post has no hook");
  Controller::Shutdown();
}
}  // namespace

int main() {
  PhysicalBounds();
  Rebind();
  DynamicModes();
  std::puts("NR_RELEASE_PARITY cross-api-fullscreen placement inactive=ignored owner=required "
            "monitor=retargeted dpi=192 clip=preserved reset=rechecked exit=restored");
  ReentrantTransitions();
  FixedSize();
  SourceSize();
  SourceRebuild();
  StartupFrame();
  ExactSnapback();
  CompetingWriter();
  RestoreFailures();
  Recovery();
  std::puts("NR_RELEASE_PARITY cross-api-fullscreen recovery reentrant=latest clipped=rollback "
            "recycled=untouched failed-post=unhooked");
  std::printf("MOCK x%zu source borderless owner/bounds/migration/DPI/clip/reset/mode exit/rollback/teardown passed\n",
              sizeof(void*) * 8);
  nr::test::cross_api::Receipt("cross-api-borderless");
}
