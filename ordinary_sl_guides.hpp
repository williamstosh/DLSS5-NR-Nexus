/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * SPDX-License-Identifier: MIT
 *
 * Motion and depth copy formats adapted from RenoDX MFG Unlock 2.1.1.
 * See third_party/reno-mfg-unlock/LICENSE.
 */
#pragma once

// Included inside internal, after the shared D3D12 snapshot helpers.
// All receipt access is under runtime_mutex. Native FG keeps its own lease,
// inputs and surface pool.
inline bool InstallPresentSourceHooks(ID3D12GraphicsCommandList* list);
inline bool PresentSourceUnpredicated(ID3D12GraphicsCommandList* list);

namespace ordinary_sl_guides {

using native_fg_input::Copy;
using native_fg_input::Image;
using native_fg_input::Parameters;

struct Key {
  uint32_t viewport = 0;
  std::optional<uint32_t> frame;
  uint64_t configuration = 0;
  bool operator==(const Key&) const = default;
};

struct Tag {
  Image image;
  std::shared_ptr<submission::RecordingStatus> recording;
  sl::ResourceLifecycle lifecycle = sl::ResourceLifecycle::eOnlyValidNow;
  uint64_t revision = 0;
  int64_t accepted_ns = 0;
  // A legacy viewport has no frame key. A replacement tag starts a new lifetime.
  output_framerate::OutputIdentity legacy_owner;
};

struct Frame {
  Key key;
  std::array<Tag, 2> tags;
  std::optional<Parameters> parameters;
  bool motion_parameters = false;
  bool depth_parameters = false;
  bool jitter_known = false;
  bool motion_compatible = true;
  output_framerate::OutputIdentity owner;
  std::optional<output_framerate::SourceIdentity> source;
  int64_t constants_ns = 0;
  uint64_t constants_revision = 0;
  std::array<bool, 2> native{};
  bool evaluated = false;
  bool ambiguous = false;
};

struct Receipt {
  Key key;
  Image motion;
  Image depth;
  uint64_t motion_revision = 0;
  std::optional<Parameters> parameters;
  bool motion_parameters = false;
  bool depth_parameters = false;
  bool jitter_known = false;
  bool motion_compatible = true;
  bool evaluated = false;
  std::shared_ptr<ID3D12Resource> depth_copy;

  // Keep the SDK image, state and identity for alias checks and receipts.
  // A reader-only surface is never a submitted producer snapshot.
  ID3D12Resource* BoundDepth() const {
    return depth.copy_on_read ? depth_copy.get() : depth.texture.Get();
  }

