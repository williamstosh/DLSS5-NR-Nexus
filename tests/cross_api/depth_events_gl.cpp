/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <GL/gl.h>
#include <reshade.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gl_api.hpp"

// Keep the state queries deterministic without creating a WGL context.
namespace mock {
struct Snapshot {
  HGLRC rc = nullptr;
  HDC dc = nullptr, read = nullptr;
  bool test = true, discard = false, scissor = false;
  GLboolean write = GL_TRUE;
  GLint comparison = GL_LESS;
  GLint fbo = 3, type = GL_TEXTURE, name = 17, level = 0, layered = 0;
  GLenum status = 0x8CD5;
  GLint rect[4] = {0, 0, 1280, 720};
  GLfloat viewport[4] = {0, 0, 1280, 720};
  GLdouble range[2] = {0, 1};
  GLint origin = 0x8CA1, clip = 0x935E;
  GLint slot = 0x8CE2;
};
Snapshot state;

HDC WINAPI Read() { return state.read; }
GLenum APIENTRY Status(GLenum target) {
  if (target != 0x8CA9) std::abort();
  return state.status;
}
void APIENTRY Attachment(GLenum target, GLenum slot, GLenum key, GLint* value) {
  if (target != 0x8CA9 || !state.fbo) std::abort();
  if (slot != 0x8D00) {
    if (key != 0x8CD0 || slot != static_cast<GLenum>(state.slot)) std::abort();
    *value = 0x8D41;
    return;
  }
  switch (key) {
    case 0x8CD0: *value = state.type; return;
    case 0x8CD1: *value = state.name; return;
    case 0x8CD2: *value = state.level; return;
    case 0x8DA7: *value = state.layered; return;
    default: std::abort();
  }
}
bool Enabled(GLenum key) {
  switch (key) {
    case GL_DEPTH_TEST: return state.test;
    case GL_SCISSOR_TEST: return state.scissor;
    case 0x8C89: return state.discard;
    default: std::abort();
  }
}
void Boolean(GLenum key, GLboolean* result) {
  if (key == GL_DEPTH_WRITEMASK) *result = state.write;
  else if (key == GL_COLOR_WRITEMASK) result[0] = result[2] = GL_TRUE;
  else std::abort();
}
void Integer(GLenum key, GLint* result) {
  switch (key) {
    case GL_DEPTH_FUNC: *result = state.comparison; return;
    case GL_SCISSOR_BOX: std::copy_n(state.rect, 4, result); return;
    case 0x8CA6: *result = state.fbo; return;
    case 0x935C: *result = state.origin; return;
    case 0x935D: *result = state.clip; return;
    case 0x8825: *result = state.slot; return;
    default: std::abort();
  }
}
void Float(GLenum key, GLfloat* result) {
  if (key != GL_VIEWPORT) std::abort();
  std::copy_n(state.viewport, 4, result);
}
void Double(GLenum key, GLdouble* result) {
  if (key != GL_DEPTH_RANGE) std::abort();
  std::copy_n(state.range, 2, result);
}
}  // namespace mock

#define wglGetCurrentContext() mock::state.rc
#define wglGetCurrentDC() mock::state.dc
#define glIsEnabled mock::Enabled
#define glGetBooleanv mock::Boolean
#define glGetIntegerv mock::Integer
#define glGetFloatv mock::Float
#define glGetDoublev mock::Double
#include "depth_events_gl.hpp"
#undef glGetDoublev
#undef glGetFloatv
#undef glGetIntegerv
#undef glGetBooleanv
#undef glIsEnabled
#undef wglGetCurrentDC
#undef wglGetCurrentContext

