/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <GL/gl.h>
#include <reshade.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#if defined(NR_NEXUS_DEV_CONTROL)
#include <cstdio>
#endif

#include "../temporal/scene_depth_direction.hpp"
#include "depth_gl_source.hpp"
#include "gl_api.hpp"

namespace renodx::addons::dlss5::bridge::depth_gl {
namespace api = reshade::api;
inline bool enabled = false;

// Suppress only our own GL calls on this thread and this current context.
class ScopedIgnore {
  inline static thread_local HGLRC current_ = nullptr;
  HGLRC previous_;

 public:
  explicit ScopedIgnore(HGLRC context = wglGetCurrentContext()) noexcept
      : previous_(std::exchange(current_, context)) {}
  ScopedIgnore(const ScopedIgnore&) = delete;
  ScopedIgnore& operator=(const ScopedIgnore&) = delete;
  ~ScopedIgnore() { current_ = previous_; }
  static bool Active() noexcept { return current_ && current_ == wglGetCurrentContext(); }
};

// ReShade's OpenGL api_object_impl casts native pointer handles directly to
// uint64_t. MSVC x86 sign-extends high-bit GDI handles; restore the native
// pointer width before comparing either HGLRC or HDC.
template <class Handle>
bool NativeEquals(Handle current, uint64_t encoded) noexcept {
  return current == reinterpret_cast<Handle>(static_cast<uintptr_t>(encoded));
}

namespace internal {
inline constexpr GLenum DEFAULT_FRAMEBUFFER = 0x8218, DEPTH_STENCIL = 0x821A, RENDERBUFFER = 0x8D41;
inline constexpr GLenum DEPTH_ATTACHMENT = 0x8D00;

// OpenGL Add-on API handles encode the target in the high 24 bits and
// the object in the low 32. The default DSV is not a texture name.
constexpr uint64_t Handle(GLenum type, GLuint name) { return (uint64_t{type} << 40) | name; }
inline constexpr uint64_t DEFAULT_DEPTH = Handle(DEFAULT_FRAMEBUFFER, DEPTH_STENCIL);

// Without DSA the 6.9.1 glDeleteTextures hook reports GL_TEXTURE.
// It can invalidate a known 2D object, never establish its target.
constexpr uint64_t InvalidationKey(uint64_t handle) {
  const auto name = static_cast<GLuint>(handle);
  return name && handle == Handle(GL_TEXTURE, name) ? Handle(GL_TEXTURE_2D, name) : handle;
}

constexpr Kind Classify(uint64_t handle) {
  if (handle == DEFAULT_DEPTH) return Kind::DEFAULT_D24S8;
  const auto name = static_cast<GLuint>(handle);
  if (name && handle == Handle(RENDERBUFFER, name)) return Kind::RENDERBUFFER_D24S8;
  if (name && handle == Handle(GL_TEXTURE_2D, name)) return Kind::TEXTURE_2D_D24S8;
  return Kind::NONE;
}

struct Scope {
  api::command_queue* queue = nullptr;
  api::command_list* list = nullptr;
  api::swapchain* chain = nullptr;
  HGLRC context = nullptr;
  HDC dc = nullptr;
  DWORD thread = 0;
  uint32_t width = 0, height = 0;
  bool operator==(const Scope&) const = default;
};

struct State {
  uint64_t handle = 0;
  GLuint framebuffer = 0;
  bool whole = false;
  GLenum comparison = GL_NEVER;
  bool local_write = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  // Only the first failing check. Later GL queries may never run.
  struct Limit {
    const char* kind = "none";
    double a = 0, b = 0, c = 0, d = 0;
  } limit;
#endif
};

struct Target {
  uint32_t width = 0, height = 0;
  bool supported = false;
  uint64_t birth = 0, frame = 0;
  GLuint framebuffer = 0;
  int direction = 0;
  bool undirected_clear = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  const char* clear_issue = "no_clear";
  State::Limit clear_limit;
#endif
};

// Per-device CPU evidence. No GL call, allocation or search over all
// resources is needed to update an existing target on a draw.
class Selection {
  inline static uint64_t serial_ = 0;  // Protected by the registry lock.
  std::unordered_map<uint64_t, Target> targets_;
  uint64_t chosen_ = 0, epoch_ = 0, previous_birth_ = 0;
  GLuint previous_fbo_ = 0;
  bool previous_reversed_ = false, invalid_ = false;
  Scope previous_scope_;
  bool pending_ = false;

