/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * SPDX-License-Identifier: MIT
 */
#pragma once

namespace video {
inline bool UsesGuides();
}  // namespace video

// Included by dlssnr.hpp inside internal. These records belong to the
// application's frame, not to the SR feature or to the generated presents.
// All frame and snapshot access is serialized by runtime_mutex.
namespace native_fg_input {

using fg::input::Lease;
using fg::input::Source;
using temporal_backend::client::GuideSubmission;
using Microsoft::WRL::ComPtr;

struct GameInputObservation {
  std::optional<Source> source;
  bool competing = false;

  bool BlocksIndependent() const noexcept { return competing || source.has_value(); }
};

struct GameInputProbe {
  output_framerate::GameInputBinding binding;
  output_framerate::OutputIdentity receiver;
  uint64_t xe_revision = 0;
  GameInputObservation observed;

  bool BlocksPrepare(int64_t now) const {
    if (observed.BlocksIndependent()) return true;
    if (!binding.output) return false;
    const auto current = output_framerate::ReadGameInputBinding(binding.output.swapchain, now);
    if (!fg::input::route.Automatic()) return current.output != binding.output || current.fsr_epoch != 0;
    if (current != binding) return true;
    if (receiver.view) {
      // A new SetEnabled can invalidate Off without replacing the proxy.
      return output_framerate::FindPresentColorOwnerForRoute(receiver) != binding.output
          || xe_revision != fg::xefg::OwnershipRevision();
    }
    return xe_revision != fg::xefg::OwnershipRevision() && !output_framerate::IsCurrentOutput(receiver);
  }
};

inline GameInputObservation ReadAutomaticGameInput(const output_framerate::OutputIdentity& output, int64_t now) {
  constexpr GameInputObservation unresolved{.competing = true};
  if (!output) return unresolved;
  const auto application = (output.view != 0 ? output_framerate::FindPresentColorOwnerForRoute(output) : output);
  const auto binding = output_framerate::ReadGameInputBinding(application.swapchain, now);
  if (binding.output != application || (!binding.native_output && (output.view || binding.HasCandidate()))) {
    return unresolved;
  }

  bool ambiguous = false;
  const auto receiver = output_framerate::ResolveRegisteredPresentOutput(application, &ambiguous);
  if (ambiguous || !receiver || (output.view && output != receiver)) return unresolved;
  // A successful game FG Evaluate still owns its image without a public
  // options record. A resource tag or a capability query alone does not.
  if (binding.native_evaluated) return unresolved;
  GameInputObservation result;
  if (binding.mode.value_or(0) != 0) {
    const auto viewport = output_framerate::NativeViewport(application);
    uintptr_t viewport_output = 0;
    if (!viewport || output_framerate::NativeViewportOutput(*viewport, &viewport_output) != application
        || viewport_output != binding.native_output) return unresolved;
    result.source = Source::DLSS_G;
  }
  if (binding.fsr_epoch) {
    if (result.source) return unresolved;
    const auto fsr = output_framerate::Read(application, now);
    if (fsr.output != application || !fsr.native_fsr_submitted || fsr.native_fsr_multiplier < 2) return unresolved;
    result.source = fsr.native_fsr30 ? Source::FSR_30_FG : Source::FSR_FG;
  }
  if (receiver.view) {
    if (result.source) return unresolved;
    const auto xe = fg::xefg::ReadStatus(receiver, false, true);
    if (!xe || !xe->game_context || !*xe->game_context || xe->output != receiver
        || output_framerate::FindPresentColorOwnerForRoute(receiver) != application) return unresolved;
    if (!xe->owned && !xe->game_off) return unresolved;
    if (xe->owned) result.source = Source::XESS_FG;
  }
  // A proxy makes IsCurrentOutput(application) false by construction.
  // Recheck the physical registration and its exact receiver after reading
  // the SDK state, without holding the output registry across SDK locks.
  if (output_framerate::ReadGameInputBinding(application.swapchain, now) != binding
      || output_framerate::ResolveRegisteredPresentOutput(application, &ambiguous) != receiver
      || ambiguous) return unresolved;
  return result;
}

struct Copy {
  ComPtr<ID3D12Resource> image;
  ComPtr<ID3D12DescriptorHeap> heap;
  std::shared_ptr<submission::RecordingStatus> recording;
  GuideSubmission::ReadPoint read;

