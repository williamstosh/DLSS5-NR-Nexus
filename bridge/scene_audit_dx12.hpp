/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>

#include <embed/scene_audit_decode.h>
#include <embed/scene_audit_luma.h>
#include <embed/scene_audit_motion.h>

#include "../temporal/scene_motion_profile.hpp"
#include "../temporal_backend_api.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "capture.hpp"

namespace renodx::addons::dlss5::bridge {

struct AuditView12 {
  ID3D12Resource* resource = nullptr;
  uint64_t key = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  UINT width = 0, height = 0;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  bool reversed = false;
  UINT x = 0, y = 0;

  bool Readable() const noexcept {
    if (!resource || format == DXGI_FORMAT_UNKNOWN) return false;
    const auto desc = resource->GetDesc();
    return ::scene_feed::live_policy::ContainsRegion(desc.Width, desc.Height, x, y, width, height);
  }
};

struct MotionAlternates12 {
  AuditView12 motion, depth, other_depth;
  const temporal_backend::SceneMotionDx12* camera = nullptr;
  scene_feed::MotionEncoding encoding;
  std::optional<::scene_feed::live_policy::JitterOffset> phase;
};

// MFG Unlocker live.cpp and live_compose.cpp, Copyright (c) 2026 Michael
// Robles (MIT). Adapt its audit constants, readback and watch to the one
// Carrier queue. The existing shader entries call upstream LumaCS/AuditCS.
template <UINT Slots>
class MotionAuditRing12 {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  using Resource = ComPtr<ID3D12Resource>;
  using Verdict = ::scene_feed::live_policy::AuditState;
  static constexpr UINT HYPOTHESES = ::scene_feed::live_policy::kMaxHypotheses;
  static constexpr UINT FIRST_COST = 8, MAX_POINTS = 65536;
  static constexpr UINT WORDS = 2 * (FIRST_COST + HYPOTHESES + 4);
  static constexpr UINT TABLE = 9;  // t0..t4, u0..u3
  enum Pass : UINT { LUMA, COMPARE, DECODE, PASSES };

  // b0 in compose.hlsl. No game camera, depth or raster phase is inferred.
  struct Constants {
    std::array<UINT, 4> sizes, sources, modes, grid, flips;
    std::array<float, 4> decode;
    float blank[4];
    UINT unused_fill[4];
    float fill_tuning[4];
    UINT flow[4];
    float game_camera[3][4];
    UINT origins[4];
    std::array<UINT, 4> picture_rect;
    std::array<float, 4> picture_scale;
    float jitter_uv[4];  // Aliases the unused lens row, like the DX11 decoder.
    UINT turn[4], truth[4];
    std::array<float, 4> hypothesis[HYPOTHESES];
    std::array<UINT, 4> flags[HYPOTHESES];
  };
  static_assert(offsetof(Constants, hypothesis) == 304 && sizeof(Constants) == 304 + 32 * HYPOTHESES);

  static constexpr UINT CB_BYTES = (sizeof(Constants) + 255u) & ~255u;
  struct Slot {
    ComPtr<ID3D12DescriptorHeap> descriptors;
    Resource constants, readback, decoded;
    uint64_t submitted = 0, ticket = 0;
    scene_feed::ComparedFields fields;
    UINT first_hypothesis = 0, cost_count = 0, mover_reading = UINT32_MAX;

    UINT ReadWords() const noexcept {
      return fields.Alternative() || mover_reading != UINT32_MAX ? WORDS : FIRST_COST + cost_count;
    }
  };
  // live.cpp collects Orientation by the producing depth key. Keep the
  // runner-up's own votes when it is promoted on the next real picture.
  struct RowOrder {
    uint64_t key = 0, last = 0;
    ::scene_feed::live_policy::Orientation edges;
    ::scene_feed::live_policy::FlipDecision decision;
  };
  std::array<RowOrder, 2 * Slots> rows_{};

  RowOrder& TrackRows(uint64_t key, uint64_t sequence) noexcept {
    auto* oldest = &rows_.front();
    for (auto& rows : rows_) {
      if (rows.key == key) {
        rows.last = sequence;
        return rows;
      }
      if (rows.last < oldest->last) oldest = &rows;
    }
    *oldest = {.key = key, .last = sequence};
    return *oldest;
  }