  Target* Match(uint64_t handle, const State& state) {
    const auto it = targets_.find(handle);
    if (it == targets_.end()) {
      Reject("unknown_target", handle, &state);
      return nullptr;
    }
    auto& target = it->second;
    // A known smaller shadow map does not compete for the full scene.
    if (target.width != scope.width || target.height != scope.height) return nullptr;
    return &target;
  }

 public:
#if defined(NR_NEXUS_DEV_CONTROL)
  struct FrameEvidence {
    uint32_t clears = 0, writes = 0;
    const char* reject = "none";
    uint64_t handle = 0;
    int64_t fbo = -1;
    GLenum comparison = 0;
    int expected = 0;
    State::Limit limit;
  } observed;
#endif
  Scope scope;
  uint64_t frame = 0;

  void Reset() noexcept {
    scope = {};
    pending_ = false;
    frame = chosen_ = previous_birth_ = 0;
    invalid_ = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    observed = {};
#endif
  }
  bool Watching() const noexcept { return frame && !invalid_; }
#if defined(NR_NEXUS_DEV_CONTROL)
  struct Evidence {
    uint64_t chosen = 0;
    size_t targets = 0;
    bool invalid = false, pending = false, known = false, supported = false;
    int direction = 0;
  };
  Evidence InspectCurrent() const noexcept {
    Evidence e{.chosen = chosen_, .targets = targets_.size(), .invalid = invalid_, .pending = pending_};
    if (const auto it = targets_.find(DEFAULT_DEPTH); it != targets_.end()) {
      e.known = true;
      e.supported = it->second.supported;
      e.direction = it->second.frame == frame ? it->second.direction : 0;
    }
    return e;
  }
#endif
  void Reject([[maybe_unused]] const char* reason = "other", [[maybe_unused]] uint64_t handle = 0,
              [[maybe_unused]] const State* state = nullptr, [[maybe_unused]] int expected = 0) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (Watching()) {
      observed.reject = reason;
      observed.handle = handle;
      observed.expected = expected;
      if (state) {
        if (state->handle) observed.fbo = state->framebuffer;
        if (state->comparison != GL_NEVER) observed.comparison = state->comparison;
        observed.limit = state->limit;
      }
    }
#endif
    if (frame) invalid_ = true;
  }
  void Destroy(uint64_t handle) {
    const auto it = targets_.find(InvalidationKey(handle));
    if (it == targets_.end()) return;
    if (frame && it->second.frame == frame) Reject("destroy", it->first);
    targets_.erase(it);
  }

  void Init(uint64_t handle, const api::resource_desc& desc) {
    const auto kind = Classify(handle);
    if (kind == Kind::NONE) return;
    Destroy(handle);
    if ((desc.usage & api::resource_usage::depth_stencil) == 0) return;
    const auto& image = desc.texture;
    if (!image.width || !image.height) return;
    const auto expected = kind == Kind::TEXTURE_2D_D24S8 ? api::resource_type::texture_2d : api::resource_type::surface;
    const bool legal = desc.type == expected && image.depth_or_layers == 1 && image.samples == 1
        && image.levels == 1 && image.format == api::format::d24_unorm_s8_uint;
    targets_[handle] = {image.width, image.height, legal, ++serial_};
  }

  void Overwrite(uint64_t handle) {
    if (!Watching()) return;
    handle = InvalidationKey(handle);
    if (const auto it = targets_.find(handle); it != targets_.end()) {
      if (handle == chosen_) Reject("overwrite", handle);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (it->second.frame == frame) it->second.clear_issue = "overwritten_clear";
#endif
      // A copy after the clear also invalidates an as-yet unwritten target.
      if (it->second.frame == frame) {
        it->second.direction = 0;
        it->second.undirected_clear = false;
      }
    }
  }

  void Clear(uint64_t view, const State& state, float value) {
    if (!Watching()) return;
    auto* target = Match(view, state);
    if (!target) return;
    const bool first = target->frame != frame;
    target->frame = frame;
    target->framebuffer = state.framebuffer;
    const bool consistent = (view == DEFAULT_DEPTH) == (state.framebuffer == 0);
    const bool full = first && consistent && state.whole && state.handle == view;
    const auto reversed = scene_depth::FromClear(value);
    target->direction = full && reversed ? (*reversed ? -1 : 1) : 0;
    target->undirected_clear = full && !reversed;
#if defined(NR_NEXUS_DEV_CONTROL)
    ++observed.clears;
    target->clear_limit = state.limit;
    target->clear_issue = !first ? "repeat_clear" : !consistent || state.handle != view ? "clear_target"
        : !state.whole ? "partial_clear" : "clear_value";
#endif
    if (chosen_ == view) Reject("late_clear", view, &state);
  }