  bool Reusable() const {
    return (!read || read.fence->GetCompletedValue() >= read.value)
        && submission::ResourceReleasable(image.Get());
  }

  bool Order(ID3D12CommandQueue* queue, bool enqueue = true) const {
    if (!recording || !recording->submitted.load() || !recording->commands_closed.load()) return false;
    std::vector<std::pair<FenceRef, uint64_t>> tokens;
    const auto use = submission::UseSubmissionTokens(image.Get(), &tokens, recording.get(), true);
    if (use == submission::UseSubmission::kRetiredOnce) return true;
    if (use != submission::UseSubmission::kTokens || tokens.size() != 1) return false;
    const auto& [fence, value] = tokens.front();
    if (!value || fence.empty()) return false;
    const auto completed = fence->GetCompletedValue();
    return completed != UINT64_MAX && (completed >= value || !enqueue || SUCCEEDED(queue->Wait(fence.fence, value)));
  }
};

enum class Role : uint8_t { MOTION, DEPTH, HUDLESS, UI, EDITED_HUDLESS, EDITED_UI, PACKED_HUDLESS, COUNT };
struct Image {
  ComPtr<ID3D12Resource> texture;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uintptr_t identity = 0;
  uint32_t x = 0, y = 0, width = 0, height = 0;
  std::shared_ptr<Copy> snapshot;
  bool copy_on_read = false;

  bool Ready(ID3D12CommandQueue* queue, ID3D12Device* device, bool enqueue = true) const {
    ComPtr<ID3D12Device> owner;
    return texture && SUCCEEDED(texture->GetDevice(IID_PPV_ARGS(&owner)))
        && renodx::utils::directx::SameNativeObject(owner.Get(), device)
        && (!snapshot || snapshot->Order(queue, enqueue));
  }

  // The optional XeFG inputs share the base's color and texel domain.
  // A scene-linear auxiliary buffer cannot be tagged as an HDR10 backbuffer.
  bool FitsLayer(const D3D12_RESOURCE_DESC& base) const {
    if (!texture || x || y || width != base.Width || height != base.Height) return false;
    const auto layer = texture->GetDesc();
    return layer.Format == base.Format && layer.Width == base.Width && layer.Height == base.Height;
  }

  void MarkRead(const GuideSubmission::ReadPoint& point) const {
    if (snapshot) snapshot->read = point;
  }
};

// RenoDX MFG Unlock 2.1.1, nr_sl_guides.hpp. Keep a packed depth plane
// in its typeless family; the temporal shader selects its plane-zero SRV.
inline DXGI_FORMAT GuideCopyFormat(DXGI_FORMAT format, bool depth) {
  if (depth) {
    const auto family = ::scene_feed::live_policy::DepthCopyFormat(format);
    if (family == DXGI_FORMAT_R24G8_TYPELESS || family == DXGI_FORMAT_R32G8X24_TYPELESS) return family;
    return ControlMaskDepthViewFormat(format);
  }
  switch (format) {
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM: return format;
    case DXGI_FORMAT_R16G16_UNORM: return DXGI_FORMAT_R16G16_UNORM;
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_TYPELESS: return DXGI_FORMAT_R32G32_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

inline D3D12_RESOURCE_DESC GuideCopyShape(D3D12_RESOURCE_DESC source, bool depth) {
  const auto format = GuideCopyFormat(source.Format, depth);
  if (format != DXGI_FORMAT_UNKNOWN) {
    source.Format = format;
    source.Flags = D3D12_RESOURCE_FLAG_NONE;
  }
  return source;
}

// Only short-lived views require a copy. Never retain a swap-chain buffer;
// the recorded identity is compared against the actual application color.
inline std::array<std::vector<std::shared_ptr<Copy>>, static_cast<size_t>(Role::COUNT)> pools;
inline std::shared_ptr<Copy> AcquireFromPool(std::vector<std::shared_ptr<Copy>>& pool, ID3D12Device* device,
                                             D3D12_RESOURCE_DESC shape, bool edited, bool target = false) {
  auto entry = std::ranges::find_if(pool, [](const auto& item) { return item.use_count() == 1 && item->Reusable(); });
  if (entry == pool.end()) {
    if (pool.size() >= StreamlineViewportState::kFrames) return {};
    pool.push_back(std::make_shared<Copy>());
    entry = pool.end() - 1;
  }
  auto& copy = **entry;
  if (copy.image) {
    const auto existing = copy.image->GetDesc();
    ComPtr<ID3D12Device> owner;
    if (existing.Width != shape.Width || existing.Height != shape.Height || existing.Format != shape.Format
        || FAILED(copy.image->GetDevice(IID_PPV_ARGS(&owner))) || device != owner.Get()) {
      copy.image.Reset();
      copy.heap.Reset();
    }
  }
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  if (!copy.image) {
    if (edited && !SupportsCodecFormat(device, shape.Format)) return {};
    D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    shape.Flags = edited ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
        : target ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE;
    shape.Alignment = 0;
    shape.MipLevels = 1;
    shape.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
            read, nullptr, IID_PPV_ARGS(&copy.image)))) return {};
  }
  copy.read = {};
  return *entry;
}