  // Only the fields actually selected from this receipt borrow SL states.
  // NGX copies, game FG tags and normalized outputs have their own states.
  bool BindStates(temporal_backend::client::GuideSubmission::NativeStates& states,
                  ID3D12Resource* selected_motion, ID3D12Resource* selected_depth) const {
    const bool raw_motion = selected_motion && selected_motion == motion.texture.Get() && !motion.snapshot;
    const bool raw_depth = selected_depth && selected_depth == BoundDepth() && !depth.snapshot;
    if (raw_motion) states.motion = motion.state;
    if (raw_depth && depth_copy) {
      states.depth = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      states.depth_copy = {.source = depth.texture.Get(), .state = depth.state,
                           .target = depth_copy, .record = native_fg_input::CopyGuideImage};
    } else if (raw_depth) {
      states.depth = depth.state;
    }
    return raw_motion || raw_depth;
  }
};

inline std::vector<Frame> frames;
inline std::array<std::vector<std::shared_ptr<Copy>>, 2> pools;
inline uint64_t serial = 0;

// The ordinary NR and temporal readers use the same per-axis pixel
// convention when a tag has no corresponding Streamline scale.
inline float PixelScale(float scale, uint32_t extent) noexcept {
  if (!std::isfinite(scale) || !scale || scale == sl::INVALID_FLOAT) return 1.f;
  const float pixels = scale * extent;
  return (std::isfinite(pixels) ? pixels : 1.f);
}

inline bool Wanted() {
  const auto engine = independent_fg_startup_engine.load(std::memory_order_acquire);
  return !vulkan_device_seen.load(std::memory_order_relaxed)
      && (NeedsPresentNrGroup() || EffectiveNativeDlaaEnabled() || video::UsesGuides()
          || (EffectiveIndependentFgEnabled() && !UsesVfgGenerator(engine) && !UsesFrayxelGenerator(engine)))
      && !InsideDirectCall() && output_framerate::HasRegisteredPresentOutputs();
}

inline Key CurrentKey(uint32_t viewport, std::optional<uint32_t> frame) {
  return {viewport, frame, configuration_generation.load(std::memory_order_relaxed)};
}

inline Frame* Find(Key key) {
  const auto it = std::ranges::find(frames, key, &Frame::key);
  return it != frames.end() ? &*it : nullptr;
}

inline Frame& Entry(Key key) {
  if (auto* existing = Find(key)) return *existing;
  std::erase_if(frames, [&](const Frame& entry) { return entry.key.configuration != key.configuration; });
  if (frames.size() == StreamlineViewportState::kFrames) frames.erase(frames.begin());
  return frames.emplace_back(Frame{.key = key});
}

inline void Retire(uint32_t viewport) {
  std::erase_if(frames, [&](const Frame& entry) { return entry.key.viewport == viewport; });
}

inline void Clear() {
  frames.clear();
  for (auto& pool : pools) {
    std::erase_if(pool, [](const auto& item) { return item.use_count() == 1 && item->Reusable(); });
  }
}

inline Tag Capture(size_t role, const sl::ResourceTag& tag, ID3D12GraphicsCommandList* list) {
  if (tag.structType != sl::ResourceTag::s_structType || tag.structVersion < sl::kStructVersion1
      || !tag.resource || tag.resource->type != sl::ResourceType::eTex2d
      || (tag.lifecycle != sl::ResourceLifecycle::eOnlyValidNow && tag.lifecycle != sl::ResourceLifecycle::eValidUntilEvaluate
          && tag.lifecycle != sl::ResourceLifecycle::eValidUntilPresent)) return {};
  const auto ref = ToStreamlineResourceRef(tag);
  auto* resource = ref.resource;
  if (!resource || ref.state == UINT_MAX) return {};
  renodx::utils::directx::NativeFromReShadeProxy(&resource);
  auto shape = resource->GetDesc();
  const auto format = native_fg_input::GuideCopyFormat(shape.Format, role == 1);
  if (shape.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || shape.DepthOrArraySize != 1
      || shape.MipLevels != 1 || shape.SampleDesc.Count != 1 || shape.Width > UINT32_MAX
      || format == DXGI_FORMAT_UNKNOWN || ref.extent.left >= shape.Width || ref.extent.top >= shape.Height
      || !ref.extent.width || !ref.extent.height || ref.extent.width > shape.Width - ref.extent.left
      || ref.extent.height > shape.Height - ref.extent.top) return {};
  Tag captured{.image = {.texture = resource, .state = static_cast<D3D12_RESOURCE_STATES>(ref.state),
      .identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(resource)),
      .x = ref.extent.left, .y = ref.extent.top, .width = ref.extent.width, .height = ref.extent.height},
      .lifecycle = tag.lifecycle};
  if (!captured.image.identity) return {};
  if (list && list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT && InstallNativeCmdReset(list)
      && InstallPresentSourceHooks(list)) {
    captured.recording = submission::ObserveRecording(list, nullptr, /*retain_native_receipt=*/true);
  }
  if (!captured.recording || captured.recording->commands_closed.load() || captured.recording->closed.load()
      || !PresentSourceUnpredicated(list)) {
    if (tag.lifecycle != sl::ResourceLifecycle::eValidUntilPresent) return {};
    if (role == 0 && (shape.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return {};
    // The lifetime permits a later copy on the consuming Direct list.
    // Readable typeless depths still use the original plane-zero SRV.
    captured.image.copy_on_read = role == 1 && temporal_backend::dx12::NativeDepthSrvFormat(shape) == DXGI_FORMAT_UNKNOWN;
    return captured;
  }
  Microsoft::WRL::ComPtr<ID3D12Device> device, source_device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || FAILED(resource->GetDevice(IID_PPV_ARGS(&source_device)))
      || !renodx::utils::directx::SameNativeObject(device.Get(), source_device.Get())) return {};
  shape.Format = format;
  auto snapshot = native_fg_input::AcquireFromPool(pools[role], device.Get(), shape, false);
  if (!snapshot || !native_fg_input::RecordCopy(*snapshot, resource, captured.image.state, list, captured.recording)) return {};
  captured.image.texture = snapshot->image;
  captured.image.snapshot = std::move(snapshot);
  captured.image.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  return captured;
}

struct TagWrite {
  Key key;
  uint64_t revision = 0;
  std::array<std::optional<Tag>, 2> fields;
};

struct TagSelection {
  std::array<const sl::ResourceTag*, 2> roles{};
  std::array<bool, 2> ambiguous{};

