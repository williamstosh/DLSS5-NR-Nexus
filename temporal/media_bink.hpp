/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "../detour_guard.hpp"

namespace renodx::addons::dlss5::temporal_media::bink {

inline constexpr size_t PLANE_COUNT = 3;
inline constexpr size_t TILE_COUNT = 3;
inline constexpr uint32_t TILE_COLUMNS = 48;
inline constexpr uint32_t TILE_ROWS = 32;

struct Tile {
  uint32_t left = 0;
  uint32_t top = 0;
  uint32_t right = 0;
  uint32_t bottom = 0;
};

inline Tile Region(uint32_t width, uint32_t height, size_t tile) noexcept {
  constexpr std::array x{2u, 5u, 3u};
  constexpr std::array y{2u, 3u, 5u};
  if (width == 0 || height == 0 || tile >= TILE_COUNT) return {};
  const uint32_t columns = (std::min)(width, TILE_COLUMNS);
  const uint32_t rows = (std::min)(height, TILE_ROWS);
  const auto left = (std::min)(width - columns, static_cast<uint32_t>(uint64_t{width} * x[tile] / 8));
  const auto top = (std::min)(height - rows, static_cast<uint32_t>(uint64_t{height} * y[tile] / 8));
  return {.left = left, .top = top, .right = left + columns, .bottom = top + rows};
}

namespace internal {

inline constexpr uint32_t FINGERPRINT_ROWS = 4;
inline constexpr uint64_t FNV_OFFSET = 14695981039346656037ULL;
inline constexpr uint64_t FNV_PRIME = 1099511628211ULL;

template <typename ReadRow>
uint64_t HashTile(uint32_t width, uint32_t height, const ReadRow& read_row) noexcept {
  if (width == 0 || width > TILE_COLUMNS || height == 0 || height > TILE_ROWS) return 0;
  uint64_t hash = FNV_OFFSET;
  std::array<uint8_t, TILE_COLUMNS> storage;
  for (uint32_t index = 0; index < FINGERPRINT_ROWS; ++index) {
    const auto y = (2 * index + 1) * height / (2 * FINGERPRINT_ROWS);
    const uint8_t* bytes = read_row(y, storage.data(), width);
    if (bytes == nullptr) return 0;
    for (uint32_t x = 0; x < width; ++x) {
      hash = (hash ^ bytes[x]) * FNV_PRIME;
    }
  }
  return (hash == 0 ? 1 : hash);
}

}  // namespace internal

// Pass the top left of the requested tile from a completed, readable GPU copy.
inline uint64_t Fingerprint(const void* bytes, size_t row_pitch, uint32_t width, uint32_t height) noexcept {
  if (bytes == nullptr || row_pitch < width) return 0;
  return internal::HashTile(width, height, [&](uint32_t y, uint8_t*, uint32_t) {
    return static_cast<const uint8_t*>(bytes) + size_t{y} * row_pitch;
  });
}

struct PlaneMark {
  uint32_t width = 0;
  uint32_t height = 0;
  std::array<uint64_t, TILE_COUNT> hashes = {};
  bool operator==(const PlaneMark&) const = default;
};

struct BodyMark {
  uint64_t source_id = 0;
  uint64_t generation = 0;
  uint64_t completed_token = 0;
  int64_t observed_ns = 0;
  uint32_t visible_width = 0;
  uint32_t visible_height = 0;
  std::array<PlaneMark, PLANE_COUNT> planes = {};
};

namespace internal {

// Interoperable fields observed on the qualified SDK build. The engine owns
// these CPU buffers until it changes registration or closes the decoder.
struct RegisteredPlane {
  uintptr_t pixels = 0;
  uint32_t allocated = 0;
  uint32_t pitch = 0;
};
struct RegisteredFrames {
  uint32_t count = 0;
  uint32_t y_width = 0;
  uint32_t y_height = 0;
  uint32_t chroma_width = 0;
  uint32_t chroma_height = 0;
  uint32_t slot = 0;
  std::array<std::array<RegisteredPlane, 5>, 3> frames = {};
};
struct DecoderPosition {
  uint32_t visible_width = 0;
  uint32_t visible_height = 0;
  uint32_t total_frames = 0;
  uint32_t frame = 0;
  uint32_t finished_frame = 0;
};
static_assert(sizeof(RegisteredPlane) == 16 && offsetof(RegisteredPlane, pitch) == 12);
static_assert(sizeof(RegisteredFrames) == 264 && offsetof(RegisteredFrames, frames) == 24);
static_assert(sizeof(DecoderPosition) == 20 && offsetof(DecoderPosition, finished_frame) == 16);

constexpr size_t REGISTRATION_OFFSET = 0xB0;
constexpr uint32_t MAX_TEXTURE_EXTENT = 16384;
// Keep recent completed pictures for a draw that consumes an earlier upload.
// The renderer takes a copy before scheduling asynchronous GPU verification.
constexpr size_t HISTORY_SIZE = 8;

struct Submission {
  uint32_t slot = 0;
  uint32_t frame = 0;
};

struct Source {
  void* decoder = nullptr;
  uint64_t id = 0;
  uint64_t generation = 1;
  uint64_t revision = 0;
  unsigned calls = 0;
  const void* registration = nullptr;
  std::optional<Submission> pending;
  std::array<BodyMark, HISTORY_SIZE> history = {};
  size_t next = 0;
  size_t size = 0;