inline std::shared_ptr<Copy> Acquire(Role role, ID3D12Device* device, D3D12_RESOURCE_DESC shape) {
  return AcquireFromPool(pools[static_cast<size_t>(role)], device, shape,
                         role == Role::EDITED_HUDLESS || role == Role::EDITED_UI, role == Role::PACKED_HUDLESS);
}

// A depth-stencil source must be copied as a whole subresource. Keep the
// active rectangle on the image; the shader selects it after the copy.
inline void CopyGuideImage(ID3D12GraphicsCommandList* commands, ID3D12Resource* destination,
                           ID3D12Resource* resource, D3D12_RESOURCE_STATES state) {
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const InjectedCommandScope injected;
  Transition(commands, resource, state, D3D12_RESOURCE_STATE_COPY_SOURCE, 0);
  Transition(commands, destination, read, D3D12_RESOURCE_STATE_COPY_DEST);
  CopyMip0(commands, destination, resource);
  Transition(commands, destination, D3D12_RESOURCE_STATE_COPY_DEST, read);
  Transition(commands, resource, D3D12_RESOURCE_STATE_COPY_SOURCE, state, 0);
}

inline std::shared_ptr<ID3D12Resource> ReserveDepthCopy(std::vector<std::shared_ptr<Copy>>& pool,
                                                        ID3D12Resource* source) {
  ComPtr<ID3D12Device> device;
  if (FAILED(source->GetDevice(IID_PPV_ARGS(&device)))) return {};
  const auto shape = GuideCopyShape(source->GetDesc(), true);
  try {
    const auto copy = AcquireFromPool(pool, device.Get(), shape, false);
    if (copy) return {copy, copy->image.Get()};
  } catch (const std::bad_alloc&) {
    // The other selected field can still be consumed.
  }
  return {};
}

inline void BindDepthState(GuideSubmission::NativeStates& states, const Image& depth,
                           const std::shared_ptr<ID3D12Resource>& copy) {
  if (copy) {
    states.depth = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    states.depth_copy = {.source = depth.texture.Get(), .state = depth.state, .target = copy, .record = CopyGuideImage};
  } else {
    states.depth = depth.state;
  }
}

inline bool RecordCopy(Copy& copy, ID3D12Resource* resource, D3D12_RESOURCE_STATES state,
                       ID3D12GraphicsCommandList* commands, std::shared_ptr<submission::RecordingStatus> recording) {
  if (!recording) return false;
  copy.recording = std::move(recording);
  submission::TrackUse(commands, copy.image.Get(), submission::UseKind::kIndependentGuide);
  CopyGuideImage(commands, copy.image.Get(), resource, state);
  return true;
}