namespace {
namespace depth = renodx::addons::dlss5::bridge::depth_gl;
namespace d = depth::internal;
namespace api = reshade::api;

void Check(bool ok, const char* label) {
  if (!ok) {
    std::fprintf(stderr, "FAIL OpenGL depth: %s\n", label);
    std::exit(1);
  }
}

constexpr auto DEFAULT = d::DEFAULT_DEPTH;
constexpr auto BUFFER = d::Handle(d::RENDERBUFFER, 17);
constexpr auto TEXTURE = d::Handle(GL_TEXTURE_2D, 17);
constexpr auto GENERIC_TEXTURE = d::Handle(GL_TEXTURE, 17);

api::resource_desc Desc(uint64_t handle, uint32_t width = 1280, uint32_t height = 720) {
  api::resource_desc desc{};
  desc.type = handle == TEXTURE ? api::resource_type::texture_2d : api::resource_type::surface;
  desc.texture.width = width;
  desc.texture.height = height;
  desc.texture.levels = desc.texture.depth_or_layers = desc.texture.samples = 1;
  desc.texture.format = api::format::d24_unorm_s8_uint;
  desc.usage = api::resource_usage::depth_stencil;
  return desc;
}

struct Fixture {
  // Opaque identities only. The CPU cases never enter a GL dispatch function.
  int keys[8]{};
  d::Scope scope{reinterpret_cast<api::command_queue*>(&keys[0]), reinterpret_cast<api::command_list*>(&keys[1]),
                 reinterpret_cast<api::swapchain*>(&keys[2]), reinterpret_cast<HGLRC>(&keys[3]),
                 reinterpret_cast<HDC>(&keys[4]), 101, 1280, 720};
  d::Device device;
  d::Selection& pick = device.pick;

  Fixture() {
    device.Queue(scope.queue, scope.list);
    device.Chain(scope.chain, true);
    for (auto handle : {DEFAULT, BUFFER, TEXTURE}) pick.Init(handle, Desc(handle));
    Check(device.Owns(scope), "one full context");
    Check(!pick.Request(scope) && !pick.Seal(scope).generation, "cold start");
  }