  void Observe(const sl::ResourceTag& tag) {
    if (tag.type != sl::kBufferTypeMotionVectors && tag.type != sl::kBufferTypeDepth) return;
    const size_t role = (tag.type == sl::kBufferTypeDepth ? 1u : 0u);
    const auto* previous = roles[role];
    if (previous && previous != &tag) {
      const auto first = ToStreamlineResourceRef(*previous);
      const auto second = ToStreamlineResourceRef(tag);
      ambiguous[role] |= first.resource != second.resource || first.state != second.state
          || first.extent.left != second.extent.left || first.extent.top != second.extent.top
          || first.extent.width != second.extent.width || first.extent.height != second.extent.height
          || previous->lifecycle != tag.lifecycle;
    }
    roles[role] = &tag;
  }
};

inline TagWrite SaveBeforeTag(uint32_t viewport, std::optional<uint32_t> frame, const TagSelection& tags,
                              sl::CommandBuffer* commands, bool local_evaluate = false) {
  if (!Wanted()) return {};
  const auto lease = fg::input::route.Current();
  if (lease && lease.source == fg::input::Source::DLSS_G && lease.context == viewport) return {};
  const auto& selected = tags.roles;
  if (!selected[0] && !selected[1]) return {};
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(commands));
  RuntimeLock lock(runtime_mutex);
  TagWrite write{.key = CurrentKey(viewport, frame), .revision = ++serial};
  auto& entry = Entry(write.key);
  for (size_t role = 0; role < selected.size(); ++role) {
    if (!selected[role] || entry.native[role] || (role == 0 && PreferEstimatedMotion())) continue;
    auto& previous = entry.tags[role];
    if (local_evaluate && list && !tags.ambiguous[role] && previous.image.snapshot && previous.lifecycle != sl::eOnlyValidNow
        && previous.recording && previous.recording == submission::ObserveRecording(list.Get())) {
      const auto next = ToStreamlineResourceRef(*selected[role]);
      const auto& image = previous.image;
      if (next.resource && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(next.resource)) == image.identity
          && next.extent.left == image.x && next.extent.top == image.y
          && next.extent.width == image.width && next.extent.height == image.height) continue;
    }
    if (local_evaluate) {
      // Evaluate's local tags never withdraw an independent accepted global tag on failure.
      previous.revision = write.revision;
    } else {
      previous = {.revision = write.revision};
    }
    write.fields[role] = (tags.ambiguous[role] ? Tag{} : Capture(role, *selected[role], list.Get()));
  }
  return write;
}

inline TagWrite SaveBeforeTag(uint32_t viewport, std::optional<uint32_t> frame, const sl::ResourceTag* tags, uint32_t count,
                              sl::CommandBuffer* commands) {
  if (!tags || !count || !Wanted()) return {};
  TagSelection selection;
  for (uint32_t index = 0; index < count; ++index) {
    selection.Observe(tags[index]);
  }
  return SaveBeforeTag(viewport, frame, selection, commands);
}

inline void FinishTag(TagWrite&& write, bool success) {
  if (!write.revision || !success) return;
  RuntimeLock lock(runtime_mutex);
  if (write.key != CurrentKey(write.key.viewport, write.key.frame)) return;
  auto* entry = Find(write.key);
  if (!entry) return;
  const auto owner = output_framerate::NativeViewportOutput(write.key.viewport);
  if (entry->owner && owner && entry->owner != owner) entry->ambiguous = true;
  if (owner) entry->owner = owner;
  const auto accepted = SteadyNowNs();
  for (size_t role = 0; role < write.fields.size(); ++role) {
    if (write.fields[role] && !entry->native[role] && entry->tags[role].revision == write.revision) {
      entry->tags[role] = std::move(*write.fields[role]);
      entry->tags[role].revision = write.revision;
      entry->tags[role].accepted_ns = accepted;
    }
  }
}