inline bool NativeColorOnlyInput(Role role = Role::MOTION) {
  if (!UsesFrayxelGenerator(independent_fg_startup_engine.load(std::memory_order_acquire))) return false;
  // An independent reader may need one of the scene fields. It does not
  // use the optional overlay layers of a guided FG submission.
  return (role != Role::MOTION && role != Role::DEPTH)
      || (!NeedsPresentNrGroup() && !EffectiveNativeDlaaEnabled() && !video::UsesGuides());
}

inline Image Capture(Role role, ID3D12Resource* resource, D3D12_RESOURCE_STATES state,
                     uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                     bool through_present, ID3D12GraphicsCommandList* commands, bool listless_sl_tag = false) {
  // The Frayxel producer uses the already closed real color. Do not clone
  // native guides or HUD layers just to discard them at the handoff.
  if (NativeColorOnlyInput(role)) return {};
  if (!resource || state == UINT32_MAX) return {};
  renodx::utils::directx::NativeFromReShadeProxy(&resource);
  auto shape = resource->GetDesc();
  if (shape.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || shape.DepthOrArraySize != 1
      || shape.SampleDesc.Count != 1 || shape.Width > UINT32_MAX || x >= shape.Width || y >= shape.Height) return {};
  if (!width) width = static_cast<uint32_t>(shape.Width) - x;
  if (!height) height = shape.Height - y;
  if (width > shape.Width - x || height > shape.Height - y) return {};
  Image image{.texture = resource, .state = state,
              .identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(resource)),
              .x = x, .y = y, .width = width, .height = height};
  // Through-Present already owns the resource. Only a DSV with no legal
  // depth SRV needs a private, shader-readable member of the same family.
  if (through_present && !(shape.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
      && (role != Role::DEPTH || temporal_backend::dx12::NativeDepthSrvFormat(shape) != DXGI_FORMAT_UNKNOWN)) return image;
  // SL permits a null command buffer for through-Present tags. Let the
  // active game reader copy a non-SRV depth on its own application list.
  if (listless_sl_tag && through_present && role == Role::DEPTH
      && GuideCopyFormat(shape.Format, true) != DXGI_FORMAT_UNKNOWN) {
    image.copy_on_read = true;
    return image;
  }
  if (!commands || (commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT
                    && commands->GetType() != D3D12_COMMAND_LIST_TYPE_COMPUTE)) return {};
  ComPtr<ID3D12Device> device;
  if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return {};
  if (role == Role::MOTION || role == Role::DEPTH) shape = GuideCopyShape(shape, role == Role::DEPTH);
  const auto snapshot = Acquire(role, device.Get(), shape);
  if (!snapshot) return {};
  if (!RecordCopy(*snapshot, resource, state, commands, submission::ObserveRecording(commands))) return {};
  image.texture = snapshot->image;
  image.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  image.snapshot = snapshot;
  return image;
}

struct Parameters {
  float scale_x = 0.f, scale_y = 0.f;
  bool pixel_units = false;
  float jitter_x = 0.f, jitter_y = 0.f;
  bool inverted = false, jittered = false, reset = false;
  std::optional<StreamlineCameraConstants> camera;
  bool motion_compatible = true;
  bool depth_known = true;
  std::array<float, 16> clip_to_previous{};

  void BindCamera(GuideSubmission::NativeStates& states,
                  const std::optional<StreamlineCameraConstants>& previous = {}) const noexcept {
    if (reset || !scene_feed::Enabled() || PreferEstimatedMotion()) return;
    // SL supplies an unjittered row-vector transform in the tagged depth's
    // original Z domain. No M encoding or jitter phase is needed to project it.
    temporal_backend::SceneMotionDx12 relative;
    if (std::ranges::find(clip_to_previous, sl::INVALID_FLOAT) == clip_to_previous.end()
        && ::scene_feed::live_policy::UnrealCamera(clip_to_previous.data(), relative.camera)) {
      states.depth_camera = relative;
    } else if (camera && previous) {
      // XeFG provides absolute cameras. As in game_inputs::TakeCamera,
      // project between the two application frames, including swapped pairs.
      ::game_inputs::Camera now, before;
      if (::game_inputs::CameraFromMatrices(camera->view.data(), camera->projection.data(), now)
          && ::game_inputs::CameraFromMatrices(previous->view.data(), previous->projection.data(), before)
          && ::game_inputs::ClipToPrevClip(now, before, relative.camera)) {
        states.depth_camera = relative;
      }
    }
  }
};

