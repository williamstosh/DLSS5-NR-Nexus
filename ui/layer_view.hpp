/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <include/reshade_api.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <unordered_map>

#include <embed/layer_view.h>
#include <embed/vk_layer_view.h>

namespace renodx::addons::dlss5::ui::layer_view {

enum class Mode : uint32_t { OFF, DEPTH, MOTION, VECTOR_CHECK, ALL };
enum class Encoding : uint32_t { SDR, SCRGB, HDR10 };

struct Plane {
  reshade::api::resource_view view{};
  uint32_t x = 0, y = 0, width = 0, height = 0;
  bool flip_y = false;

  explicit operator bool() const noexcept { return view.handle != 0 && width != 0 && height != 0; }
};

struct Inputs {
  Mode mode = Mode::OFF;
  Plane depth, motion, current, previous;
  // The actual reader's motion is current -> previous; the signed scale
  // converts one stored component to image UV, independently of grid size.
  float motion_to_uv_x = 0.f, motion_to_uv_y = 0.f;
  bool depth_direction_known = false, depth_near_one = true;
  // True only for the same consumer's matching real base/reference pair.
  bool history = false;
  Encoding picture_encoding = Encoding::SDR, output_encoding = Encoding::SDR;
  float opacity = 1.f;
  // Private diagnostic UAV, distinct from every source. The owner may
  // subsequently present its SRV; it must not participate in model inputs.
  reshade::api::resource_view target{};
  uint32_t width = 0, height = 0;
};

enum : uint32_t {
  HAS_DEPTH = 1u, REVERSED_KNOWN = 2u, REVERSED = 4u, HAS_MOTION = 8u,
  HISTORY = 16u, HAS_PICTURE = 32u, FLIP_DEPTH = 64u, FLIP_MOTION = 128u,
  FLIP_NOW = 256u, FLIP_PREVIOUS = 512u,
};

struct Constants {
  float width = 0.f, height = 0.f;
  uint32_t mode = 0, flags = 0;
  std::array<float, 4> depth_rect{}, motion_rect{}, now_rect{}, previous_rect{};
  float motion_to_uv_x = 0.f, motion_to_uv_y = 0.f, opacity = 1.f;
  uint32_t encoding = 0;
  uint32_t picture_encoding = 0;
  float unused[3]{};
};
static_assert(sizeof(Constants) == 28u * sizeof(uint32_t));

inline Constants MakeConstants(const Inputs& in) noexcept {
  const auto rect = [](const Plane& p) {
    return std::array<float, 4>{static_cast<float>(p.x), static_cast<float>(p.y),
                                static_cast<float>(p.width), static_cast<float>(p.height)};
  };
  const bool motion_available = in.motion && std::isfinite(in.motion_to_uv_x)
      && std::isfinite(in.motion_to_uv_y) && in.motion_to_uv_x != 0.f && in.motion_to_uv_y != 0.f;
  const bool wants_check = in.mode == Mode::ALL || in.mode == Mode::VECTOR_CHECK;
  const bool depth_available = in.depth && (in.mode == Mode::ALL || in.mode == Mode::DEPTH);
  const bool wants_motion = motion_available && (wants_check || in.mode == Mode::MOTION);
  uint32_t flags = 0;
  if (depth_available) {
    flags |= HAS_DEPTH;
    if (in.depth.flip_y) flags |= FLIP_DEPTH;
    if (in.depth_direction_known) {
      flags |= REVERSED_KNOWN;
      if (in.depth_near_one) flags |= REVERSED;
    }
  }
  if (wants_motion) {
    flags |= HAS_MOTION;
    if (in.motion.flip_y) flags |= FLIP_MOTION;
  }
  if (wants_check && in.current) {
    flags |= HAS_PICTURE;
    if (in.current.flip_y) flags |= FLIP_NOW;
    if (wants_motion && in.previous && in.history) {
      flags |= HISTORY;
      if (in.previous.flip_y) flags |= FLIP_PREVIOUS;
    }
  }
  return {.width = static_cast<float>(in.width), .height = static_cast<float>(in.height),
          .mode = static_cast<uint32_t>(in.mode), .flags = flags,
          .depth_rect = rect(in.depth), .motion_rect = rect(in.motion),
          .now_rect = rect(in.current), .previous_rect = rect(in.previous),
          .motion_to_uv_x = in.motion_to_uv_x, .motion_to_uv_y = in.motion_to_uv_y,
          .opacity = std::isfinite(in.opacity) ? std::clamp(in.opacity, 0.f, 1.f) : 1.f,
          .encoding = static_cast<uint32_t>(in.output_encoding),
          .picture_encoding = static_cast<uint32_t>(in.picture_encoding)};
}

// One instance belongs to a presentation/recording owner and one device.
// Mirrors MFG Unlocker's layer_view.h descriptor blocks: 'completed_slot'
// is the caller's existing recording slot (that slot's last GPU read has
// completed). No second queue, CPU wait, game capture or state guesses.
// Record requires an owner-controlled compute-capable list, supplied SRVs
// in shader-resource state, and a private target already in UAV state.
// Input transitions, retention through the submitted fence, state restoration
// and final overlay presentation belong to that same owner.
class Renderer {
 public:
  Renderer() = default;
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;