  bool Draw(const State& state) {
    if (!Watching() || !state.handle || state.comparison == GL_NEVER) return false;
    // Scissored surfaces and foreground depth slices are not competing
    // full scenes. They still write device Z into an already chosen image.
    if (state.local_write && chosen_ != state.handle) return false;
    auto* target = Match(state.handle, state);
    if (!target) return false;
    const int direction = state.comparison == GL_LESS || state.comparison == GL_LEQUAL ? 1
        : state.comparison == GL_GREATER || state.comparison == GL_GEQUAL ? -1 : 0;
    if (target->undirected_clear && direction) {
      target->direction = direction;
      target->undirected_clear = false;
    }
    if (!target->supported || target->frame != frame || !direction || target->direction != direction
        || target->framebuffer != state.framebuffer || (!state.whole && !state.local_write)
        || (chosen_ && chosen_ != state.handle)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool current = target->frame == frame;
      const char* reason = !target->supported ? "unsupported" : !current ? "no_clear" : !direction ? "comparison"
          : !target->direction ? target->clear_issue : target->direction != direction ? "direction"
          : target->framebuffer != state.framebuffer ? "framebuffer" : !state.whole ? "partial_draw" : "competing";
      Reject(reason, state.handle, &state, current ? target->direction : 0);
      if (target->supported && current && direction && !target->direction) observed.limit = target->clear_limit;
#else
      Reject();
#endif
      return false;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    ++observed.writes;
#endif
    return std::exchange(chosen_, state.handle) == 0;
  }

  Source Seal(const Scope& now) {
    Source result;
    if (Watching() && scope == now && chosen_) {
      if (const auto it = targets_.find(chosen_); it != targets_.end()) {
        const auto& target = it->second;
        if (target.frame == frame && target.direction) {
          const bool reverse = target.direction < 0;
          if (previous_birth_ != target.birth || previous_scope_ != now || previous_fbo_ != target.framebuffer
              || previous_reversed_ != reverse) epoch_ = ++serial_;
          previous_scope_ = now;
          previous_birth_ = target.birth;
          previous_fbo_ = target.framebuffer;
          previous_reversed_ = reverse;
          result = {Classify(chosen_), now.context, now.dc, target.framebuffer,
                    chosen_ == DEFAULT_DEPTH ? 0u : static_cast<GLuint>(chosen_),
                    now.width, now.height, epoch_, reverse};
        }
      }
    }
    if (!result.generation) previous_birth_ = 0;
    scope = now;
    frame = chosen_ = 0;
    pending_ = true;
    invalid_ = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    observed = {};
#endif
    return result;
  }

  bool Request(const Scope& now) noexcept {
    if (!pending_ || now != scope || !scope.queue || !scope.list || !scope.chain || !scope.context || !scope.dc
        || !scope.thread || !scope.width || !scope.height) return false;
    pending_ = false;
    frame = ++serial_;
    return true;
  }
};

// The 6.9.1 GL viewport event always supplies 0..1, and glClear
// reports no scissor rectangles. Check actual GL state on the calling
// thread, without rebinding anything or consuming the game's error queue.
struct Native {
  using Attachment = void(APIENTRY*)(GLenum, GLenum, GLenum, GLint*);
  using Status = GLenum(APIENTRY*)(GLenum);
  using ReadDC = HDC(WINAPI*)();
  Attachment attachment = nullptr;
  Status status = nullptr;
  ReadDC read_dc = nullptr;
  HGLRC context = nullptr;
  bool clip_control = false;