struct Frame {
  std::optional<uint64_t> token;
  uintptr_t backbuffer = 0;
  Image motion, depth, hudless, ui;
  std::optional<Parameters> parameters;
  bool prepared = false;

  bool Complete() const { return prepared && motion.texture && depth.texture && parameters; }
};

struct Receipt {
  Lease lease;
  uint64_t epoch = 0, sequence = 0, token = 0;
  bool ready = false;  // Protocol ownership only. Each reader checks the delivered fields.
  Image hudless, ui, edited_hudless, edited_ui;
  std::optional<StreamlineCameraConstants> camera;

  bool Matches(uintptr_t frontend, uint64_t generation, uint64_t frame) const {
    return ready && lease.frontend == frontend && epoch == generation && frame == sequence
        && lease && lease == fg::input::route.Current();
  }
};

// One viewport owns this lane. The application's Present consumes the
// batch even on a miss. Token-less tags belong only to this interval and
// only supplement a single frame; they never bridge two SDK tokens.
struct Batch {
  Lease lease;
  std::vector<Frame> frames;
  std::optional<uint64_t> present_id;
  std::optional<uint64_t> last;

  Frame& For(const Lease& owner, std::optional<uint64_t> token) {
    if (lease != owner) {
      lease = owner;
      frames.clear();
      present_id.reset();
      last.reset();
    }
    for (auto& frame : frames) {
      if (frame.token == token) return frame;
    }
    if (frames.size() == StreamlineViewportState::kFrames) frames.erase(frames.begin());
    return frames.emplace_back(Frame{.token = token});
  }

  struct Match {
    Frame* frame = nullptr;
    Frame* legacy = nullptr;

    const Image& Field(Image Frame::*role) const {
      return legacy && !(frame->*role).texture ? legacy->*role : frame->*role;
    }
  };

  // A discovery query must not advance the game's token or order any GPU work.
  Match Peek(const Lease& owner, uintptr_t color) {
    if (owner != lease) return {};
    Frame* match = nullptr;
    Frame* legacy = nullptr;
    for (auto& frame : frames) {
      if (!frame.token) {
        legacy = &frame;
        continue;
      }
      if ((present_id && frame.token != present_id) || (frame.backbuffer && frame.backbuffer != color)) continue;
      if (match) return {};
      match = &frame;
    }
    if (!match || match->token == last || (owner.source == Source::XESS_FG && !present_id)) return {};
    if (!match->prepared && !present_id && (!color || match->backbuffer != color)) return {};
    if (legacy && (frames.size() != 2 || (legacy->backbuffer && legacy->backbuffer != color))) legacy = nullptr;
    return {match, legacy};
  }

  std::optional<Frame> Take(const Lease& owner, uintptr_t color) {
    if (owner != lease) return std::nullopt;
    const auto [match, legacy] = Peek(owner, color);
    auto recorded = std::exchange(frames, {});
    present_id.reset();
    if (!match) return std::nullopt;
    if (legacy) {
      if (!match->motion.texture) match->motion = std::move(legacy->motion);
      if (!match->depth.texture) match->depth = std::move(legacy->depth);
      if (!match->hudless.texture) match->hudless = std::move(legacy->hudless);
      if (!match->ui.texture) match->ui = std::move(legacy->ui);
    }
    last = match->token;
    return std::move(*match);
  }
};
inline Batch batch;

#if defined(NR_NEXUS_DEV_CONTROL)
struct Fsr30Diagnostics {
  std::atomic_uint32_t dx12{}, creations{}, flags{}, tracked{}, configurations{}, requested{}, enabled{};
  std::atomic_uint32_t dispatches{}, accepted{};
  std::atomic_uintptr_t context{}, window{}, motion{}, depth{};
  std::atomic_int32_t result{};
};
inline Fsr30Diagnostics legacy_trace;