  void Start() {
    Check(pick.Request(scope), "next-frame renewal");
    Check(!pick.Request(scope), "single renewal");
  }
  void Reject(const char* reason) {
    const auto sample = pick.Seal(scope);
    Check(sample.kind == depth::Kind::NONE && !sample.generation && !sample.context, reason);
  }
};

d::State State(uint64_t id = TEXTURE, GLenum comparison = GL_LESS) {
  return {id, id == DEFAULT ? 0u : 3u, true, comparison};
}

void Valid(uint64_t handle, depth::Kind kind, bool reversed) {
  Fixture f;
  auto state = State(handle, reversed ? GL_GEQUAL : GL_LEQUAL);
  const auto clear = reversed ? 0.f : 1.f;
  uint64_t epoch = 0;
  for (int i = 0; i != 2; ++i) {
    f.Start();
    f.pick.Clear(handle, state, clear);
    Check(f.pick.Draw(state), "first qualifying depth draw");
    Check(!f.pick.Draw(state), "only one first draw per frame");
    const auto result = f.pick.Seal(f.scope);
    Check(result.kind == kind && result.context == f.scope.context && result.dc == f.scope.dc
        && result.object == (handle == DEFAULT ? 0u : 17u) && result.framebuffer == state.framebuffer
        && result.reversed == reversed && result.width == 1280 && result.height == 720
        && result.generation && (!epoch || epoch == result.generation), "current-frame selection and stable generation");
    epoch = result.generation;
  }
  f.pick.Clear(handle, state, clear);
  f.pick.Draw(state);
  f.Reject("skipped request cannot reuse a frame");
  f.Start();
  f.pick.Clear(handle, state, clear);
  f.pick.Draw(state);
  const auto restored = f.pick.Seal(f.scope);
  Check(restored.generation && restored.generation != epoch, "gap changes history generation");

  f.pick.Destroy(handle);
  f.pick.Init(handle, Desc(handle));
  f.Start();
  f.pick.Clear(handle, state, clear);
  f.pick.Draw(state);
  const auto reused = f.pick.Seal(f.scope);
  Check(reused.generation && reused.generation != restored.generation, "reused storage");
  f.Start();
  state.comparison = reversed ? GL_LESS : GL_GREATER;
  f.pick.Clear(handle, state, 1.f - clear);
  f.pick.Draw(state);
  const auto reverse = f.pick.Seal(f.scope);
  Check(reverse.generation && reverse.generation != reused.generation && reverse.reversed != reversed,
        "direction change resets history");
}

void CheckEvidence() {
  Fixture f;
  auto& p = f.pick;
  const auto state = State();
  f.Start();
  p.Draw(state);
  f.Reject("no opening clear");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  f.Reject("no write after clear");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(State(TEXTURE, GL_NEVER));
  f.Reject("depth comparison never writes");
  f.Start();
  p.Clear(TEXTURE, state, .5f);
  p.Draw(state);
  const auto inferred = p.Seal(f.scope);
  Check(inferred.generation && !inferred.reversed, "a depth-writing comparison supplies missing clear direction");
  for (auto op : {GL_EQUAL, GL_NOTEQUAL, GL_ALWAYS, GL_GREATER, GL_GEQUAL}) {
    f.Start();
    p.Clear(TEXTURE, state, 1);
    p.Draw(state);
    p.Draw(State(TEXTURE, op));
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto& r = p.observed;
    const bool opposite = op == GL_GREATER || op == GL_GEQUAL;
    Check(!std::strcmp(r.reject, opposite ? "direction" : "comparison") && r.expected == 1
              && r.comparison == static_cast<GLenum>(op) && r.clears == 1 && r.writes == 1,
          "comparison failure retains the first whole draw and opening direction");
#endif
    f.Reject("untrusted or inconsistent depth comparison");
  }
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  f.Reject("two clears");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  p.Clear(TEXTURE, state, 1);
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(!std::strcmp(p.observed.reject, "late_clear") && p.observed.clears == 2 && p.observed.writes == 1,
        "late clear after a whole draw");
#endif
  f.Reject("late clear");
  f.Start();
  p.Clear(TEXTURE, State(BUFFER), 1);
  p.Draw(state);
  f.Reject("wrong GL namespace at clear");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  p.Clear(BUFFER, State(BUFFER), 1);
  p.Draw(State(BUFFER));
  f.Reject("two exact targets");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  auto other = state;
  ++other.framebuffer;
  p.Draw(other);
  f.Reject("different framebuffer after clear");
  other = state;
  other.whole = false;
  f.Start();
  p.Clear(TEXTURE, other, 1);
  p.Draw(state);
  f.Reject("partial, masked or discarded clear");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(other);
  f.Reject("partial draw or unsupported depth range");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Overwrite(TEXTURE);
  p.Draw(state);
  f.Reject("upload between clear and draw");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  p.Overwrite(TEXTURE);
  f.Reject("copy after draw");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  p.Destroy(TEXTURE);
  p.Init(TEXTURE, Desc(TEXTURE));
  f.Reject("destroyed and reused texture name");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  p.Reject();
  f.Reject("indirect or unknown work");
  f.Start();
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  p.Draw(State(d::Handle(GL_TEXTURE_2D, 192)));
  f.Reject("unknown depth target");
  p.Init(BUFFER, Desc(BUFFER, 512, 512));
  f.Start();
  p.Clear(BUFFER, State(BUFFER), 1);
  p.Draw(State(BUFFER));
  p.Clear(TEXTURE, state, 1);
  p.Draw(state);
  Check(p.Seal(f.scope).kind == depth::Kind::TEXTURE_2D_D24S8, "known different-size shadow target");
}

void CheckStorage() {
  Check(d::Classify(0) == depth::Kind::NONE && d::Classify(GENERIC_TEXTURE) == depth::Kind::NONE
      && d::Classify(TEXTURE | (1ull << 32)) == depth::Kind::NONE, "opaque or standalone view identity");
  for (int mode = 0; mode != 8; ++mode) {
    Fixture f;
    auto desc = Desc(TEXTURE);
    switch (mode) {
      case 0: desc.texture.format = api::format::d32_float; break;
      case 1: desc.texture.levels = 2; break;
      case 2: desc.texture.depth_or_layers = 2; break;
      case 3: desc.texture.samples = 4; break;
      case 4: desc.type = api::resource_type::surface; break;
      case 5: desc.texture.width /= 2; break;
      case 6: desc.usage = api::resource_usage::render_target; break;
      case 7: desc.texture.format = api::format::d24_unorm_x8_uint; break;
    }
    f.pick.Init(TEXTURE, desc);
    f.Start();
    f.pick.Clear(TEXTURE, State(), 1);
    f.pick.Draw(State());
    f.Reject("unsupported storage");
  }
}

void CheckIdentity() {
  Fixture f;
  auto& p = f.pick;
  for (auto id : {DEFAULT, TEXTURE, BUFFER}) {
    auto state = State(id);
    state.framebuffer = id == DEFAULT ? 2u : 0u;
    f.Start();
    p.Clear(id, state, 1);
    p.Draw(state);
    f.Reject("wrong framebuffer namespace");
  }
  f.Start();
  p.Clear(TEXTURE, State(), 1);
  p.Init(TEXTURE, Desc(TEXTURE));
  p.Clear(TEXTURE, State(), 1);
  p.Draw(State());
  f.Reject("same name redefined after opening clear");
  f.Start();
  p.Clear(TEXTURE, State(), 1);
  p.Draw(State());
  p.Overwrite(GENERIC_TEXTURE);
  f.Reject("untyped texture upload");
  f.Start();
  p.Clear(TEXTURE, State(), 1);
  p.Draw(State());
  p.Destroy(GENERIC_TEXTURE);
  Check(!p.Watching(), "retire immediately on non-DSA delete");
  f.Reject("non-DSA delete");
  f.Start();
  p.Init(GENERIC_TEXTURE, Desc(TEXTURE));
  p.Clear(TEXTURE, State(), 1);
  p.Draw(State());
  f.Reject("generic target cannot establish a 2D storage identity");
  f.Start();
  p.Clear(BUFFER, State(BUFFER), 1);
  p.Draw(State(BUFFER));
  p.Destroy(GENERIC_TEXTURE);
  Check(p.Seal(f.scope).kind == depth::Kind::RENDERBUFFER_D24S8, "distinct GL object namespaces");
}

void CheckScope() {
  for (int mode = 0; mode != 9; ++mode) {
    Fixture f;
    f.Start();
    f.pick.Clear(DEFAULT, State(DEFAULT), 1);
    f.pick.Draw(State(DEFAULT));
    auto changed = f.scope;
    switch (mode) {
      case 0: changed.queue = nullptr; break;
      case 1: changed.list = nullptr; break;
      case 2: changed.chain = nullptr; break;
      case 3: changed.context = reinterpret_cast<HGLRC>(&f.keys[5]); break;
      case 4: changed.dc = reinterpret_cast<HDC>(&f.keys[5]); break;
      case 5: ++changed.thread; break;
      case 6: ++changed.width; break;
      case 7: f.device.Chain(reinterpret_cast<api::swapchain*>(&f.keys[6]), true); break;
      case 8: f.device.Queue(reinterpret_cast<api::command_queue*>(&f.keys[6]), changed.list); break;
    }
    if (mode >= 7) Check(!f.device.Owns(changed), "multiple contexts or chains");
    Check(!f.pick.Seal(changed).generation, "foreign deadline");
  }
  Fixture f;
  f.Start();
  f.pick.Clear(DEFAULT, State(DEFAULT), 1);
  f.pick.Draw(State(DEFAULT));
  f.device.Chain(f.scope.chain, false);
  f.device.Chain(f.scope.chain, true);
  f.Reject("same-address swap chain rebuild");
}

void CheckHostHandles() {
  // Official ReShade returns (uint64_t)_orig, not uintptr_t. The sign-extended
  // x86 representation of a GDI HDC still names the same native handle.
  const auto dc = reinterpret_cast<HDC>(uintptr_t{0xBF0129F9});
  const auto rc = reinterpret_cast<HGLRC>(uintptr_t{0x10000});
  Check(depth::NativeEquals(dc, 0x00000000BF0129F9ULL), "zero-extended native HDC");
  Check(depth::NativeEquals(rc, 0x10000), "native WGL context");
  Check(depth::NativeEquals(dc, 0xFFFFFFFFBF0129F9ULL) == (sizeof(uintptr_t) == 4),
        "ReShade x86 sign extension, preserving x64 handle width");
  Check(!depth::NativeEquals(dc, 0xFFFFFFFFBF0129F8ULL), "foreign native HDC");
  Check(!depth::NativeEquals(rc, 0x20000), "foreign WGL context");
}

void CheckCopyCallbacks() {
  Fixture f;
  const auto device = reinterpret_cast<api::device*>(&f.keys[6]);
  auto& owner = d::devices.emplace(device, d::Device{}).first->second;
  owner.Queue(f.scope.queue, f.scope.list);
  owner.Chain(f.scope.chain, true);
  owner.pick.Init(TEXTURE, Desc(TEXTURE));
  auto* foreign = reinterpret_cast<api::command_list*>(&f.keys[7]);
  const auto callbacks = [](api::command_list* list, unsigned kind) {
    const api::resource dst{TEXTURE};
    switch (kind) {
      case 0: return d::Copy(list, {}, dst);
      case 1: return d::Region(list, {}, 0, nullptr, dst, 0, nullptr, api::filter_mode::min_mag_mip_point);
      case 2: return d::Resolve(list, {}, 0, nullptr, dst, 0, 0, 0, 0, api::format::unknown);
      case 3: return d::BufferUpload(list, {}, 0, 0, 0, dst, 0, nullptr);
      default: std::abort();
    }
  };
  d::Refresh();
  Check(!d::observing.load(), "cold copy events have no GL owner");
  for (unsigned kind = 0; kind < 4; ++kind) {
    Check(!callbacks(nullptr, kind) && !callbacks(foreign, kind) && !callbacks(f.scope.list, kind),
          "inactive copy events do not touch the callback identity");
  }
  owner.pick.Seal(f.scope);
  d::Refresh();
  for (unsigned kind = 0; kind < 4; ++kind) {
    Check(owner.pick.Request(f.scope), "registered GL observer");
    d::Refresh();
    owner.pick.Clear(TEXTURE, State(), 1);
    Check(owner.pick.Draw(State()), "GL depth chosen");
    Check(!callbacks(nullptr, kind) && !callbacks(foreign, kind), "foreign events stay transparent");
    Check(owner.pick.Seal(f.scope).kind == depth::Kind::TEXTURE_2D_D24S8,
          "foreign copies do not retire valid GL depth");
    Check(owner.pick.Request(f.scope), "next registered GL interval");
    d::Refresh();
    owner.pick.Clear(TEXTURE, State(), 1);
    Check(owner.pick.Draw(State()), "GL depth chosen again");
    Check(!callbacks(f.scope.list, kind), "the game copy always runs");
    Check(owner.pick.Seal(f.scope).kind == depth::Kind::NONE, "a real GL copy still retires the written depth");
  }
  d::devices.clear();
  d::Refresh();
}

void CheckNative() {
  Fixture f;
  f.scope.thread = GetCurrentThreadId();
  f.pick.Seal(f.scope);
  const d::Native native{mock::Attachment, mock::Status, mock::Read, f.scope.context};
  auto& gl = mock::state;
  gl.rc = f.scope.context;
  gl.read = gl.dc = f.scope.dc;
  const auto original = gl;
  auto read = [&](bool clear = false) {
    d::State result;
    Check(native.Read(f.scope, clear, result), "mock state readable");
    return result;
  };
  Check(read().handle == TEXTURE && read().whole, "texture level zero");
  gl.type = d::RENDERBUFFER;
  Check(read().handle == BUFFER && read(true).whole, "renderbuffer class");
  gl.fbo = 0;
  Check(read().handle == DEFAULT && read(true).whole, "implicit back depth");
  for (int mode = 0; mode < 13; ++mode) {
    gl = original;
    switch (mode) {
      case 0: gl.test = false; break;
      case 1: gl.write = GL_FALSE; break;
      case 2: gl.discard = true; break;
      case 3: gl.comparison = GL_NEVER; break;
      case 4: gl.level = 1; break;
      case 5: gl.layered = 1; break;
      case 6: gl.scissor = true; --gl.rect[2]; break;
      case 7: gl.viewport[1] = .5f; break;
      case 8: gl.range[1] = .0625; break;
      case 9: gl.origin = 0x8CA2; break;
      case 10: gl.clip = 0x935F; break;
      case 11: gl.type = GL_NONE; break;
      case 12: gl.range[0] = 1; gl.range[1] = 0; break;
    }
    const auto draw = read();
    const bool whole = mode == 9 || mode == 10 || mode == 12;
    Check(draw.whole == whole, "draw coverage is independent of the clip convention");
    if (whole) {
      f.Start();
      f.pick.Clear(TEXTURE, State(), 1.f);
      Check(f.pick.Draw(draw) && f.pick.Seal(f.scope).kind == depth::Kind::TEXTURE_2D_D24S8,
            "stored device Z survives origin, clip depth and reversed range");
    } else if (mode >= 6 && mode <= 8) {
      Check(draw.local_write, "local write on the same depth surface");
      f.Start();
      f.pick.Clear(TEXTURE, State(), 1.f);
      Check(f.pick.Draw(State()) && !f.pick.Draw(draw), "local draw reuses the scene");
      Check(f.pick.Seal(f.scope).kind == depth::Kind::TEXTURE_2D_D24S8, "device depth survives local writes");
      f.Start();
      f.pick.Clear(TEXTURE, State(), 1.f);
      Check(!f.pick.Draw(draw), "local draw does not claim the full scene");
      f.pick.Clear(DEFAULT, State(DEFAULT), 1.f);
      Check(f.pick.Draw(State(DEFAULT)) && f.pick.Seal(f.scope).kind == depth::Kind::DEFAULT_D24S8,
            "local offscreen draw does not veto the scene");
      f.Start();
      f.pick.Clear(TEXTURE, State(), 1.f);
      f.pick.Draw(State());
      auto opposite = draw;
      opposite.comparison = GL_GEQUAL;
      f.pick.Draw(opposite);
      f.Reject("opposite depth comparison on the same image");
    } else if (mode == 4 || mode == 5) {
      f.Start();
      f.pick.Clear(TEXTURE, State(), 1.f);
      Check(f.pick.Draw(State()) && !f.pick.Draw(draw), "incomplete draw after a whole draw");
#if defined(NR_NEXUS_DEV_CONTROL)
      f.pick.Reject("later");
      const auto& r = f.pick.observed;
      Check(!std::strcmp(r.reject, "partial_draw") && !std::strcmp(r.limit.kind, "subresource")
                && r.handle == TEXTURE && r.fbo == 3 && r.comparison == GL_LESS && r.expected == 1
                && r.writes == 1 && r.clears == 1, "first rejected draw preserved");
#endif
      f.Reject("partial draw still rejects the frame");
#if defined(NR_NEXUS_DEV_CONTROL)
      Check(!f.pick.observed.writes && !std::strcmp(f.pick.observed.reject, "none"), "seal resets the frame evidence");
#endif
    }
    const bool clear_ok = mode == 0 || mode == 3 || (mode >= 7 && mode <= 10) || mode == 12;
    Check(read(true).whole == clear_ok, "state that applies to clears");
  }
  gl = original;
  gl.scissor = true;
  gl.status = 0x8CD6;
  Check(!read(true).whole, "incomplete clear target");
  gl.status = original.status;
  Check(read(true).whole && read().whole, "full scissor box");
  gl.read = nullptr;
  d::State foreign;
  Check(!native.Read(f.scope, false, foreign), "read DC changed");
  gl = original;
  {
    depth::ScopedIgnore guard;
    Check(depth::ScopedIgnore::Active(), "internal operations excluded");
    gl.rc = nullptr;
    Check(!depth::ScopedIgnore::Active() && !native.Read(f.scope, false, foreign), "different context not masked");
    gl = original;
  }
  Check(!depth::ScopedIgnore::Active(), "guard lifetime");
#if defined(NR_NEXUS_DEV_CONTROL)
  d::ColorHint hint;
  hint.Read(14, native);
  Check(hint.frame == 14 && hint.slot == gl.slot && hint.type == d::RENDERBUFFER && hint.mask == 5,
        "DEV captures output zero routed to attachment two");
#endif
}
}  // namespace

int main() {
  Check(!depth::enabled && !d::observing.load(), "production disabled by default");
  for (bool reverse : {false, true}) {
    Valid(DEFAULT, depth::Kind::DEFAULT_D24S8, reverse);
    Valid(BUFFER, depth::Kind::RENDERBUFFER_D24S8, reverse);
    Valid(TEXTURE, depth::Kind::TEXTURE_2D_D24S8, reverse);
  }
  CheckEvidence();
  CheckStorage();
  CheckIdentity();
  CheckScope();
  CheckHostHandles();
  CheckCopyCallbacks();
  CheckNative();
  std::printf("PASS case=depth-events-gl evidence=CPU+MOCK bits=%zu dev=%d\n", sizeof(void*) * 8,
#if defined(NR_NEXUS_DEV_CONTROL)
              1
#else
              0
#endif
  );
}