  bool Load(HGLRC rc) {
    // Official ReShade creates OpenGL add-on queues only on 4.3+.
    GLint major = 0, minor = 0;
    glGetIntegerv(0x821B /* GL_MAJOR_VERSION */, &major);
    glGetIntegerv(0x821C /* GL_MINOR_VERSION */, &minor);
    if (major < 4 || (major == 4 && minor < 3)) return false;
    attachment = gl::Proc<Attachment>("glGetFramebufferAttachmentParameteriv");
    status = gl::Proc<Status>("glCheckFramebufferStatus");
    read_dc = gl::Proc<ReadDC>("wglGetCurrentReadDCARB");
    if (!attachment || !status) return false;
    clip_control = major > 4 || minor >= 5;
    if (!clip_control) {
      const auto get = gl::Proc<const GLubyte*(APIENTRY*)(GLenum, GLuint)>("glGetStringi");
      if (!get) return false;
      GLint count = 0;
      glGetIntegerv(0x821D /* GL_NUM_EXTENSIONS */, &count);
      for (GLint i = 0; i < count; ++i) {
        const auto* name = reinterpret_cast<const char*>(get(GL_EXTENSIONS, i));
        if (name && !std::strcmp(name, "GL_ARB_clip_control")) {
          clip_control = true;
          break;
        }
      }
    }
    context = rc;
    return true;
  }

  bool Matches(const Scope& scope) const {
    return context == scope.context && wglGetCurrentContext() == context && wglGetCurrentDC() == scope.dc
        && GetCurrentThreadId() == scope.thread && (!read_dc || read_dc() == scope.dc);
  }

  bool Read(const Scope& scope, bool clear, State& state) const {
    if (!Matches(scope)) return false;
    if (!clear && !glIsEnabled(GL_DEPTH_TEST)) return true;
    GLboolean writes = GL_FALSE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &writes);
    if (!writes || glIsEnabled(gl::RASTERIZER_DISCARD)) return true;
    if (!clear) {
      GLint func = GL_NEVER;
      glGetIntegerv(GL_DEPTH_FUNC, &func);
      if (func == GL_NEVER) return true;
      state.comparison = static_cast<GLenum>(func);
    }

    GLint framebuffer = 0;
    glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &framebuffer);
    state.framebuffer = static_cast<GLuint>(framebuffer);
    if (!framebuffer) {
      state.handle = DEFAULT_DEPTH;
    } else {
      GLint type = GL_NONE, name = 0;
      attachment(gl::DRAW_FRAMEBUFFER, DEPTH_ATTACHMENT, 0x8CD0 /* OBJECT_TYPE */, &type);
      if (type == GL_NONE) return true;
      if (type != GL_TEXTURE && type != RENDERBUFFER) return false;
      attachment(gl::DRAW_FRAMEBUFFER, DEPTH_ATTACHMENT, 0x8CD1 /* OBJECT_NAME */, &name);
      if (!name) return false;
      // GL_TEXTURE is the attachment class, not a texture target. Only
      // an actual texture_2d init_resource event can back this lookup.
      state.handle = Handle(type == GL_TEXTURE ? GL_TEXTURE_2D : RENDERBUFFER, static_cast<GLuint>(name));
      if (type == GL_TEXTURE) {
        GLint level = -1, layered = GL_TRUE;
        attachment(gl::DRAW_FRAMEBUFFER, DEPTH_ATTACHMENT, 0x8CD2 /* TEXTURE_LEVEL */, &level);
        attachment(gl::DRAW_FRAMEBUFFER, DEPTH_ATTACHMENT, 0x8DA7 /* LAYERED */, &layered);
        if (level != 0 || layered) {
#if defined(NR_NEXUS_DEV_CONTROL)
          state.limit = {"subresource", double(level), double(layered)};
#endif
          return true;
        }
      }
      if (clear && status(gl::DRAW_FRAMEBUFFER) != gl::FRAMEBUFFER_COMPLETE) return true;
    }
    bool local = false;
    if (glIsEnabled(GL_SCISSOR_TEST)) {
      GLint box[4]{};
      glGetIntegerv(GL_SCISSOR_BOX, box);
      if (box[0] || box[1] || box[2] != static_cast<GLint>(scope.width)
          || box[3] != static_cast<GLint>(scope.height)) {
#if defined(NR_NEXUS_DEV_CONTROL)
        state.limit = {"scissor", double(box[0]), double(box[1]), double(box[2]), double(box[3])};
#endif
        if (clear) return true;
        local = true;
      }
    }
    // glClear ignores the viewport and depth range.
    if (!clear) {
      GLfloat vp[4]{};
      GLdouble range[2]{};
      glGetFloatv(GL_VIEWPORT, vp);
      glGetDoublev(GL_DEPTH_RANGE, range);
      const bool partial = vp[0] != 0 || vp[1] != 0 || vp[2] != static_cast<float>(scope.width)
          || vp[3] != static_cast<float>(scope.height);
      if (partial || range[0] != 0 || range[1] != 1) {
#if defined(NR_NEXUS_DEV_CONTROL)
        state.limit = partial
            ? State::Limit{"viewport", vp[0], vp[1], vp[2], vp[3]}
            : State::Limit{"range", range[0], range[1]};
#endif
        if (range[0] > range[1]) return true;
        local = true;
      }
      if (clip_control) {
        GLint origin = 0, mode = 0;
        glGetIntegerv(0x935C /* GL_CLIP_ORIGIN */, &origin);
        glGetIntegerv(0x935D /* GL_CLIP_DEPTH_MODE */, &mode);
        if (origin != 0x8CA1 /* GL_LOWER_LEFT */ || mode != 0x935E /* GL_NEGATIVE_ONE_TO_ONE */) {
#if defined(NR_NEXUS_DEV_CONTROL)
          state.limit = {"clip", double(origin), double(mode)};
#endif
          return true;
        }
      }
    }
    state.local_write = local;
    state.whole = !local;
    return true;
  }
};