// The SL call can precede ETW start by many frames. Record the last observed
// handoff alongside each still-live input set, before Present consumes it.
inline void TracePending(uintptr_t frontend, uint64_t epoch, uint64_t sequence, uintptr_t color) {
  namespace trace = temporal_backend::xefg_stage_timing;
  if (!trace::Enabled()) return;
  const auto& options = fg::native_options::internal::sl_options;
  const auto current = fg::input::route.Current();
  if (fg::input::route.Selected() == Source::FSR_30_FG) {
    const auto& legacy = legacy_trace;
    TraceLoggingWrite(trace::Provider(), "NativeFgFsr30State", TraceLoggingLevel(5),
        TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
        TraceLoggingUInt32(legacy.dx12.load(), "Dx12Backend"),
        TraceLoggingUInt32(legacy.creations.load(), "Creations"), TraceLoggingUInt32(legacy.flags.load(), "Flags"),
        TraceLoggingUInt32(legacy.tracked.load(), "Tracked"), TraceLoggingUInt64(legacy.context.load(), "Context"),
        TraceLoggingUInt32(legacy.configurations.load(), "Configurations"), TraceLoggingUInt64(legacy.window.load(), "Window"),
        TraceLoggingUInt32(legacy.requested.load(), "Requested"), TraceLoggingUInt32(legacy.enabled.load(), "Forwarded"),
        TraceLoggingInt32(legacy.result.load(), "ConfigureResult"), TraceLoggingUInt32(legacy.dispatches.load(), "Calls"),
        TraceLoggingUInt32(legacy.accepted.load(), "Accepted"), TraceLoggingUInt64(legacy.motion.load(), "Motion"),
        TraceLoggingUInt64(legacy.depth.load(), "Depth"));
  }
  if (fg::input::route.Selected() == Source::XESS_FG) {
    const auto& xe = fg::xefg::input_trace;
    TraceLoggingWrite(trace::Provider(), "NativeFgXeState", TraceLoggingLevel(5),
        TraceLoggingUInt64(sequence, "Sequence"), TraceLoggingUInt64(xe.enables.load(), "Enables"),
        TraceLoggingUInt64(xe.context.load(), "Context"), TraceLoggingUInt64(xe.frontend.load(), "Frontend"),
        TraceLoggingUInt64(xe.generation.load(), "Generation"), TraceLoggingUInt32(xe.requested.load(), "Requested"),
        TraceLoggingUInt32(xe.forwarded.load(), "Forwarded"), TraceLoggingUInt32(xe.ordered.load(), "Ordered"),
        TraceLoggingInt32(xe.enable_result.load(), "Result"), TraceLoggingUInt64(xe.tags.load(), "Tags"),
        TraceLoggingInt32(xe.resource_result.load(), "ResourceResult"), TraceLoggingUInt64(xe.constants.load(), "Constants"),
        TraceLoggingInt32(xe.constants_result.load(), "ConstantResult"), TraceLoggingUInt64(xe.presents.load(), "Presents"),
        TraceLoggingInt32(xe.present_result.load(), "PresentResult"), TraceLoggingUInt32(xe.present_id.load(), "PresentId"));
  }
  TraceLoggingWrite(trace::Provider(), "NativeFgGuideInput", TraceLoggingLevel(5),
      TraceLoggingUInt32(static_cast<uint32_t>(fg::input::route.Selected()), "Selected"),
      TraceLoggingUInt64(frontend, "Frontend"), TraceLoggingUInt64(epoch, "Epoch"),
      TraceLoggingUInt64(sequence, "Sequence"), TraceLoggingUInt64(color, "ApplicationColor"),
      TraceLoggingUInt32(options.calls.load(), "SlCalls"), TraceLoggingUInt32(options.viewport.load(), "SlView"),
      TraceLoggingUInt32(options.version.load(), "SlVersion"), TraceLoggingUInt32(options.requested.load(), "SlMode"),
      TraceLoggingUInt32(options.forwarded.load(), "SlForwarded"), TraceLoggingUInt32(options.result.load(), "SlResult"),
      TraceLoggingUInt64(options.frontend.load(), "SlFrontend"), TraceLoggingUInt64(current.frontend, "ActiveFrontend"),
      TraceLoggingUInt64(current.context, "Context"), TraceLoggingUInt64(current.generation, "Generation"),
      TraceLoggingUInt32(static_cast<uint32_t>(batch.frames.size()), "Packets"),
      TraceLoggingUInt64(batch.present_id.value_or(UINT64_MAX), "PresentId"));
  for (const auto& frame : batch.frames) {
    TraceLoggingWrite(trace::Provider(), "NativeFgGuidePacket", TraceLoggingLevel(5),
        TraceLoggingUInt64(frontend, "Frontend"), TraceLoggingUInt64(epoch, "Epoch"),
        TraceLoggingUInt64(sequence, "Sequence"), TraceLoggingUInt64(frame.token.value_or(UINT64_MAX), "FrameToken"),
        TraceLoggingUInt64(batch.lease.generation, "Generation"), TraceLoggingUInt64(frame.backbuffer, "Backbuffer"),
        TraceLoggingUInt64(frame.motion.identity, "Motion"), TraceLoggingUInt64(frame.depth.identity, "Depth"),
        TraceLoggingUInt64(frame.hudless.identity, "Hudless"), TraceLoggingUInt64(frame.ui.identity, "UI"),
        TraceLoggingUInt32(frame.motion.snapshot != nullptr, "MotionCopy"),
        TraceLoggingUInt32(frame.depth.snapshot != nullptr, "DepthCopy"),
        TraceLoggingUInt32(frame.prepared, "Prepared"), TraceLoggingUInt32(frame.Complete(), "Complete"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->scale_x : 0.f, "ScaleX"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->scale_y : 0.f, "ScaleY"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->jitter_x : 0.f, "JitterX"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->jitter_y : 0.f, "JitterY"));
  }
}
#endif