struct ConstantsWrite {
  Key key;
  uint64_t revision = 0;
};

inline ConstantsWrite BeginConstants(uint32_t viewport, uint32_t frame) {
  if (!Wanted()) return {};
  RuntimeLock lock(runtime_mutex);
  const auto key = CurrentKey(viewport, frame);
  auto& entry = Entry(key);
  entry.parameters.reset();
  entry.motion_parameters = entry.depth_parameters = entry.jitter_known = false;
  entry.motion_compatible = true;
  entry.constants_ns = 0;
  entry.constants_revision = ++serial;
  return {key, entry.constants_revision};
}

inline void FinishConstants(ConstantsWrite write, const sl::Constants& values, bool success) {
  if (!write.revision || !success || values.structType != sl::Constants::s_structType
      || values.structVersion < sl::kStructVersion1) return;
  const bool valid_motion = std::isfinite(values.mvecScale.x) && std::isfinite(values.mvecScale.y)
      && values.mvecScale.x && values.mvecScale.y
      && values.mvecScale.x != sl::INVALID_FLOAT && values.mvecScale.y != sl::INVALID_FLOAT;
  const bool valid_depth = values.depthInverted == sl::eTrue || values.depthInverted == sl::eFalse;
  const bool valid_jitter = std::isfinite(values.jitterOffset.x) && std::isfinite(values.jitterOffset.y)
      && std::abs(values.jitterOffset.x) <= .5f && std::abs(values.jitterOffset.y) <= .5f;
  RuntimeLock lock(runtime_mutex);
  if (write.key != CurrentKey(write.key.viewport, write.key.frame)) return;
  auto* entry = Find(write.key);
  if (entry && entry->constants_revision == write.revision) {
    entry->constants_ns = SteadyNowNs();
    entry->motion_parameters = valid_motion;
    entry->depth_parameters = valid_depth;
    entry->jitter_known = valid_jitter;
    entry->motion_compatible = values.motionVectors3D != sl::eTrue && values.cameraMotionIncluded != sl::eFalse;
    entry->parameters = Parameters{.scale_x = values.mvecScale.x, .scale_y = values.mvecScale.y,
        .jitter_x = values.jitterOffset.x, .jitter_y = values.jitterOffset.y,
        .inverted = values.depthInverted == sl::eTrue, .jittered = values.motionVectorsJittered == sl::eTrue,
        .reset = values.reset == sl::eTrue};
  }
}

inline void ObserveEvaluate(const StreamlineOutputContext& sdk, const std::shared_ptr<submission::RecordingStatus>& recording,
                            const std::array<bool, 2>& native, uint64_t configuration, bool success) {
  if (!success || !configuration || !sdk.viewport || sdk.sr_feature != sl::kFeatureDLSS) return;
  RuntimeLock lock(runtime_mutex);
  const auto key = CurrentKey(*sdk.viewport, sdk.frame);
  if (key.configuration != configuration) return;
  auto& entry = Entry(key);
  entry.ambiguous |= sdk.source_ambiguous || (entry.source && sdk.source && entry.source != sdk.source);
  if (entry.ambiguous) return;
  entry.evaluated = true;
  if (sdk.source) {
    entry.source = sdk.source;
  }
  for (size_t role = 0; role < entry.native.size(); ++role) {
    entry.native[role] |= native[role];
  }
  if (auto* legacy = Find(CurrentKey(*sdk.viewport, std::nullopt))) {
    for (size_t role = 0; role < entry.tags.size(); ++role) {
      auto& tag = legacy->tags[role];
      if (recording && tag.recording == recording && !entry.native[role] && !entry.tags[role].revision) {
        entry.tags[role] = std::exchange(tag, {});
      }
    }
  }
  for (size_t role = 0; role < entry.tags.size(); ++role) {
    if (entry.native[role]) entry.tags[role] = {};
  }
}