#if defined(NR_NEXUS_DEV_CONTROL)
// The first qualifying depth draw can be a prepass. This one-slot hint
// describes available outputs only; it cannot establish fragment coverage.
struct ColorHint {
  uint64_t frame = 0;
  GLint slot = GL_NONE, type = GL_NONE;
  unsigned int mask = 0;

  void Read(uint64_t token, const Native& native) noexcept {
    frame = token;
    glGetIntegerv(0x8825 /* GL_DRAW_BUFFER0 */, &slot);
    if (slot >= static_cast<GLint>(gl::COLOR_ATTACHMENT) && slot < static_cast<GLint>(gl::COLOR_ATTACHMENT + 32)) {
      native.attachment(gl::DRAW_FRAMEBUFFER, static_cast<GLenum>(slot), 0x8CD0 /* OBJECT_TYPE */, &type);
    }
    GLboolean write[4]{};
    glGetBooleanv(GL_COLOR_WRITEMASK, write);
    for (unsigned int i = 0; i < 4; ++i) if (write[i]) mask |= 1u << i;
  }
  void Report(const Source& source) const {
    char line[320]{};
    std::snprintf(line, sizeof(line),
        "NR-BRIDGE depth_gl evidence=cpu_events stage=first_depth_draw_slot0 frame=%llu generation=%llu kind=%u "
        "size=%ux%u reversed=%u draw_buffer0=0x%x attachment_type=0x%x color_mask=0x%x",
        frame, source.generation, static_cast<unsigned>(source.kind), source.width, source.height,
        static_cast<unsigned>(source.reversed), static_cast<unsigned>(slot), static_cast<unsigned>(type), mask);
    reshade::log::message(reshade::log::level::info, line);
  }
};
#endif

struct Device {
  std::unordered_map<api::command_queue*, api::command_list*> queues;
  std::unordered_set<api::swapchain*> chains;
  Selection pick;
  Native native;
#if defined(NR_NEXUS_DEV_CONTROL)
  ColorHint color;
  ULONGLONG next_hint = 0;
  uint32_t clear_events = 0, draw_events = 0, rejected_reads = 0, whole_clears = 0, whole_draws = 0;
  uint64_t last_clear = 0, last_draw = 0;
  ULONGLONG next_report = 0;
#endif

  bool Owns(const Scope& scope) const {
    return queues.size() == 1 && chains.size() == 1 && chains.contains(scope.chain)
        && queues.begin()->first == scope.queue && queues.begin()->second == scope.list;
  }

  void Queue(api::command_queue* queue, api::command_list* list) {
    pick.Reset();
    native = {};
    if (list) queues[queue] = list;
    else queues.erase(queue);
  }

  void Chain(api::swapchain* chain, bool install) {
    pick.Reset();
    pick.Destroy(DEFAULT_DEPTH);
    if (install) chains.insert(chain);
    else chains.erase(chain);
  }
};

inline std::mutex gate;
inline std::unordered_map<api::device*, Device> devices;
inline std::atomic<bool> observing = false;

inline void Refresh() noexcept {
  bool any = false;
  for (const auto& [key, device] : devices) {
    if (device.pick.frame) {
      any = true;
      break;
    }
  }
  observing.store(any, std::memory_order_release);
}

template <class Callback>
inline void Visit(api::device* device, Callback callback) noexcept {
  std::lock_guard lock(gate);
  const auto it = devices.find(device);
  if (it == devices.end()) return;
  try {
    callback(it->second);
  } catch (...) {
    it->second.pick.Reset();
    Refresh();
  }
}