inline void ObserveConstants(uint32_t view, uint32_t index, const sl::Constants& values,
                             const std::optional<StreamlineCameraConstants>& camera, bool success) {
  const auto owner = fg::input::route.Current();
  if (owner.source != Source::DLSS_G || owner.context != view) return;
  auto& frame = batch.For(owner, index);
  frame.parameters.reset();
  frame.prepared = false;
  if (!success || values.structType != sl::Constants::s_structType || values.structVersion < sl::kStructVersion1) return;
  if (NativeColorOnlyInput()) {
    frame.prepared = true;
    frame.parameters = Parameters{.reset = values.reset == sl::eTrue};
    return;
  }
  frame.parameters = Parameters{.scale_x = values.mvecScale.x, .scale_y = values.mvecScale.y,
      .jitter_x = values.jitterOffset.x, .jitter_y = values.jitterOffset.y,
      .inverted = values.depthInverted == sl::eTrue, .jittered = values.motionVectorsJittered == sl::eTrue,
      .reset = values.reset == sl::eTrue, .camera = camera,
      .motion_compatible = values.motionVectors3D != sl::eTrue && values.cameraMotionIncluded != sl::eFalse
          && values.motionVectorsJittered != sl::eInvalid,
      .depth_known = values.depthInverted != sl::eInvalid,
      .clip_to_previous = std::bit_cast<std::array<float, 16>>(values.clipToPrevClip)};
  frame.prepared = true;
}