  void Reset() noexcept {
    ++generation;
    pending.reset();
    next = 0;
    size = 0;
  }
};

enum Method : size_t { OPEN,
                       REGISTER,
                       SUBMIT,
                       WAIT,
                       ADVANCE,
                       SEEK,
                       CLOSE,
                       METHOD_COUNT };

struct CallToken {
  uint64_t source = 0;
  uint64_t revision = 0;
};

struct MethodSlot {
  void* real = nullptr;
  detour_guard::Record record;
};

struct State {
  std::shared_mutex sources_mutex;
  std::vector<Source> sources;
  uint64_t next_source = 0;
  uint64_t next_completion = 0;
  std::mutex hooks_mutex;
  std::array<MethodSlot, METHOD_COUNT> methods;
  HMODULE module = nullptr;
  std::atomic_bool installed = false;
};

static State state;

inline auto Find(void* decoder) {
  return std::ranges::find(state.sources, decoder, &Source::decoder);
}

inline const void* CurrentRegistration(const void* decoder) noexcept {
  const void* registered = nullptr;
  const auto address = reinterpret_cast<uintptr_t>(decoder) + REGISTRATION_OFFSET;
  if (decoder == nullptr || !detour_guard::ReadCode(reinterpret_cast<const void*>(address), &registered, sizeof(registered))) return nullptr;
  return registered;
}

inline std::optional<Submission> ReadSubmission(const Source& source) noexcept {
  if (source.registration == nullptr || source.pending) return {};
  RegisteredFrames frames;
  DecoderPosition position;
  if (CurrentRegistration(source.decoder) != source.registration
      || !detour_guard::ReadCode(source.registration, &frames, sizeof(frames))
      || !detour_guard::ReadCode(source.decoder, &position, sizeof(position))
      || frames.slot >= frames.count || frames.count > frames.frames.size()
      || position.frame == 0 || position.frame > position.total_frames) return {};
  return Submission{.slot = frames.slot, .frame = position.frame};
}

inline void Publish(Source* source, Submission expected, int64_t observed_ns) noexcept {
  if (source->registration == nullptr) return;
  RegisteredFrames frames;
  DecoderPosition position;
  if (CurrentRegistration(source->decoder) != source->registration
      || !detour_guard::ReadCode(source->registration, &frames, sizeof(frames))
      || !detour_guard::ReadCode(source->decoder, &position, sizeof(position))
      || frames.slot >= frames.count || frames.count > frames.frames.size()
      || expected.slot >= frames.count || frames.slot != (expected.slot + 1) % frames.count
      || position.finished_frame != expected.frame
      || position.visible_width == 0 || position.visible_height == 0
      || position.visible_width > frames.y_width || position.visible_height > frames.y_height
      || frames.y_width > MAX_TEXTURE_EXTENT || frames.y_height > MAX_TEXTURE_EXTENT
      || frames.chroma_width > frames.y_width || frames.chroma_height > frames.y_height
      || frames.chroma_width < (position.visible_width + 1) / 2
      || frames.chroma_height < (position.visible_height + 1) / 2) return;

  BodyMark mark{.source_id = source->id, .generation = source->generation, .observed_ns = observed_ns, .visible_width = position.visible_width, .visible_height = position.visible_height};
  for (size_t plane = 0; plane < PLANE_COUNT; ++plane) {
    auto& out = mark.planes[plane];
    out.width = (plane == 0 ? frames.y_width : frames.chroma_width);
    out.height = (plane == 0 ? frames.y_height : frames.chroma_height);
    const auto& input = frames.frames[frames.slot][plane];
    if (input.pixels == 0 || input.allocated == 0 || input.pitch < out.width
        || (std::numeric_limits<uintptr_t>::max)() - input.pixels < uint64_t{input.pitch} * out.height) return;

    for (size_t tile = 0; tile < out.hashes.size(); ++tile) {
      const auto region = Region(out.width, out.height, tile);
      out.hashes[tile] = HashTile(region.right - region.left, region.bottom - region.top,
                                  [&](uint32_t y, uint8_t* storage, uint32_t width) -> const uint8_t* {
                                    const auto row = input.pixels + uintptr_t{region.top + y} * input.pitch + region.left;
                                    return detour_guard::ReadCode(reinterpret_cast<const void*>(row), storage, width) ? storage : nullptr;
                                  });
      if (out.hashes[tile] == 0) return;
    }
  }
  mark.completed_token = ++state.next_completion;
  source->history[source->next] = mark;
  source->next = (source->next + 1) % source->history.size();
  if (source->size < source->history.size()) {
    ++source->size;
  }
}

// Do not cover an SDK call with our source lock. Overlapping access to one
// decoder can discard evidence but never changes the player's SDK result.
template <typename Before>
CallToken Enter(void* decoder, const Before& before, bool register_source = false, bool retires_history = false) {
  if (!state.installed.load(std::memory_order_acquire) || decoder == nullptr) return {};
  std::unique_lock lock(state.sources_mutex);
  if (!state.installed.load(std::memory_order_relaxed)) return {};
  auto source = Find(decoder);
  if (source == state.sources.end()) {
    if (!register_source) return {};
    state.sources.push_back({.decoder = decoder, .id = ++state.next_source});
    source = std::prev(state.sources.end());
  }
  if (source->calls++ != 0) {
    ++source->revision;
    source->pending.reset();
    if (retires_history) {
      before(&*source);
    }
    return {.source = source->id};
  }
  before(&*source);
  return {.source = source->id, .revision = ++source->revision};
}

template <typename After>
void Leave(void* decoder, CallToken token, const After& after) {
  if (token.source == 0) return;
  std::unique_lock lock(state.sources_mutex);
  const auto source = Find(decoder);
  if (source == state.sources.end() || source->id != token.source) return;
  --source->calls;
  if (source->revision == token.revision && source->calls == 0) {
    after(&*source);
  }
}

static void* WINAPI Open(const void* name_or_source, uint32_t flags) {
  using Function = void*(WINAPI*)(const void*, uint32_t);
  void* decoder = reinterpret_cast<Function>(state.methods[OPEN].real)(name_or_source, flags);
  if (decoder == nullptr || !state.installed.load(std::memory_order_acquire)) return decoder;
  std::unique_lock lock(state.sources_mutex);
  if (!state.installed.load(std::memory_order_relaxed)) return decoder;
  const auto source = Find(decoder);
  if (source != state.sources.end()) {
    *source = {.decoder = decoder, .id = ++state.next_source};
  } else {
    state.sources.push_back({.decoder = decoder, .id = ++state.next_source});
  }
  return decoder;
}

static void WINAPI Register(void* decoder, const void* buffers) {
  using Function = void(WINAPI*)(void*, const void*);
  const auto original = reinterpret_cast<Function>(state.methods[REGISTER].real);
  if (buffers == nullptr) {
    original(decoder, buffers);
    return;
  }
  const auto token = Enter(decoder, [](Source* source) {
    source->Reset();
    source->registration = nullptr; }, true, true);
  original(decoder, buffers);
  Leave(decoder, token, [&](Source* source) {
    if (CurrentRegistration(decoder) == buffers) {
      source->registration = buffers;
    }
  });
}

static int32_t WINAPI Submit(void* decoder, const uint32_t* threads, int32_t count) {
  using Function = int32_t(WINAPI*)(void*, const uint32_t*, int32_t);
  std::optional<Submission> before;
  const auto token = Enter(decoder, [&](Source* source) {
    before = ReadSubmission(*source);
  });
  const auto result = reinterpret_cast<Function>(state.methods[SUBMIT].real)(decoder, threads, count);
  Leave(decoder, token, [&](Source* source) {
    if (result != 0) {
      source->pending = before;
    }
  });
  return result;
}

static int32_t WINAPI Wait(void* decoder, int32_t timeout_us) {
  using Function = int32_t(WINAPI*)(void*, int32_t);
  const auto token = Enter(decoder, [](Source*) {});
  const auto result = reinterpret_cast<Function>(state.methods[WAIT].real)(decoder, timeout_us);
  if (token.source == 0) return result;
  const auto observed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
  Leave(decoder, token, [&](Source* source) {
    // The public wait also returns success with no job. Only a recorded
    // successful dispatch may furnish a new completion, even with one slot.
    if (result == 0 || !source->pending) return;
    const auto submission = std::exchange(source->pending, std::nullopt);
    Publish(source, *submission, observed_ns);
  });
  return result;
}

static void WINAPI Advance(void* decoder) {
  using Function = void(WINAPI*)(void*);
  DecoderPosition previous{};
  const auto token = Enter(decoder, [&](Source* source) {
    if (source->registration != nullptr) {
      detour_guard::ReadCode(decoder, &previous, sizeof(previous));
    }
  });
  reinterpret_cast<Function>(state.methods[ADVANCE].real)(decoder);
  Leave(decoder, token, [&](Source* source) {
    DecoderPosition position;
    if (previous.frame != 0 && detour_guard::ReadCode(decoder, &position, sizeof(position))
        && position.frame < previous.frame) {
      source->Reset();
    }
  });
}

static void WINAPI Seek(void* decoder, uint32_t frame, uint32_t flags) {
  using Function = void(WINAPI*)(void*, uint32_t, uint32_t);
  const auto token = Enter(decoder, [](Source* source) {
    // The measured SDK ignores Goto while an accepted asynchronous job is
    // outstanding. In the ordinary non-overlapping sequence that is no seek.
    if (!source->pending) {
      source->Reset();
    } }, false, true);
  reinterpret_cast<Function>(state.methods[SEEK].real)(decoder, frame, flags);
  Leave(decoder, token, [](Source*) {});
}

static void WINAPI Close(void* decoder) {
  using Function = void(WINAPI*)(void*);
  if (state.installed.load(std::memory_order_acquire)) {
    std::unique_lock lock(state.sources_mutex);
    const auto source = Find(decoder);
    if (source != state.sources.end()) {
      state.sources.erase(source);
    }
  }
  reinterpret_cast<Function>(state.methods[CLOSE].real)(decoder);
}

static constexpr std::array METHOD_NAMES{"BinkOpen", "BinkRegisterFrameBuffers", "BinkDoFrameAsyncMulti",
                                         "BinkDoFrameAsyncWait", "BinkNextFrame", "BinkGoto", "BinkClose"};

inline auto Hooks() {
  const std::array callbacks{reinterpret_cast<void*>(&Open), reinterpret_cast<void*>(&Register),
                             reinterpret_cast<void*>(&Submit), reinterpret_cast<void*>(&Wait),
                             reinterpret_cast<void*>(&Advance), reinterpret_cast<void*>(&Seek),
                             reinterpret_cast<void*>(&Close)};
  std::array<detour_guard::Hook, METHOD_COUNT> hooks;
  for (size_t i = 0; i < hooks.size(); ++i) {
    hooks[i] = {.name = METHOD_NAMES[i], .real = &state.methods[i].real, .detour = callbacks[i], .record = &state.methods[i].record};
  }
  return hooks;
}

}  // namespace internal

// Call outside DllMain. No decoder is loaded by Nexus. The timestamp and image
// size identify the audited x64 2020.06.2 ABI, not a game's executable.
inline bool Install() {
  auto& state = internal::state;
  if (state.installed.load(std::memory_order_acquire)) return true;
  std::unique_lock lock(state.hooks_mutex);
  if (state.installed.load(std::memory_order_relaxed)) return true;
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(0, L"bink2w64.dll", &module)) return false;