inline bool Submitted(const void* use, const submission::RecordingStatus* recording, ID3D12CommandQueue* queue) {
  if (!recording || !queue || !recording->commands_closed.load() || !recording->submitted.load()) return false;
  FenceRef queue_fence;
  {
    std::shared_lock lock(queue_completion_mutex);
    const auto found = queue_completions.find(queue);
    if (found == queue_completions.end()) return false;
    queue_fence = FenceRef(found->second.fence);
  }
  std::vector<std::pair<FenceRef, uint64_t>> tokens;
  const auto proof = submission::UseSubmissionTokens(use, &tokens, recording, true);
  if (queue_fence.empty() || queue_fence->GetCompletedValue() == UINT64_MAX) return false;
  if (proof == submission::UseSubmission::kRetiredOnce) {
    const std::lock_guard lock(submission::tracker_mutex);
    return recording->completed_fence.fence == queue_fence.fence && recording->completed_fence_value != 0;
  }
  return proof == submission::UseSubmission::kTokens && tokens.size() == 1
      && tokens.front().first.fence == queue_fence.fence && tokens.front().second != 0;
}

inline bool Ready(const Image& image, ID3D12CommandQueue* queue) {
  if (!image.texture || !queue) return false;
  Microsoft::WRL::ComPtr<ID3D12Device> device, owner;
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || FAILED(image.texture->GetDevice(IID_PPV_ARGS(&owner)))
      || !renodx::utils::directx::SameNativeObject(device.Get(), owner.Get())) return false;
  if (!image.snapshot) return true;
  const auto& copy = *image.snapshot;
  return Submitted(copy.image.Get(), copy.recording.get(), queue);
}

// The caller already proved this ordinary application turn and exact SDK
// frame. A lookup never assigns an output or joins by recency. Consume only
// the fields the established NR selector still needs and retain each Image
// through the consumer's receipt.
inline std::optional<Receipt> Read(uint32_t viewport, std::optional<uint32_t> frame, output_framerate::OutputIdentity owner,
                                   ID3D12CommandQueue* queue, bool want_motion = true, bool want_depth = true) {
  auto* entry = Find(CurrentKey(viewport, frame));
  if (!entry || !owner || entry->ambiguous || (entry->owner && entry->owner != owner)) return std::nullopt;
  const auto assigned = output_framerate::NativeViewportOutput(viewport);
  const auto active_view = output_framerate::NativeViewport(owner);
  if ((assigned && assigned != owner) || (active_view && *active_view != viewport)) return std::nullopt;
  const auto& motion = entry->tags[0].image;
  const auto& depth = entry->tags[1].image;
  Receipt receipt{.key = entry->key, .motion_revision = entry->tags[0].revision,
      .parameters = entry->parameters,
      .motion_parameters = entry->motion_parameters, .depth_parameters = entry->depth_parameters,
      .jitter_known = entry->jitter_known, .motion_compatible = entry->motion_compatible, .evaluated = entry->evaluated};
  if (want_motion && want_depth && motion.identity && motion.identity == depth.identity) return std::nullopt;
  const auto readable = [&](const Tag& tag) {
    return (!tag.legacy_owner || tag.legacy_owner == owner) && Ready(tag.image, queue);
  };
  if (want_motion && readable(entry->tags[0])) receipt.motion = motion;
  if (want_depth && readable(entry->tags[1])) receipt.depth = depth;
  if (!receipt.motion.texture && !receipt.depth.texture) return std::nullopt;
  return receipt;
}

inline bool SameTag(const Image& a, const Image& b) {
  return a.identity == b.identity && a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height
      && (a.snapshot && b.snapshot ? a.snapshot->recording == b.snapshot->recording
                                    : !a.snapshot && !b.snapshot && a.state == b.state);
}

// The first submitted read fixes the physical output for all readers of this tag.
// A read-only lookup must not reserve it for a consumer that may never submit.
inline void ConfirmRead(const Receipt& receipt, output_framerate::OutputIdentity route, uintptr_t buffer) {
  auto* frame = Find(receipt.key);
  if (!frame || frame->owner || frame->ambiguous) return;
  const auto owner = output_framerate::MatchPresentColorOwner(route, buffer);
  if (!owner) return;
  if (receipt.key.frame) frame->owner = owner;
  auto* legacy = receipt.key.frame ? Find(CurrentKey(receipt.key.viewport, std::nullopt)) : frame;
  if (!legacy) return;
  const auto confirm = [&](Tag& tag, const Image& image) {
    if (image.texture && !tag.legacy_owner && SameTag(tag.image, image)) tag.legacy_owner = owner;
  };
  confirm(legacy->tags[0], receipt.motion);
  confirm(legacy->tags[1], receipt.depth);
}