  bool Record(reshade::api::command_list* commands, const Inputs& in, uint32_t completed_slot) {
    namespace api = reshade::api;
    if (in.mode == Mode::OFF || commands == nullptr || in.target.handle == 0 || !in.width || !in.height) return false;
    auto* device = commands->get_device();
    if (device == nullptr || (device_ && device_ != device)) return false;
    const auto constants = MakeConstants(in);
    std::array views{
        (constants.flags & HAS_DEPTH) ? in.depth.view : api::resource_view{},
        (constants.flags & HAS_MOTION) ? in.motion.view : api::resource_view{},
        (constants.flags & HAS_PICTURE) ? in.current.view : api::resource_view{},
        (constants.flags & HISTORY) ? in.previous.view : api::resource_view{}};
    // Never sample a UAV that the current draw writes through a different view.
    const auto target_resource = device->get_resource_from_view(in.target);
    if (!target_resource.handle) return false;
    for (const auto view : views) {
      if (view.handle && device->get_resource_from_view(view) == target_resource) return false;
    }
    if (!Prepare(device)) return false;
    for (auto& view : views) {
      if (!view.handle) view = missing_view_;
    }
    auto& slot = slots_[completed_slot];
    const uint32_t table_count = vulkan_ ? 1u : 3u;
    for (uint32_t i = 0; i < table_count; ++i) {
      if (slot[i].handle) continue;
      if (!device_->allocate_descriptor_tables(1, layout_, i, &slot[i])) return false;
    }
    const auto sampled = api::descriptor_type::texture_shader_resource_view;
    const auto storage = api::descriptor_type::texture_unordered_access_view;
    const api::descriptor_table_update updates[]{
        {slot[0], 0, 0, 4, sampled, views.data()},
        {vulkan_ ? slot[0] : slot[1], vulkan_ ? 4u : 0u, 0, 1, api::descriptor_type::sampler, &sampler_},
        {vulkan_ ? slot[0] : slot[2], vulkan_ ? 5u : 0u, 0, 1, storage, &in.target}};
    device_->update_descriptor_tables(3, updates);
    commands->bind_pipeline(api::pipeline_stage::all_compute, program_);
    commands->bind_descriptor_tables(api::shader_stage::all_compute, layout_, 0, table_count, slot.data());
    commands->push_constants(api::shader_stage::all_compute, layout_, table_count, 0,
                             sizeof(Constants) / sizeof(uint32_t), &constants);
    commands->dispatch((in.width + 7u) / 8u, (in.height + 7u) / 8u, 1);
    return true;
  }

  // Called only once the owning queue's outstanding diagnostic reads retire.
  // OFF does not create a GPU resource, update a table or record a command.
  void Release(reshade::api::device* device) noexcept {
    if (!device_ || device != device_) return;
    for (const auto& [index, tables] : slots_) {
      for (const auto table : tables) if (table.handle) device_->free_descriptor_tables(1, &table);
    }
    slots_.clear();
    if (program_.handle) device_->destroy_pipeline(program_);
    if (layout_.handle) device_->destroy_pipeline_layout(layout_);
    if (sampler_.handle) device_->destroy_sampler(sampler_);
    if (missing_view_.handle) device_->destroy_resource_view(missing_view_);
    if (missing_resource_.handle) device_->destroy_resource(missing_resource_);
    program_ = {};
    layout_ = {};
    sampler_ = {};
    missing_view_ = {};
    missing_resource_ = {};
    device_ = nullptr;
  }