  constexpr uint64_t VERIFIED_DECODER_IMAGE = 0x5EE7EFFD0007D000ULL;
  const auto hooks = internal::Hooks();
  bool compatible = (detour_guard::ImageIdentity(module) == VERIFIED_DECODER_IMAGE);
  for (const auto& hook : hooks) {
    if (!compatible) break;
    const auto target = GetProcAddress(module, hook.name);
    HMODULE owner = nullptr;
    compatible = target != nullptr
                 && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCWSTR>(target), &owner)
                 && owner == module;
    if (compatible) {
      *hook.real = reinterpret_cast<void*>(target);
    }
  }
  if (compatible) {
    size_t failures = 0;
    if (detour_guard::AttachAll(hooks, &failures) == hooks.size()) {
      state.module = module;
      state.installed.store(true, std::memory_order_release);
      return true;
    }
    for (const auto& hook : hooks) {
      detour_guard::Detach(hook);
    }
  } else {
    for (const auto& hook : hooks) {
      detour_guard::Forget(hook);
    }
  }
  lock.unlock();
  FreeLibrary(module);
  return false;
}

inline void Shutdown() {
  auto& state = internal::state;
  std::unique_lock lock(state.hooks_mutex);
  state.installed.store(false, std::memory_order_release);
  if (state.module == nullptr) return;
  for (const auto& hook : internal::Hooks()) {
    detour_guard::Detach(hook);
  }
  {
    std::unique_lock sources_lock(state.sources_mutex);
    state.sources.clear();
  }
  const auto module = std::exchange(state.module, nullptr);
  lock.unlock();
  FreeLibrary(module);
}

inline bool HasSources() {
  auto& state = internal::state;
  if (!state.installed.load(std::memory_order_acquire)) return false;
  std::shared_lock lock(state.sources_mutex);
  return std::ranges::any_of(state.sources, [](const internal::Source& source) { return source.size != 0; });
}

inline std::vector<BodyMark> Snapshot() {
  auto& state = internal::state;
  if (!state.installed.load(std::memory_order_acquire)) return {};
  std::shared_lock lock(state.sources_mutex);
  std::vector<BodyMark> marks;
  for (const auto& source : state.sources) {
    const auto first = (source.next + source.history.size() - source.size) % source.history.size();
    for (size_t i = 0; i < source.size; ++i) {
      marks.push_back(source.history[(first + i) % source.history.size()]);
    }
  }
  return marks;
}

inline bool IsCurrent(const BodyMark& mark) {
  auto& state = internal::state;
  if (!state.installed.load(std::memory_order_acquire) || mark.completed_token == 0) return false;
  std::shared_lock lock(state.sources_mutex);
  return std::ranges::any_of(state.sources, [&](const internal::Source& source) {
    return source.id == mark.source_id && source.generation == mark.generation;
  });
}

}  // namespace renodx::addons::dlss5::temporal_media::bink