  void AddEdges(uint64_t key, const ::scene_feed::live_policy::AuditPair& pair) noexcept {
    namespace policy = ::scene_feed::live_policy;
    for (auto& rows : rows_) {
      if (rows.key != key) continue;
      const auto verdict = rows.edges.Add(pair.orient);
      if (rows.decision.source != policy::FlipSource::eVelocity) {
        rows.decision = policy::DecideFlip(policy::Flip::eAuto, false, false, verdict, rows.decision);
      }
      break;
    }
  }

  scene_feed::MotionAudits<> candidates_;
  scene_feed::ReadingLayout reading_layout_;
  uint64_t selected_motion_ = 0, selected_depth_ = 0;
  UINT width_ = 0, height_ = 0;
  uint64_t sequence_ = 0, history_ = 0, turn_ = 0;
  ComPtr<ID3D12RootSignature> signature_;
  std::array<ComPtr<ID3D12PipelineState>, PASSES> pipelines_;
  Resource luma_, previous_, sums_, coverage_;
  std::array<Slot, Slots> slots_;

  DXGI_FORMAT color_view_ = DXGI_FORMAT_UNKNOWN;
  std::array<UINT, 4> viewport_{};
  bool same_origin_ = true;

  static bool Buffer(ID3D12Device* device, Resource& resource, UINT bytes, D3D12_HEAP_TYPE type) noexcept {
    if (resource) return true;
    const D3D12_HEAP_PROPERTIES heap{.Type = type};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags = type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE};
    const auto state = type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
        : type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COMMON;
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource)));
  }

  static bool Target(ID3D12Device* device, Resource& resource, UINT width, UINT height, DXGI_FORMAT format) noexcept {
    if (resource) return true;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
        .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                       nullptr, IID_PPV_ARGS(&resource)));
  }

  bool Prepare(ID3D12Device* device, Slot& slot, bool decode, bool measure) noexcept {
    if (!signature_) {
      const D3D12_DESCRIPTOR_RANGE ranges[]{
          {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 5},
          {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 4, .OffsetInDescriptorsFromTableStart = 5}};
      const D3D12_ROOT_PARAMETER parameters[]{
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, .Descriptor = {0, 0}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {2, ranges}}};
      const D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
          .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
          .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .MaxAnisotropy = 1, .ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER};
      const D3D12_ROOT_SIGNATURE_DESC desc{.NumParameters = 2, .pParameters = parameters,
          .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
      ComPtr<ID3DBlob> blob;
      if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
          || FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature_))))
        return false;
    }
    const auto pipeline = [&](Pass pass, const auto& code) {
      if (pipelines_[pass]) return true;
      const D3D12_COMPUTE_PIPELINE_STATE_DESC desc{.pRootSignature = signature_.Get(), .CS = {code.data(), code.size()}};
      return SUCCEEDED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipelines_[pass])));
    };
    if (!slot.descriptors) {
      const D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
          .NumDescriptors = TABLE * (PASSES + 1), .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&slot.descriptors)))) return false;
    }
    return (!measure || (pipeline(LUMA, __scene_audit_luma) && pipeline(COMPARE, __scene_audit_motion)
            && Target(device, luma_, width_ / 2, height_ / 2, DXGI_FORMAT_R8_UNORM)
            && Target(device, previous_, width_ / 2, height_ / 2, DXGI_FORMAT_R8_UNORM)
            && Buffer(device, slot.readback, WORDS * 4, D3D12_HEAP_TYPE_READBACK)))
        && Buffer(device, sums_, WORDS * 4, D3D12_HEAP_TYPE_DEFAULT)
        && Buffer(device, slot.constants, 2 * CB_BYTES, D3D12_HEAP_TYPE_UPLOAD)
        && (!decode || (pipeline(DECODE, __scene_audit_decode)
            && Target(device, coverage_, width_, height_, DXGI_FORMAT_R8_UINT)
            && Target(device, slot.decoded, width_, height_, DXGI_FORMAT_R16G16_FLOAT)));
  }

  bool Collect(uint64_t completed) noexcept {
    bool received = false;
    for (;;) {
      Slot* oldest = nullptr;
      for (auto& slot : slots_) {
        if (slot.fields.frame && (!oldest || slot.submitted < oldest->submitted)) oldest = &slot;
      }
      if (!oldest || oldest->submitted > completed) return received;
      const D3D12_RANGE range{0, oldest->ReadWords() * sizeof(UINT)};
      const UINT costs = std::exchange(oldest->cost_count, 0u);
      const auto fields = std::exchange(oldest->fields, {});
      auto* owner = candidates_.Find(oldest->ticket);
      void* data = nullptr;
      if (FAILED(oldest->readback->Map(0, &range, &data))) continue;
      const auto* words = static_cast<const UINT*>(data);
      ::scene_feed::live_policy::AuditPair pair{};
      pair.samples = words[0];
      pair.noData = words[1];
      pair.still = words[2];
      for (UINT i = 0; i < costs; ++i) {
        pair.warped[oldest->first_hypothesis + i] = words[FIRST_COST + i];
      }
      pair.compared = owner && costs && pair.samples <= MAX_POINTS && pair.noData <= MAX_POINTS - pair.samples;
      scene_feed::ReadMoverCosts(pair, oldest->mover_reading, words);
      if (fields.depth) {
        scene_feed::ComparedFields::Edges(pair, words);
        AddEdges(fields.depth, pair);
        if (fields.other_depth) {
          ::scene_feed::live_policy::AuditPair second{};
          scene_feed::ComparedFields::Edges(second, words + WORDS / 2);
          AddEdges(fields.other_depth, second);
        }
      }
      if (pair.compared) {
        candidates_.Add(*owner, pair, fields.frame, scene_feed::CameraMotionPixels(oldest->mover_reading, words));
      }
      if (fields.Alternative()) candidates_.Compare(owner, pair, fields, words + WORDS / 2);
      received = true;
      const D3D12_RANGE none{};
      oldest->readback->Unmap(0, &none);
    }
  }

  static void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* image,
                         D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {image, 0, before, after}};
    commands->ResourceBarrier(1, &barrier);
  }

  void Dispatch(ID3D12Device* device, ID3D12GraphicsCommandList* commands, Slot& slot,
                ID3D12Resource* color, ID3D12Resource* velocity, Pass pass, UINT x, UINT y,
                const AuditView12* depth = nullptr, const AuditView12* other = nullptr) noexcept {
    const auto increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = slot.descriptors->GetCPUDescriptorHandleForHeapStart();
    auto gpu = slot.descriptors->GetGPUDescriptorHandleForHeapStart();
    const UINT table = other ? PASSES : pass;
    cpu.ptr += table * TABLE * increment;
    gpu.ptr += table * TABLE * increment;
    const auto read = [&](ID3D12Resource* resource, DXGI_FORMAT format) {
      const D3D12_SHADER_RESOURCE_VIEW_DESC desc{.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
      device->CreateShaderResourceView(resource, &desc, cpu);
      cpu.ptr += increment;
    };
    const auto write = [&](ID3D12Resource* resource, DXGI_FORMAT format) {
      const D3D12_UNORDERED_ACCESS_VIEW_DESC desc{.Format = format, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
      device->CreateUnorderedAccessView(resource, nullptr, &desc, cpu);
      cpu.ptr += increment;
    };
    read(depth ? depth->resource : nullptr, depth ? depth->format : DXGI_FORMAT_R32_FLOAT);
    const auto view = other ? other->format : candidates_.Current().image.format;
    read(pass != LUMA ? velocity : nullptr, velocity ? view : DXGI_FORMAT_R16G16_FLOAT);
    read(pass == LUMA ? color : nullptr, pass != LUMA ? DXGI_FORMAT_R8G8B8A8_UNORM
        : color_view_ == DXGI_FORMAT_UNKNOWN ? color->GetDesc().Format : color_view_);
    read(pass == COMPARE ? luma_.Get() : nullptr, DXGI_FORMAT_R8_UNORM);
    read(pass == COMPARE ? previous_.Get() : nullptr, DXGI_FORMAT_R8_UNORM);
    write(nullptr, DXGI_FORMAT_R32_FLOAT);
    write(pass == DECODE ? slot.decoded.Get() : nullptr, DXGI_FORMAT_R16G16_FLOAT);
    if (pass == DECODE) write(coverage_.Get(), DXGI_FORMAT_R8_UINT);
    else write(pass == LUMA ? luma_.Get() : nullptr, DXGI_FORMAT_R8_UNORM);
    const D3D12_UNORDERED_ACCESS_VIEW_DESC sums{.Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D12_UAV_DIMENSION_BUFFER, .Buffer = {.FirstElement = other ? WORDS / 2 : 0u,
        .NumElements = other ? scene_feed::MOVER_OFFSET : WORDS, .Flags = D3D12_BUFFER_UAV_FLAG_RAW}};
    device->CreateUnorderedAccessView(sums_.Get(), nullptr, &sums, cpu);
    commands->SetComputeRootDescriptorTable(1, gpu);
    commands->SetPipelineState(pipelines_[pass].Get());
    commands->Dispatch(x, y, 1);
  }

 public:
  // One instance per source queue and output. Invalidate logical history immediately;
  // allocations and descriptor tables live through the output's queue drain.
  void Discontinuity() noexcept {
    if (!sequence_) return;
    const auto suggestion = candidates_.suggestion;
    candidates_ = {};
    candidates_.suggestion = suggestion;
    sequence_ = history_ = turn_ = 0;
    selected_motion_ = selected_depth_ = 0;
    rows_ = {};
    for (auto& slot : slots_) {
      slot.cost_count = 0;
      slot.fields = {};
    }
  }

  // Poll the producing queue's completed value. No allocation or new
  // source observation is needed when the second field goes out of use.
  bool HasPending() const noexcept {
    return std::ranges::any_of(slots_, [](const Slot& slot) { return slot.fields.frame != 0; });
  }
  bool CollectPending(uint64_t completed) noexcept { return Collect(completed); }
  bool TakeFeedback(bridge::MotionFeedback& result, uint64_t* direct_motion = nullptr) noexcept {
    return candidates_.TakeFeedback(result, sequence_, direct_motion);
  }
  bool TakeRejection(uint64_t& key, uint64_t& sequence) noexcept { return candidates_.TakeRejection(key, sequence); }
  bool TakeSelection(uint64_t& motion, uint64_t& depth) noexcept { return candidates_.TakeSelection(motion, depth); }
  bool NeedsAlternate(uint64_t sequence) const noexcept {
    return candidates_.NeedsAlternate(sequence_ ? turn_ + (sequence > sequence_) : sequence);
  }
  bool NeedsDepthAlternate(uint64_t sequence) const noexcept {
    return candidates_.NeedsDepthAlternate(sequence_ ? turn_ + (sequence > sequence_) : sequence);
  }
  uint64_t SelectedMotion() const noexcept { return selected_motion_; }
#if defined(NR_NEXUS_DEV_CONTROL)
  scene_feed::database::RuleUse Decoder() const noexcept {
    return candidates_.Current().learned.Decoder();
  }
#endif
  uint64_t SelectedDepth() const noexcept { return selected_depth_; }
  ::scene_feed::live_policy::FlipDecision DepthRows(uint64_t key) const noexcept {
    if (key) {
      for (const auto& rows : rows_) {
        if (rows.key == key) return rows.decision;
      }
    }
    return {};
  }

  void SetReadingLayout(scene_feed::ReadingLayout layout) noexcept {
    if (reading_layout_.route != layout.route || reading_layout_.pass != layout.pass || reading_layout_.local_pass != layout.local_pass
        || reading_layout_.upside_down != layout.upside_down) Discontinuity();
    reading_layout_ = layout;
  }

  // Native scene views may be typed views of a larger, typeless allocation.
  void SetSourceView(DXGI_FORMAT color, UINT x, UINT y, UINT width, UINT height, bool same_origin = true) noexcept {
    const std::array view{x, y, width, height};
    if (color_view_ != color || viewport_ != view || same_origin_ != same_origin) Discontinuity();
    color_view_ = color;
    viewport_ = view;
    same_origin_ = same_origin;
  }

  Verdict State() const noexcept { return candidates_.Current().audit.State(); }
  uint32_t Pairs() const noexcept { return candidates_.Current().audit.Pairs(); }
  bool ByMovers() const noexcept { return candidates_.Current().audit.ByMovers(); }
  uint32_t WatchWindows() const noexcept { return candidates_.Current().audit.Windows(); }
  double BestRatio() const noexcept { return candidates_.Current().audit.BestRatio(); }
  UINT PendingCosts(UINT slot) const noexcept { return slot < Slots ? slots_[slot].cost_count : 0u; }

  // Carrier imports use COMMON. On the game queue preserve the application's
  // read masks and use the actual typed view of a typeless velocity target.
  ID3D12Resource* Record(ID3D12Device* device, ID3D12GraphicsCommandList* commands,
                         ID3D12Resource* color, ID3D12Resource* candidate, uint64_t candidate_key,
                         uint64_t sequence, uint64_t reference, uint32_t slot, uint64_t completed,
                         uint64_t next_signal, uint32_t width, uint32_t height,
                         D3D12_RESOURCE_STATES color_state = D3D12_RESOURCE_STATE_COMMON,
                         D3D12_RESOURCE_STATES velocity_state = D3D12_RESOURCE_STATE_COMMON,
                         DXGI_FORMAT velocity_view = DXGI_FORMAT_UNKNOWN,
                         ::scene_feed::engine_motion::Family family = ::scene_feed::engine_motion::Family::eNone,
                         temporal_backend::SparseMotionDx12* sparse = nullptr,
                         const MotionAlternates12* alternatives = nullptr) noexcept {
    namespace policy = ::scene_feed::live_policy;
    selected_motion_ = selected_depth_ = 0;
    if (sparse) *sparse = {};
    const auto abandon = [&]() -> ID3D12Resource* {
      Discontinuity();
      return nullptr;
    };
    if (!device || !commands || !sequence || !width || !height
        || slot >= Slots || next_signal <= completed || slots_[slot].submitted > completed) return abandon();
    const MotionAlternates12 empty;
    const auto& inputs = alternatives ? *alternatives : empty;
    // A motion-only shader can supply a complete decode. No luma exists
    // in that pass to support a search or resolve a second depth target.
    if (!color && !inputs.encoding.Direct()) return abandon();
    const auto velocity = candidate ? candidate->GetDesc() : D3D12_RESOURCE_DESC{};
    const auto image = color ? color->GetDesc() : velocity;
    if (velocity_view == DXGI_FORMAT_UNKNOWN) velocity_view = velocity.Format;
    // RenoDX ReadsAsColor also accepts known RGBA16F motion. Keep the
    // four-channel SRV, but learn the same signed XY readings as RG16F.
    // VelocityRank still excludes ordinary FP16 scene colour from discovery.
    const auto reading_format = scene_feed::MotionReadingFormat(velocity_view);
    if (image.Width < 2 || image.Height < 2) return abandon();
    const bool motion = candidate && candidate_key && width <= image.Width && height <= image.Height
        && width <= velocity.Width && height <= velocity.Height && policy::VelocityRank(reading_format);
    const auto& depth = inputs.depth;
    const auto& second = inputs.other_depth;
    const auto& runner = inputs.motion;
    // The last depth comparison in a discovery burst can complete on a
    // frame with no second candidate and no velocity.
    if (sequence <= sequence_) Discontinuity();
    Collect(completed);
    const bool have_depth = depth.Readable();
    if (have_depth && color) selected_depth_ = depth.key;
    const bool compare_depth = selected_depth_ && second.key && second.key != selected_depth_ && second.Readable()
        && second.resource != depth.resource && second.resource != color && second.resource != candidate;
    if (!motion) {
      if (!selected_depth_) return nullptr;
      candidate = nullptr;
      candidate_key = 0;
      velocity_view = DXGI_FORMAT_UNKNOWN;
    }
    if (!width_) {
      width_ = static_cast<UINT>(image.Width);
      height_ = image.Height;
    }
    if (image.Width != width_ || image.Height != height_) return abandon();
    const scene_feed::MotionProfile profile{.family = family, .valid = motion, .encoding = inputs.encoding};
    // The producer names the previous real picture. Its identifiers can
    // skip Presents. Count linked pictures for the watch and promotion
    // windows, but keep the original tags for luma and feedback.
    const bool adjacent = reference && reference == sequence_;
    turn_ = adjacent ? turn_ + 1 : sequence;
    auto& trial = candidates_.Select(turn_, candidate_key, 0, width, height, velocity_view, reading_format,
                                     reading_layout_, profile);
    sequence_ = sequence;
    auto& audit = trial.audit;
    const bool ready = motion && !trial.learned.Direct() && (State() != Verdict::eRejected || audit.Rest());
    const bool decode = motion && adjacent && State() == Verdict::eProven
                        && (!inputs.encoding.CurrentJitter() || inputs.phase);
    const auto probe = candidates_.Probe(turn_);
    bool orient = compare_depth;
    if (selected_depth_) {
      auto& rows = TrackRows(selected_depth_, sequence);
      if (compare_depth) TrackRows(second.key, sequence);
      const bool known = motion && audit.FlipKnown();
      rows.decision = policy::DecideFlip(policy::Flip::eAuto, known, known && trial.readings[audit.Best()].flipped,
                                        rows.edges.Verdict(), rows.decision);
      // live.cpp measures both turns on the same picture until settled.
      // A depth-only sample needs neither velocity nor a second target.
      orient |= (!known && rows.edges.Verdict() == policy::Orient::eUnknown) || probe.watch;
    }
    const bool learning = motion && trial.Learning();
    const bool measure = color && (orient || learning || (probe.seed && (ready || probe.rotating)) || (ready && probe.watch));
    const bool compare = color && ready && adjacent && history_ == reference && (learning || probe.watch);
    history_ = 0;
    if (!measure && !decode) return nullptr;
    auto& entry = slots_[slot];
    if (!Prepare(device, entry, decode, measure)) return abandon();

    Constants cb{}, other{};
    cb.truth[2] = inputs.encoding.ShaderFlags();
    scene_feed::ComparedFields fields;
    if (compare || orient) fields = {.frame = sequence, .turn = turn_};
    const UINT half_width = width_ / 2, half_height = height_ / 2;
    cb.sizes = {width, height};
    if (same_origin_) {
      cb.origins[2] = viewport_[0];
      cb.origins[3] = viewport_[1];
    }
    cb.sources = {width, height, half_width, half_height};
    if (measure) {
      cb.picture_rect = viewport_[2] ? viewport_ : std::array<UINT, 4>{0, 0, width_, height_};
      cb.picture_scale = {1.f / width_, 1.f / height_};
      cb.fill_tuning[0] = std::max(.25f, static_cast<float>(std::max(width_, height_)) / 3840.f);
      UINT stride = policy::kAuditStride;
      while (uint64_t{half_width / stride} * (half_height / stride) > MAX_POINTS) ++stride;
      cb.grid = {half_width / stride, half_height / stride, stride};
      if (uint64_t{cb.grid[0]} * cb.grid[1] < (orient ? policy::kMinOrientEdges : policy::kMinAuditSamples)) return abandon();
      // Audit::Neutral compares every reading for hints and declarations.
      // Compact only a plain watch with no earlier pair pending relearning.
      if (compare) {
        const bool watch = !learning && !audit.ByMovers() && !audit.Hinted() && !audit.Held()
            && !trial.readings[0].declared
            && std::ranges::none_of(slots_, [&](const Slot& item) {
                 return item.cost_count && item.ticket == trial.ticket;
               });
        entry.first_hypothesis = (watch ? audit.Best() : 0u);
        cb.modes[3] = (watch ? 1u : trial.count);
      }
      for (UINT i = 0; i < cb.modes[3]; ++i) {
        const auto reading = policy::DecodeOf(trial.readings[entry.first_hypothesis + i], width, height);
        cb.hypothesis[i] = {reading.biasX, reading.biasY, reading.scaleX * half_width / width,
                            reading.scaleY * half_height / height};
        cb.flags[i] = {reading.marker, reading.flipped, reading.curve};
        cb.grid[3] |= reading.marker;
      }
    }
    // live.cpp supplies Audit::Measured. The slot retains the original
    // hypothesis even when a watch compares only one compacted cost.
    const auto measured = audit.Measured();
    entry.mover_reading = UINT32_MAX;
    if (compare && inputs.camera && have_depth && measured >= entry.first_hypothesis
        && measured - entry.first_hypothesis < cb.modes[3]) {
      float rows[11];
      std::memcpy(rows, inputs.camera->camera, sizeof(rows));
      if (DepthRows(depth.key).flipped) policy::TurnCameraRows(rows);
      if (depth.reversed || policy::MirrorCameraDepth(rows, rows, true)) {
        std::memcpy(cb.game_camera, rows, sizeof(rows));
        cb.blank[3] = 1.f;
        cb.truth[1] = measured - entry.first_hypothesis + 1;
        entry.mover_reading = measured;
      }
    }
    const bool read_depth = orient || cb.truth[1];
    // A TAA pass can provide its unjittered, raw-Z projection beside
    // sparse object velocity. Fill just its unwritten texels in this
    // same dispatch. Other routes carry their own sparse plane onward.
    const bool fill = decode && inputs.encoding.ObjectVelocity() && inputs.camera && have_depth;
    if (fill) {
      std::memcpy(cb.game_camera, inputs.camera->camera, sizeof(inputs.camera->camera));
      cb.modes[0] = 4;
    }
    if (read_depth || fill) {
      cb.flips[0] = DepthRows(depth.key).flipped;
      cb.flips[3] = depth.reversed;
      cb.sizes[2] = depth.width;
      cb.sizes[3] = depth.height;
      cb.origins[0] = depth.x;
      cb.origins[1] = depth.y;
    }
    if (orient) {
      fields.depth = depth.key;
      cb.flips[2] = 1;
    }
    if (compare_depth) {
      fields.other_depth = second.key;
      other.flips[2] = 1;
      other.flips[3] = second.reversed;
      other.sizes[2] = second.width;
      other.sizes[3] = second.height;
      other.origins[0] = second.x;
      other.origins[1] = second.y;
    }
    if (compare && runner.key && runner.key != candidate_key && runner.Readable() && runner.resource != candidate
        && runner.resource != color && runner.resource != depth.resource && runner.resource != second.resource) {
      other.sources = {1, 1, half_width, half_height};
      fields.Motion(other, profile, runner.key, runner.format, runner.width, runner.height, runner.x, runner.y);
    }
    if (fields.Alternative()) {
      other.sizes[0] = width;
      other.sizes[1] = height;
      other.sources[2] = half_width;
      other.sources[3] = half_height;
      other.grid = {cb.grid[0], cb.grid[1], cb.grid[2], other.grid[3]};
      other.fill_tuning[0] = cb.fill_tuning[0];
    }
    policy::Decode reading{};
    if (decode) {
      reading = policy::DecodeOf(trial.readings[audit.Best()], width, height);
      cb.modes[1] = 1;
      cb.modes[2] = reading.marker | (reading.curve << 1);
      cb.flips[1] = reading.flipped;
      cb.decode = {reading.biasX, reading.biasY, reading.scaleX / width, reading.scaleY / height};
      if (inputs.encoding.CurrentJitter()) {
        const auto correction = inputs.encoding.Cancellation(inputs.phase->x, inputs.phase->y, width, height);
        cb.jitter_uv[0] = correction[0];
        cb.jitter_uv[1] = correction[1];
        cb.truth[2] |= 2u;
      }
    }
    void* data = nullptr;
    const D3D12_RANGE no_reads{};
    if (FAILED(entry.constants->Map(0, &no_reads, &data))) return abandon();
    std::memcpy(data, &cb, sizeof(cb));
    if (fields.Alternative()) std::memcpy(static_cast<std::byte*>(data) + CB_BYTES, &other, sizeof(other));
    entry.constants->Unmap(0, nullptr);

    entry.fields = fields;
    entry.cost_count = cb.modes[3];
    ID3D12DescriptorHeap* heaps[]{entry.descriptors.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(signature_.Get());
    commands->SetComputeRootConstantBufferView(0, entry.constants->GetGPUVirtualAddress());
    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    const D3D12_RESOURCE_BARRIER order{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {sums_.Get()}};
    const bool change_motion = (decode || compare) && !(velocity_state & read);
    if (change_motion) Transition(commands, candidate, velocity_state, read);
    Transition(commands, sums_.Get(), common, write);
    if (decode) {
      if (fill && !(depth.state & read)) {
        Transition(commands, depth.resource, depth.state, read);
      }
      Transition(commands, entry.decoded.Get(), common, write);
      Transition(commands, coverage_.Get(), common, write);
      Dispatch(device, commands, entry, color, candidate, DECODE, (width + 7) / 8, (height + 7) / 8,
               (fill ? &depth : nullptr));
      Transition(commands, coverage_.Get(), write, common);
      Transition(commands, entry.decoded.Get(), write, common);
      if (fill && !(depth.state & read)) {
        Transition(commands, depth.resource, read, depth.state);
      }
      // The decoder also writes a coverage counter. LumaCS clears it
      // before measuring the next pair. Only AuditCS costs reach the CPU.
      if (measure) commands->ResourceBarrier(1, &order);
    }
    if (measure) {
      if (!(color_state & read)) Transition(commands, color, color_state, read);
      Transition(commands, luma_.Get(), common, write);
      Dispatch(device, commands, entry, color, candidate, LUMA, (half_width + 7) / 8, (half_height + 7) / 8);
      if (!(color_state & read)) Transition(commands, color, read, color_state);
      if (fields.frame) {
        const auto input = [&](const AuditView12& view, bool restore) {
          if (!(view.state & read)) Transition(commands, view.resource, restore ? read : view.state, restore ? view.state : read);
        };
        commands->ResourceBarrier(1, &order);
        Transition(commands, luma_.Get(), write, read);
        Transition(commands, previous_.Get(), common, read);
        if (read_depth) input(depth, false);
        Dispatch(device, commands, entry, color, candidate, COMPARE, (cb.grid[0] + 7) / 8, (cb.grid[1] + 7) / 8,
                 read_depth ? &depth : nullptr);
        if (read_depth) input(depth, true);
        if (fields.Alternative()) {
          // live_compose.cpp: one luma pair and two non-overlapping
          // halves of the sums UAV. Only one queue readback is submitted.
          commands->ResourceBarrier(1, &order);
          if (compare_depth) input(second, false);
          if (fields.count) input(runner, false);
          commands->SetComputeRootConstantBufferView(0, entry.constants->GetGPUVirtualAddress() + CB_BYTES);
          Dispatch(device, commands, entry, color, fields.count ? runner.resource : nullptr, COMPARE,
                   (cb.grid[0] + 7) / 8, (cb.grid[1] + 7) / 8, compare_depth ? &second : nullptr, &runner);
          if (fields.count) input(runner, true);
          if (compare_depth) input(second, true);
        }
        Transition(commands, previous_.Get(), read, common);
        Transition(commands, sums_.Get(), write, D3D12_RESOURCE_STATE_COPY_SOURCE);
        commands->CopyBufferRegion(entry.readback.Get(), 0, sums_.Get(), 0, entry.ReadWords() * sizeof(UINT));
      }
      Transition(commands, luma_.Get(), fields.frame ? read : write, common);
      std::swap(luma_, previous_);
      history_ = sequence;
    }
    Transition(commands, sums_.Get(), fields.frame ? D3D12_RESOURCE_STATE_COPY_SOURCE : write, common);
    if (change_motion) Transition(commands, candidate, read, velocity_state);
    entry.ticket = trial.ticket;
    if (decode) selected_motion_ = candidate_key;
    entry.submitted = next_signal;
    if (sparse && decode && (trial.learned.Direct() || reading.marker || audit.ByMovers() || audit.NoDataShare() > 0)) {
      using Empty = temporal_backend::SparseMotionDx12::Empty;
      *sparse = {candidate, velocity_view, width, height, reading.biasX, reading.biasY, reading.scaleX, reading.scaleY,
                 reading.curve, reading.flipped, reading.marker ? Empty::X_ZERO : Empty::XY_ZERO};
    }
    return decode ? entry.decoded.Get() : nullptr;
  }
};

using MotionAudit12 = MotionAuditRing12<SLOT_COUNT>;

}  // namespace renodx::addons::dlss5::bridge