inline void InitQueue(api::command_queue* queue) noexcept {
  auto* device = queue->get_device();
  if (device->get_api() != api::device_api::opengl) return;
  auto* list = queue->get_immediate_command_list();
  try {
    std::lock_guard lock(gate);
    devices[device].Queue(queue, list);
    Refresh();
  } catch (...) {
    reshade::log::message(reshade::log::level::warning, "NR-BRIDGE OpenGL depth observation unavailable");
  }
}
inline void DestroyQueue(api::command_queue* queue) noexcept {
  Visit(queue->get_device(), [&](Device& owner) {
    owner.Queue(queue, nullptr);
    Refresh();
  });
}
inline void DestroyDevice(api::device* device) noexcept {
  std::lock_guard lock(gate);
  if (devices.erase(device)) Refresh();
}

inline void InitChain(api::swapchain* chain, bool) noexcept {
  Visit(chain->get_device(), [&](Device& owner) {
    owner.Chain(chain, true);
    Refresh();
  });
}
inline void DestroyChain(api::swapchain* chain, bool) noexcept {
  Visit(chain->get_device(), [&](Device& owner) {
    owner.Chain(chain, false);
    Refresh();
  });
}

inline void InitResource(api::device* device, const api::resource_desc& desc, const api::subresource_data*,
                         api::resource_usage, api::resource resource) noexcept {
  if (Classify(resource.handle) == Kind::NONE || ScopedIgnore::Active()) return;
  Visit(device, [&](Device& owner) { owner.pick.Init(resource.handle, desc); });
}
inline void DestroyResource(api::device* device, api::resource resource) noexcept {
  if (Classify(InvalidationKey(resource.handle)) == Kind::NONE || ScopedIgnore::Active()) return;
  Visit(device, [&](Device& owner) { owner.pick.Destroy(resource.handle); });
}

inline void Inspect(api::command_list* list, api::resource_view view, const float* clear, uint32_t rects) noexcept {
  if (!observing.load(std::memory_order_acquire) || ScopedIgnore::Active()) return;
  auto* device = list->get_device();
  Scope scope;
  Native native;
  uint64_t frame = 0;
  Visit(device, [&](Device& owner) {
    if (!owner.pick.Watching()) return;
    if (owner.pick.scope.list != list) {
      owner.pick.Reject("list");
      return;
    }
    frame = owner.pick.frame;
    scope = owner.pick.scope;
    native = owner.native;
  });
  if (!frame) return;

  State state;
  const bool valid = native.Read(scope, clear != nullptr, state);
  if (!clear && valid && !state.handle) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool inspect_color = false;
#endif
  Visit(device, [&](Device& owner) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (clear) {
      ++owner.clear_events;
      owner.whole_clears += valid && state.whole && !rects;
      owner.last_clear = view.handle;
    } else {
      ++owner.draw_events;
      owner.whole_draws += valid && state.whole;
      owner.last_draw = state.handle;
    }
    owner.rejected_reads += !valid;
#endif
    if (!valid || owner.pick.frame != frame) owner.pick.Reject(valid ? "frame" : "read");
    else if (clear) {
      state.whole &= rects == 0;
      owner.pick.Clear(view.handle, state, *clear);
    } else {
      [[maybe_unused]] const bool first = owner.pick.Draw(state);
#if defined(NR_NEXUS_DEV_CONTROL)
      inspect_color = first && state.framebuffer && GetTickCount64() >= owner.next_hint;
#endif
    }
  });
#if defined(NR_NEXUS_DEV_CONTROL)
  if (inspect_color) {
    ColorHint hint;
    hint.Read(frame, native);
    Visit(device, [&](Device& owner) {
      if (owner.pick.frame == frame) {
        owner.color = hint;
        owner.next_hint = GetTickCount64() + 1000;
      }
    });
  }
#endif
}

