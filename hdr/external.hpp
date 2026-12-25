/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <charconv>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <include/reshade.hpp>

#include "config.hpp"

namespace renodx::addons::dlss5::hdr::external {

enum class Encoding : uint8_t { NONE, SDR, PQ, SCRGB, LINEAR_SDR, GAMMA22, BT1886, UNCONFIRMED };
enum class Effect : uint8_t { NONE, RENOFX, RENOFX_OUTPUT, PUMBO, LILIUM, SANDWICH_BEFORE, SANDWICH_AFTER };
enum class Surface : uint8_t { OTHER, UNORM8, UNORM10, FLOAT16 };

constexpr Effect Identify(std::string_view file, std::string_view technique) {
  if (file == "RenoFXHDRToolkit.fx") {
    if (technique == "RenoFX") return Effect::RENOFX;
    if (technique == "RenoFXOutput") return Effect::RENOFX_OUTPUT;
  }
  if (file == "RenoFXHDRtoSDRCompatibilitySandwich.fx") {
    if (technique == "RenoFXHDRtoSDR") return Effect::SANDWICH_BEFORE;
    if (technique == "RenoFXSDRtoHDR") return Effect::SANDWICH_AFTER;
  }
  if (file == "AdvancedAutoHDR.fx" && technique == "AdvancedAutoHDR") return Effect::PUMBO;
  if ((file == "lilium__inverse_tone_mapping.fx" && technique == "lilium__inverse_tone_mapping")
      || (file == "lilium__map_sdr_into_hdr.fx" && technique == "lilium__map_SDR_into_HDR")) return Effect::LILIUM;
  return Effect::NONE;
}

constexpr Encoding Resolve(Effect effect, Surface surface, unsigned output, bool split = false, unsigned debug = 0) {
  // RenoFX 0d2c6668: the main technique must output directly, or the
  // explicit final technique must execute with split scene/UI enabled.
  // Its SDR variant has no OUTPUT_TRANSFER uniform.
  if (effect == Effect::RENOFX || effect == Effect::RENOFX_OUTPUT) {
    if ((effect == Effect::RENOFX) == split || debug != 0) return Encoding::NONE;
    if (output == 1) return Encoding::LINEAR_SDR;
    if (output == 2) return Encoding::SDR;
    if (output == 3) return Encoding::GAMMA22;
    if (output == 4) return Encoding::BT1886;
    if (output == 5 && surface != Surface::OTHER) return Encoding::PQ;
    if (output == 6 && surface == Surface::FLOAT16) return Encoding::SCRGB;
  }
  // Pumbo AdvancedAutoHDR: 1 = scRGB, 2 = PQ. Auto and force-input
  // depend on the input selection and are not explicit output declarations.
  if (effect == Effect::PUMBO) {
    if (output == 1 && surface == Surface::FLOAT16) return Encoding::SCRGB;
    if (output == 2 && surface != Surface::OTHER) return Encoding::PQ;
  }
  // Lilium's fallback technique is an empty UI notice when the compile-time
  // override and buffer bit depth do not select the real HDR shader.
  if (effect == Effect::LILIUM) {
    if (output == 2 && surface == Surface::FLOAT16) return Encoding::SCRGB;
    if (output == 3 && surface == Surface::UNORM10) return Encoding::PQ;
  }
  return Encoding::NONE;
}

struct Source {
  void* window = nullptr;
  uint64_t resource = 0;
  bool operator==(const Source&) const = default;
};
struct Receipt {
  Source source;
  uint64_t swapchain = 0;
  reshade::api::command_list* commands = nullptr;
  Encoding encoding = Encoding::NONE;
  bool complete = false;
  bool sandwich_open = false;
  Encoding before_sandwich = Encoding::NONE;
  Encoding sandwich_transfer = Encoding::NONE;
};

constexpr bool IsSdr(Encoding encoding) {
  return encoding == Encoding::SDR || encoding == Encoding::LINEAR_SDR
      || encoding == Encoding::GAMMA22 || encoding == Encoding::BT1886;
}

// The bridge is a temporary transfer, not a new HDR or SDR producer.
constexpr void Apply(Receipt* frame, Effect effect, Encoding encoding) {
  if (effect == Effect::SANDWICH_BEFORE) {
    frame->before_sandwich = frame->sandwich_open ? Encoding::UNCONFIRMED : frame->encoding;
    frame->sandwich_open = true;
    frame->sandwich_transfer = encoding;
    frame->encoding = Encoding::UNCONFIRMED;
  } else if (effect == Effect::SANDWICH_AFTER) {
    // The restore reconstructs the original signal only after its own matching
    // Before ran. It cannot prove that the original signal was enhanced.
    frame->encoding = frame->sandwich_open && encoding != Encoding::NONE
        && encoding == frame->sandwich_transfer && frame->before_sandwich == encoding
        ? encoding : Encoding::UNCONFIRMED;
    frame->sandwich_open = false;
  } else if (effect == Effect::NONE) {
    // An unknown later producer can invalidate a confirmed SDR final
    // transfer. It is not by itself evidence of any HDR conversion.
    if (IsSdr(frame->encoding)) frame->encoding = Encoding::UNCONFIRMED;
  } else if (!frame->sandwich_open) {
    frame->encoding = encoding == Encoding::NONE ? Encoding::UNCONFIRMED : encoding;
  }
}
struct Observations {
  std::shared_mutex mutex;
  std::unordered_map<reshade::api::effect_runtime*, Receipt> frames;
};
inline Observations observations;
inline thread_local Source vulkan_source;
inline std::atomic_uint32_t attached_outputs{0};

inline Source Target(reshade::api::effect_runtime* runtime, reshade::api::command_list* commands,
                     reshade::api::resource_view view) {
  if (!runtime || !commands || !view.handle || commands->get_device() != runtime->get_device()) return {};
  const auto resource = runtime->get_device()->get_resource_from_view(view);
  if (!resource.handle || resource != runtime->get_current_back_buffer()) return {};
  return {runtime->get_hwnd(), resource.handle};
}

inline void Begin(reshade::api::effect_runtime* runtime, reshade::api::command_list* commands,
                  reshade::api::resource_view view, reshade::api::resource_view) {
  if (!runtime || (!hdr::Requested() && !attached_outputs.load(std::memory_order_relaxed))) return;
  const auto source = Target(runtime, commands, view);
  std::unique_lock lock(observations.mutex);
  observations.frames.erase(runtime);
  if (source.resource) observations.frames.emplace(runtime, Receipt{source, runtime->get_native(), commands});
}

inline void Technique(reshade::api::effect_runtime* runtime, reshade::api::effect_technique technique,
                      reshade::api::command_list* commands, reshade::api::resource_view view, reshade::api::resource_view) {
  if (!runtime || !technique.handle || (!hdr::Requested() && !attached_outputs.load(std::memory_order_relaxed))) return;
  char file[260]{}, name[128]{};
  runtime->get_technique_effect_name(technique, file);
  runtime->get_technique_name(technique, name);
  const auto effect = Identify(file, name);
  const auto source = Target(runtime, commands, view);
  if (!source.resource) return;
  if (effect == Effect::NONE) {
    // An original normalized application may still have its own SDR
    // contract. This additional final-transfer check is for FP16 carriers.
    if (runtime->get_device()->get_resource_view_desc(view).format != reshade::api::format::r16g16b16a16_float) return;
    std::unique_lock lock(observations.mutex);
    if (const auto it = observations.frames.find(runtime); it != observations.frames.end()
        && !it->second.complete && it->second.commands == commands && it->second.source == source) {
      Apply(&it->second, effect, Encoding::NONE);
    }
    return;
  }
  using reshade::api::format;
  const auto fmt = runtime->get_device()->get_resource_view_desc(view).format;
  const auto surface = (fmt == format::r16g16b16a16_float ? Surface::FLOAT16
      : fmt == format::r10g10b10a2_unorm || fmt == format::b10g10r10a2_unorm ? Surface::UNORM10
      : fmt == format::r8g8b8a8_unorm || fmt == format::b8g8r8a8_unorm ? Surface::UNORM8 : Surface::OTHER);
  const auto uniform = [&](const char* key) -> std::optional<uint32_t> {
    const auto variable = runtime->find_uniform_variable(file, key);
    if (!variable.handle) return std::nullopt;
    uint32_t value = 0;
    runtime->get_uniform_value_uint(variable, &value, 1);
    return value;
  };
  unsigned output = 0, debug = 0;
  const bool sandwich = effect == Effect::SANDWICH_BEFORE || effect == Effect::SANDWICH_AFTER;
  bool split = false;
  if (sandwich) {
    output = uniform("INPUT_TRANSFER").value_or(0);
    // The sandwich Auto path explicitly falls back to its actual target format.
    if (output == 0) output = surface == Surface::FLOAT16 ? 2u : 1u;
  } else if (effect == Effect::LILIUM) {
    char value[32]{};
    if (!runtime->get_preprocessor_definition_for_effect(file, "CSP_OVERRIDE", value)
        && !runtime->get_preprocessor_definition("CSP_OVERRIDE", value)) return;
    const std::string_view definition(value);
    const auto parsed = std::from_chars(definition.data(), definition.data() + definition.size(), output);
    if (parsed.ec != std::errc{} || parsed.ptr != definition.data() + definition.size()) return;
  } else {
    const auto transfer = uniform(effect == Effect::PUMBO ? "OUT_COLOR_SPACE" : "OUTPUT_TRANSFER");
    if (!transfer && effect == Effect::PUMBO) return;
    if (transfer) {
      output = *transfer;
    } else {
      // Official SDR menu compiles OUTPUT_TRANSFER to sRGB. An absent
      // uniform alone is not a contract: require the explicit menu override.
      char menu[16]{};
      if ((!runtime->get_preprocessor_definition_for_effect(file, "RENOFX_MENU_MODE", menu)
          && !runtime->get_preprocessor_definition("RENOFX_MENU_MODE", menu)) || std::string_view(menu) != "1") return;
      output = 2;
    }
    if (effect != Effect::PUMBO) {
      const auto variable = runtime->find_uniform_variable(file, "SEPARATE_SCENE_UI_SCALING");
      if (variable.handle) runtime->get_uniform_value_bool(variable, &split, 1);
      debug = uniform("PIPELINE_DEBUG_VIEW").value_or(0);
    }
  }
  const auto encoding = sandwich
      ? (output == 1 ? Encoding::PQ : output == 2 ? Encoding::SCRGB : Encoding::NONE)
      : Resolve(effect, surface, output, split, debug);
  if (!sandwich && encoding == Encoding::NONE && effect != Effect::RENOFX && effect != Effect::RENOFX_OUTPUT) return;
  std::unique_lock lock(observations.mutex);
  if (const auto it = observations.frames.find(runtime); it != observations.frames.end()
      && !it->second.complete && it->second.commands == commands && it->second.source == source) {
    Apply(&it->second, effect, encoding);
  }
}

inline void Finish(reshade::api::effect_runtime* runtime, reshade::api::command_list* commands,
                   reshade::api::resource_view view, reshade::api::resource_view) {
  if (!runtime || (!hdr::Requested() && !attached_outputs.load(std::memory_order_relaxed))) return;
  const auto source = Target(runtime, commands, view);
  std::unique_lock lock(observations.mutex);
  if (const auto it = observations.frames.find(runtime); it != observations.frames.end()) {
    if (!source.resource || it->second.source != source || it->second.commands != commands) observations.frames.erase(it);
    else it->second.complete = true;
  }
}

constexpr bool NextPresentOrdinal(uint32_t before, uint32_t after) {
  return after == before + 1u;
}

inline bool CompletedSdr(reshade::api::effect_runtime* runtime, Source source, reshade::api::command_list* commands) {
  std::shared_lock lock(observations.mutex);
  const auto it = observations.frames.find(runtime);
  return it != observations.frames.end() && it->second.complete && it->second.source == source
      && it->second.commands == commands && IsSdr(it->second.encoding);
}

inline void Forget(reshade::api::effect_runtime* runtime) {
  std::unique_lock lock(observations.mutex);
  observations.frames.erase(runtime);
}

inline void FinishPresent(reshade::api::command_queue*, reshade::api::swapchain* swapchain) {
  if (!swapchain || (!hdr::Requested() && !attached_outputs.load(std::memory_order_relaxed))) return;
  const auto native = swapchain->get_native();
  const auto window = swapchain->get_hwnd();
  std::vector<uint64_t> buffers;
  const auto count = swapchain->get_back_buffer_count();
  buffers.reserve(count);
  for (uint32_t i = 0; i < count; ++i) buffers.push_back(swapchain->get_back_buffer(i).handle);
  Encoding encoding = Encoding::NONE;
  {
    std::unique_lock lock(observations.mutex);
    std::erase_if(observations.frames, [&](const auto& entry) {
      const auto& receipt = entry.second;
      if (receipt.source.window != window) return false;
      const bool owns_buffer = std::find(buffers.begin(), buffers.end(), receipt.source.resource) != buffers.end();
      if (receipt.swapchain != native && !owns_buffer) return false;
      if (receipt.complete && owns_buffer) {
        encoding = receipt.encoding;
      }
      return true;
    });
  }
  if (!hdr::Requested()) return;
  // The unwrapped chain provides the physical format, not the contents.
  // Only a completed effect on this exact chain upgrades that observation.
  auto& status = hdr::published;
  std::unique_lock lock(status.mutex);
  if (status.owner || status.unwrapped_source != reinterpret_cast<uintptr_t>(swapchain)) return;
  if (encoding == Encoding::NONE) {
    // The end of a new frame with no completed effect retires the previous
    // effect observation, even when the physical swapchain is unchanged.
    if (status.latest.state != hdr::State::EXTERNAL) return;
    const bool scrgb = status.latest.output == static_cast<uint32_t>(hdr::Encoding::SCRGB);
    status.latest.state = scrgb ? hdr::State::PRESERVED : hdr::State::NATIVE;
    status.latest.reason = scrgb ? "native_game_color_unconfirmed" : "native_game_hdr_input";
    return;
  }
  if ((encoding == Encoding::PQ && status.latest.output == static_cast<uint32_t>(hdr::Encoding::HDR10))
      || (encoding == Encoding::SCRGB && status.latest.output == static_cast<uint32_t>(hdr::Encoding::SCRGB))) {
    status.latest.state = hdr::State::EXTERNAL;
    status.latest.input_encoding = status.latest.output;
    status.latest.input_sdr_transfer = 0;
    status.latest.reason = "external_hdr_effect";
  } else if (IsSdr(encoding) || encoding == Encoding::UNCONFIRMED) {
    status.latest.state = hdr::State::PRESERVED;
    status.latest.input_encoding = IsSdr(encoding) ? static_cast<uint32_t>(hdr::Encoding::SDR) : 0u;
    status.latest.input_sdr_transfer = encoding == Encoding::SDR ? 1u : encoding == Encoding::LINEAR_SDR ? 2u
        : encoding == Encoding::GAMMA22 ? 3u : encoding == Encoding::BT1886 ? 4u : 0u;
    status.latest.reason = IsSdr(encoding) ? "sdr_effect_unattached" : "hdr_source_color_unconfirmed";
  } else {
    status.latest.state = hdr::State::PRESERVED;
    status.latest.input_encoding = static_cast<uint32_t>(encoding == Encoding::PQ ? hdr::Encoding::HDR10 : hdr::Encoding::SCRGB);
    status.latest.input_sdr_transfer = 0;
    status.latest.reason = "external_hdr_transport_unconfirmed";
  }
}

inline Encoding Peek(Source source) {
  if (!source.resource) return Encoding::NONE;
  std::shared_lock lock(observations.mutex);
  Encoding result = Encoding::NONE;
  for (const auto& entry : observations.frames) {
    const auto& receipt = entry.second;
    if (receipt.source == source && receipt.complete) result = receipt.encoding;
  }
  return result;
}

// The original full-B fallback still owns the actual receipt. Do not
// consume it when the current source is a verified same-domain copy.
template<class Defer>
inline Encoding ConsumeUnless(Source source, Defer&& defer, bool* deferred) {
  *deferred = false;
  std::unique_lock lock(observations.mutex);
  Encoding result = Encoding::NONE;
  if (source.resource) {
    for (const auto& entry : observations.frames) {
      const auto& receipt = entry.second;
      if (receipt.source == source && receipt.complete) result = receipt.encoding;
    }
  }
  if (defer(result)) {
    *deferred = true;
  } else if (source.resource) {
    std::erase_if(observations.frames, [&](const auto& entry) { return entry.second.source == source; });
  }
  return result;
}

inline Encoding Consume(Source source) {
  if (!source.resource) return Encoding::NONE;
  std::unique_lock lock(observations.mutex);
  Encoding result = Encoding::NONE;
  for (auto it = observations.frames.begin(); it != observations.frames.end();) {
    if (it->second.source == source) {
      if (it->second.complete) result = it->second.encoding;
      it = observations.frames.erase(it);
    } else {
      ++it;
    }
  }
  return result;
}

}  // namespace renodx::addons::dlss5::hdr::external