 private:
  bool Prepare(reshade::api::device* device) {
    namespace api = reshade::api;
    if (program_.handle) return true;
    device_ = device;
    const auto backend = device_->get_api();
    vulkan_ = (backend == api::device_api::vulkan);
    const auto failure = [&] {
      Release(device);
      return false;
    };
    // The same HLSL producer is compiled to DXBC and SPIR-V. Old APIs that
    // reach the D3D12 Carrier use its actual consumer device. These program
    // formats directly cover the three compute-capable Nexus host APIs.
    if (!vulkan_ && backend != api::device_api::d3d11 && backend != api::device_api::d3d12) return failure();
    const auto stage = api::shader_stage::all_compute;
    const api::descriptor_range ranges[]{
        {0, 0, 0, 4, stage, 1, api::descriptor_type::texture_shader_resource_view},
        {vulkan_ ? 4u : 0u, 0, 0, 1, stage, 1, api::descriptor_type::sampler},
        {vulkan_ ? 5u : 0u, 0, 0, 1, stage, 1, api::descriptor_type::texture_unordered_access_view}};
    const api::constant_range constants{
        0, 0, 0, backend == api::device_api::d3d11 ? 1u : static_cast<uint32_t>(sizeof(Constants) / sizeof(uint32_t)), stage};
    const api::pipeline_layout_param vk_params[]{{3, ranges}, {constants}};
    const api::pipeline_layout_param dx_params[]{{1, &ranges[0]}, {1, &ranges[1]}, {1, &ranges[2]}, {constants}};
    if (!device_->create_pipeline_layout(vulkan_ ? 2u : 4u, vulkan_ ? vk_params : dx_params, &layout_)) return failure();

    api::sampler_desc sampler_desc{};
    sampler_desc.filter = api::filter_mode::min_mag_mip_linear;
    sampler_desc.address_u = sampler_desc.address_v = sampler_desc.address_w = api::texture_address_mode::clamp;
    if (!device_->create_sampler(sampler_desc, &sampler_)) return failure();

    // Missing fields are explicitly marked in Constants. A valid dummy
    // descriptor is nevertheless needed on Vulkan without null-descriptor feature.
    uint32_t pixel = 0;
    const api::subresource_data black{&pixel, sizeof(pixel), sizeof(pixel)};
    constexpr auto format = api::format::r8g8b8a8_unorm;
    const api::resource_desc desc{1, 1, 1, 1, format, 1, api::memory_heap::gpu_only,
                                  api::resource_usage::shader_resource};
    if (!device_->create_resource(desc, &black, api::resource_usage::shader_resource, &missing_resource_)
        || !device_->create_resource_view(missing_resource_, api::resource_usage::shader_resource,
                                           api::resource_view_desc(format), &missing_view_)) return failure();

    api::shader_desc shader = (vulkan_
        ? api::shader_desc{__vk_layer_view.data(), __vk_layer_view.size(), "main"}
        : api::shader_desc{__layer_view.data(), __layer_view.size(), "main"});
    const auto sub = api::pipeline_subobject{api::pipeline_subobject_type::compute_shader, 1, &shader};
    if (!device_->create_pipeline(layout_, 1, &sub, &program_)) return failure();
    return true;
  }

  reshade::api::device* device_ = nullptr;
  bool vulkan_ = false;
  reshade::api::pipeline_layout layout_{};
  reshade::api::pipeline program_{};
  reshade::api::sampler sampler_{};
  reshade::api::resource missing_resource_{};
  reshade::api::resource_view missing_view_{};
  std::unordered_map<uint32_t, std::array<reshade::api::descriptor_table, 3>> slots_;
};
} // namespace renodx::addons::dlss5::ui::layer_view