inline bool Draw(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, uint32_t) noexcept {
  if (count && instances) Inspect(list, {}, nullptr, 0);
  return false;
}
inline bool Indexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, int32_t,
                    uint32_t start) noexcept {
  return Draw(list, count, instances, first, start);
}
inline bool Clear(api::command_list* list, api::resource_view view, const float* depth, const uint8_t*,
                  uint32_t count, const api::rect*) noexcept {
  if (depth) Inspect(list, view, depth, count);
  return false;
}
inline void Invalidate(api::command_list* list, const char* reason) noexcept {
  if (!observing.load(std::memory_order_acquire) || ScopedIgnore::Active()) return;
  Visit(list->get_device(), [reason](Device& owner) { owner.pick.Reject(reason); });
}
inline bool Indirect(api::command_list* list, api::indirect_command type, api::resource, uint64_t,
                      uint32_t, uint32_t) noexcept {
  if (type == api::indirect_command::draw || type == api::indirect_command::draw_indexed) Invalidate(list, "indirect");
  return false;
}
inline void Viewport(api::command_list* list, uint32_t first, uint32_t count, const api::viewport*) noexcept {
  if (first || count != 1) Invalidate(list, "viewports");
}

inline void Overwrite(api::device* device, api::resource dest) noexcept {
  if (!observing.load(std::memory_order_acquire) || ScopedIgnore::Active()) return;
  Visit(device, [&](Device& owner) { owner.pick.Overwrite(dest.handle); });
}
inline bool Copy(api::command_list* list, api::resource, api::resource dest) noexcept {
  Overwrite(list->get_device(), dest);
  return false;
}
inline bool Region(api::command_list* list, api::resource, uint32_t, const api::subresource_box*,
                   api::resource dest, uint32_t, const api::subresource_box*, api::filter_mode) noexcept {
  Overwrite(list->get_device(), dest);
  return false;
}
inline bool Resolve(api::command_list* list, api::resource, uint32_t, const api::subresource_box*,
                    api::resource dest, uint32_t, uint32_t, uint32_t, uint32_t, api::format) noexcept {
  Overwrite(list->get_device(), dest);
  return false;
}
inline bool Upload(api::device* device, const api::subresource_data&, api::resource dest,
                   uint32_t, const api::subresource_box*) noexcept {
  Overwrite(device, dest);
  return false;
}
inline bool BufferUpload(api::command_list* list, api::resource, uint64_t, uint32_t, uint32_t,
                         api::resource dest, uint32_t, const api::subresource_box*) noexcept {
  Overwrite(list->get_device(), dest);
  return false;
}

inline Scope Identify(api::command_queue* queue, api::swapchain* chain) {
  if (!queue || !chain || chain->get_device() != queue->get_device()
      || queue->get_device()->get_api() != api::device_api::opengl || !chain->get_back_buffer_count()) return {};
  const auto context = wglGetCurrentContext();
  const auto dc = wglGetCurrentDC();
  if (!context || !dc || !NativeEquals(context, queue->get_native())
      || !NativeEquals(dc, chain->get_native()) || !chain->get_hwnd()
      || WindowFromDC(dc) != chain->get_hwnd()) return {};
  const auto desc = queue->get_device()->get_resource_desc(chain->get_current_back_buffer());
  return {queue, queue->get_immediate_command_list(), chain, context, dc, GetCurrentThreadId(),
          desc.texture.width, desc.texture.height};
}
}  // namespace internal

inline Source Seal(api::command_queue* queue, api::swapchain* chain) noexcept {
  if (!enabled || !queue || ScopedIgnore::Active()) return {};
  const auto scope = internal::Identify(queue, chain);
  Source result;
#if defined(NR_NEXUS_DEV_CONTROL)
  internal::ColorHint hint;
  char diagnostic[1024]{};
#endif
  internal::Visit(queue->get_device(), [&](internal::Device& owner) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (owner.color.frame == owner.pick.frame) hint = owner.color;
    const auto now = GetTickCount64();
    if (now >= owner.next_report) {
      owner.next_report = now + 1000;
      const auto e = owner.pick.InspectCurrent();
      const auto& sample = owner.pick.observed;
      std::snprintf(diagnostic, sizeof(diagnostic),
          "NR-BRIDGE depth_gl evidence=cpu_events identified=%u owner=%u queues=%zu chains=%zu frame=%llu "
          "pending=%u invalid=%u targets=%zu default_known=%u default_supported=%u default_direction=%d "
          "chosen=0x%llx clears=%u whole_clears=%u draws=%u whole_draws=%u failed_reads=%u "
          "clear_handle=0x%llx draw_handle=0x%llx size=%ux%u frame_clears=%u frame_writes=%u "
          "first_reject=%s reject_target=0x%llx same_target=%u fbo=%lld compare=0x%x expected=%d "
          "limit=%s values=%.9g,%.9g,%.9g,%.9g",
          static_cast<unsigned>(scope.context != nullptr), static_cast<unsigned>(owner.Owns(scope)),
          owner.queues.size(), owner.chains.size(), owner.pick.frame,
          static_cast<unsigned>(e.pending), static_cast<unsigned>(e.invalid), e.targets, static_cast<unsigned>(e.known),
          static_cast<unsigned>(e.supported), e.direction, e.chosen, owner.clear_events, owner.whole_clears,
          owner.draw_events, owner.whole_draws, owner.rejected_reads, owner.last_clear, owner.last_draw,
          scope.width, scope.height, sample.clears, sample.writes, sample.reject, sample.handle,
          static_cast<unsigned>(sample.handle && sample.handle == e.chosen), sample.fbo, sample.comparison,
          sample.expected, sample.limit.kind, sample.limit.a, sample.limit.b, sample.limit.c, sample.limit.d);
      owner.clear_events = owner.whole_clears = owner.draw_events = owner.whole_draws = owner.rejected_reads = 0;
    }
#endif
    if (scope.context && owner.Owns(scope)) result = owner.pick.Seal(scope);
    else owner.pick.Reset();
    internal::Refresh();
  });