inline void ObserveTags(uint32_t view, std::optional<uint32_t> index, const sl::ResourceTag* tags,
                        uint32_t count, sl::CommandBuffer* commands) {
  const auto owner = fg::input::route.Current();
  if (owner.source != Source::DLSS_G || owner.context != view || tags == nullptr) return;
  ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(commands));
  RuntimeLock lock(runtime_mutex);
  auto& frame = batch.For(owner, index);
  for (uint32_t i = 0; i < count; ++i) {
    const auto& tag = tags[i];
    Role role;
    Image* dst = nullptr;
    switch (tag.type) {
      case sl::kBufferTypeMotionVectors: role = Role::MOTION; dst = &frame.motion; break;
      case sl::kBufferTypeDepth: role = Role::DEPTH; dst = &frame.depth; break;
      case sl::kBufferTypeHUDLessColor: role = Role::HUDLESS; dst = &frame.hudless; break;
      case sl::kBufferTypeUIColorAndAlpha: role = Role::UI; dst = &frame.ui; break;
      case sl::kBufferTypeBackbuffer: {
        const auto image = ToStreamlineResourceRef(tag);
        frame.backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(image.resource));
        continue;
      }
      default: continue;
    }
    const auto image = ToStreamlineResourceRef(tag);
    *dst = Capture(role, image.resource, static_cast<D3D12_RESOURCE_STATES>(image.state),
                   image.extent.left, image.extent.top, image.extent.width, image.extent.height,
                   tag.lifecycle == sl::ResourceLifecycle::eValidUntilPresent, list.Get(),
                   /*listless_sl_tag=*/commands == nullptr);
  }
}

// Intel carries its own integer frame ID; only the ID selected by
// SetPresentId can be consumed by the frontend. A tag can precede constants.
namespace xe {
namespace abi = fg::xefg::abi;

inline void Tag(void* context, ID3D12CommandList* commands, uint32_t id, const abi::Resource& data, uint32_t flags) {
  const auto lease = fg::input::route.Current();
  if (lease.source != Source::XESS_FG || lease.context != reinterpret_cast<uintptr_t>(context)) return;
  ComPtr<ID3D12GraphicsCommandList> list;
  if (commands) {
    list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(commands)));
  }
  RuntimeLock lock(runtime_mutex);
  auto& frame = batch.For(lease, id);
  Role role;
  Image* dst = nullptr;
  switch (data.type) {
    case 0: role = Role::HUDLESS; dst = &frame.hudless; break;
    case 1: role = Role::DEPTH; dst = &frame.depth; break;
    case 2: role = Role::MOTION; dst = &frame.motion; break;
    case 3:
      if (flags & (1u << 5)) return;  // Standalone input is premultiplied.
      role = Role::UI;
      dst = &frame.ui;
      break;
    case 4:
      frame.backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(data.resource));
      return;
    default: return;
  }
  *dst = Capture(role, data.resource, data.state, data.base.x, data.base.y, data.size.x, data.size.y,
                 data.validity == 0, list.Get());
}

inline void Constants(void* context, uint32_t id, const abi::Constants& data, uint32_t flags) {
  const auto lease = fg::input::route.Current();
  if (lease.source != Source::XESS_FG || lease.context != reinterpret_cast<uintptr_t>(context)) return;
  RuntimeLock lock(runtime_mutex);
  auto& frame = batch.For(lease, id);
  const bool ndc = (flags & (1u << 3)) != 0;
  StreamlineCameraConstants camera{.jitter_x = data.jitter_x, .jitter_y = data.jitter_y,
      .depth_inverted = (flags & 1) != 0, .motion_jittered = (flags & (1u << 4)) != 0, .reset = data.reset != 0};
  std::copy_n(data.view, 16, camera.view.begin());
  std::copy_n(data.projection, 16, camera.projection.begin());
  frame.parameters = Parameters{
      .scale_x = data.motion_scale_x * (ndc ? .5f : 1.f), .scale_y = data.motion_scale_y * (ndc ? -.5f : 1.f),
      .pixel_units = !ndc, .jitter_x = data.jitter_x, .jitter_y = data.jitter_y, .inverted = camera.depth_inverted,
      .jittered = camera.motion_jittered, .reset = camera.reset, .camera = camera};
  frame.prepared = true;
}

inline void PresentId(void* context, uint32_t id) {
  const auto lease = fg::input::route.Current();
  if (lease.source != Source::XESS_FG || lease.context != reinterpret_cast<uintptr_t>(context)) return;
  RuntimeLock lock(runtime_mutex);
  batch.For(lease, id);
  batch.present_id = id;
}

inline constexpr fg::xefg::GameInput kCallbacks{Tag, Constants, PresentId};

}  // namespace xe
}  // namespace native_fg_input