inline std::optional<Receipt> ReadApplication(output_framerate::OutputIdentity owner, ID3D12CommandQueue* queue,
                                              int64_t begin, int64_t end,
                                              const output_framerate::SourceIdentity* native_source = nullptr,
                                              bool want_motion = true, bool want_depth = true) {
  if (frames.empty() || !owner || !queue || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return std::nullopt;
  const auto physical = output_framerate::FindPresentColorOwnerForRoute(owner);
  if (!physical) return std::nullopt;
  const auto in_turn = [&](int64_t stamp) { return stamp > begin && stamp <= end; };
  const auto configuration = configuration_generation.load(std::memory_order_relaxed);
  std::optional<Receipt> result;
  for (const auto& entry : frames) {
    if (entry.key.configuration != configuration) continue;
    // Exclude roles already supplied by NGX before comparing views, tokens
    // or recordings. Their tags never participate in this read.
    const bool motion = want_motion && in_turn(entry.tags[0].accepted_ns);
    const bool depth = want_depth && in_turn(entry.tags[1].accepted_ns);
    if (!motion && !depth) continue;
    const auto bound = output_framerate::NativeViewportOutput(entry.key.viewport);
    if (bound && bound != physical && bound != owner) continue;
    if (entry.owner && entry.owner != physical && entry.owner != owner) continue;
    if (entry.ambiguous) {
      if ((motion && Ready(entry.tags[0].image, queue)) || (depth && Ready(entry.tags[1].image, queue))) return std::nullopt;
      continue;
    }
    auto receipt = Read(entry.key.viewport, entry.key.frame, physical, queue, motion, depth);
    if (!receipt) continue;
    // Ready checks the private copy's submission, or the borrowed
    // through-Present texture on this application's Direct queue.
    if (native_source && entry.source && *native_source != *entry.source) return std::nullopt;
    if (!in_turn(entry.constants_ns)) {
      receipt->parameters.reset();
      receipt->motion_parameters = receipt->depth_parameters = receipt->jitter_known = false;
      receipt->motion_compatible = true;
    }
    if (result) {
      // A legacy alias can mirror the framed call on the same recording.
      // Distinct frame tokens and different roles/views are separate inputs.
      if (result->key.viewport != receipt->key.viewport
          || (result->key.frame && receipt->key.frame)
          || !SameTag(result->motion, receipt->motion) || !SameTag(result->depth, receipt->depth)) return std::nullopt;
      if (result->key.frame) continue;
    }
    result = std::move(receipt);
  }
  return result;
}

inline std::shared_ptr<ID3D12Resource> ReserveDepthCopy(ID3D12Resource* source) {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(source->GetDevice(IID_PPV_ARGS(&device)))) return {};
  const auto shape = native_fg_input::GuideCopyShape(source->GetDesc(), true);
  try {
    const auto copy = native_fg_input::AcquireFromPool(pools[1], device.Get(), shape, false);
    if (copy) return {copy, copy->image.Get()};
  } catch (const std::bad_alloc&) {
    // The other selected field can still be consumed.
  }
  return {};
}

// NGX snapshots take precedence per field. A missing source marker is not
// a conflict, while ReadApplication rejects an explicitly different source.
inline std::optional<Receipt> ReadMissing(output_framerate::OutputIdentity owner, ID3D12CommandQueue* queue,
                                          int64_t begin, int64_t end, const output_framerate::SourceIdentity* source,
                                          bool have_motion, bool have_depth, bool force_flow) {
  if ((have_motion || force_flow) && have_depth) return std::nullopt;
  auto tags = ReadApplication(owner, queue, begin, end, source, !have_motion && !force_flow, !have_depth);
  if (!tags) return std::nullopt;
  if (!tags->motion_compatible) tags->motion = {};
  if (tags->depth.copy_on_read) {
    tags->depth_copy = ReserveDepthCopy(tags->depth.texture.Get());
    if (!tags->depth_copy) tags->depth = {};
  }
  if (!tags->motion.texture && !tags->depth.texture) return std::nullopt;
  return tags;
}

inline std::optional<Receipt> ReadApplicationTags(output_framerate::OutputIdentity owner, ID3D12CommandQueue* queue,
                                                  int64_t begin, int64_t end) {
  return ReadApplication(owner, queue, begin, end);
}

}  // namespace ordinary_sl_guides