#if defined(NR_NEXUS_DEV_CONTROL)
  if (diagnostic[0]) reshade::log::message(reshade::log::level::info, diagnostic);
  if (hint.frame && result.generation) hint.Report(result);
#endif
  return result;
}

// Only the active same-frame consumer renews evidence for the next interval.
// Do not call this from delayed relay paths or without a depth request.
inline bool Request(api::command_queue* queue, api::swapchain* chain) noexcept {
  if (!enabled || !queue || ScopedIgnore::Active()) return false;
  const auto scope = internal::Identify(queue, chain);
  if (!scope.context) return false;
  internal::Native native;
  bool ready = false;
  internal::Visit(queue->get_device(), [&](internal::Device& owner) {
    if (!owner.Owns(scope) || owner.pick.scope != scope) return;
    native = owner.native;
    ready = true;
  });
  if (!ready || (native.context != scope.context && !native.Load(scope.context)) || !native.Matches(scope)) return false;
  bool armed = false;
  internal::Visit(queue->get_device(), [&](internal::Device& owner) {
    if (!owner.Owns(scope) || !owner.pick.Request(scope)) return;
    owner.native = native;
    armed = true;
    internal::Refresh();
  });
  return armed;
}

inline void Events(bool install, bool source = false) {
  if (install == enabled || (install && !source)) return;
  enabled = install;
#define NR_GL_DEPTH_EVENT(event, callback) \
  if (install) reshade::register_event<reshade::addon_event::event>(&internal::callback); \
  else reshade::unregister_event<reshade::addon_event::event>(&internal::callback)
  NR_GL_DEPTH_EVENT(init_command_queue, InitQueue);
  NR_GL_DEPTH_EVENT(destroy_command_queue, DestroyQueue);
  NR_GL_DEPTH_EVENT(destroy_device, DestroyDevice);
  NR_GL_DEPTH_EVENT(init_swapchain, InitChain);
  NR_GL_DEPTH_EVENT(destroy_swapchain, DestroyChain);
  NR_GL_DEPTH_EVENT(init_resource, InitResource);
  NR_GL_DEPTH_EVENT(destroy_resource, DestroyResource);
  NR_GL_DEPTH_EVENT(clear_depth_stencil_view, Clear);
  NR_GL_DEPTH_EVENT(draw, Draw);
  NR_GL_DEPTH_EVENT(draw_indexed, Indexed);
  NR_GL_DEPTH_EVENT(draw_or_dispatch_indirect, Indirect);
  NR_GL_DEPTH_EVENT(bind_viewports, Viewport);
  NR_GL_DEPTH_EVENT(copy_resource, Copy);
  NR_GL_DEPTH_EVENT(copy_texture_region, Region);
  NR_GL_DEPTH_EVENT(resolve_texture_region, Resolve);
  NR_GL_DEPTH_EVENT(update_texture_region, Upload);
  NR_GL_DEPTH_EVENT(copy_buffer_to_texture, BufferUpload);
#undef NR_GL_DEPTH_EVENT
  if (!install) {
    std::lock_guard lock(internal::gate);
    internal::devices.clear();
    internal::Refresh();
  }
}
}  // namespace renodx::addons::dlss5::bridge::depth_gl
