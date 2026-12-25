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
#include <include/reshade.hpp>

namespace renodx::addons::dlss5::hdr::external {

enum class Encoding : uint8_t { NONE, SDR, PQ, SCRGB };
enum class Effect : uint8_t { NONE, RENOFX, RENOFX_OUTPUT, PUMBO, LILIUM };
enum class Surface : uint8_t { OTHER, UNORM8, UNORM10, FLOAT16 };

constexpr Effect Identify(std::string_view file, std::string_view technique) {
  if (file == "RenoFXHDRToolkit.fx") {
    if (technique == "RenoFX") return Effect::RENOFX;
    if (technique == "RenoFXOutput") return Effect::RENOFX_OUTPUT;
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
    if (output >= 1 && output <= 4) return Encoding::SDR;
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
};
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
  if (!runtime || !attached_outputs.load(std::memory_order_relaxed)) return;
  const auto source = Target(runtime, commands, view);
  std::unique_lock lock(observations.mutex);
  observations.frames.erase(runtime);
  if (source.resource) observations.frames.emplace(runtime, Receipt{source, runtime->get_native(), commands});
}

inline void Technique(reshade::api::effect_runtime* runtime, reshade::api::effect_technique technique,
                      reshade::api::command_list* commands, reshade::api::resource_view view, reshade::api::resource_view) {
  if (!runtime || !technique.handle || !attached_outputs.load(std::memory_order_relaxed)) return;
  char file[260]{}, name[128]{};
  runtime->get_technique_effect_name(technique, file);
  runtime->get_technique_name(technique, name);
  const auto effect = Identify(file, name);
  if (effect == Effect::NONE) return;
  const auto source = Target(runtime, commands, view);
  if (!source.resource) return;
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
  bool split = false;
  if (effect == Effect::LILIUM) {
    char value[32]{};
    if (!runtime->get_preprocessor_definition_for_effect(file, "CSP_OVERRIDE", value)
        && !runtime->get_preprocessor_definition("CSP_OVERRIDE", value)) return;
    const std::string_view definition(value);
    const auto parsed = std::from_chars(definition.data(), definition.data() + definition.size(), output);
    if (parsed.ec != std::errc{} || parsed.ptr != definition.data() + definition.size()) return;
  } else {
    const auto transfer = uniform(effect == Effect::PUMBO ? "OUT_COLOR_SPACE" : "OUTPUT_TRANSFER");
    if (!transfer) return;
    output = *transfer;
    if (effect != Effect::PUMBO) {
      const auto variable = runtime->find_uniform_variable(file, "SEPARATE_SCENE_UI_SCALING");
      if (variable.handle) runtime->get_uniform_value_bool(variable, &split, 1);
      debug = uniform("PIPELINE_DEBUG_VIEW").value_or(0);
    }
  }
  const auto encoding = Resolve(effect, surface, output, split, debug);
  if (encoding == Encoding::NONE) return;
  std::unique_lock lock(observations.mutex);
  if (const auto it = observations.frames.find(runtime); it != observations.frames.end()
      && !it->second.complete && it->second.commands == commands && it->second.source == source) {
    it->second.encoding = encoding;
  }
}

inline void Finish(reshade::api::effect_runtime* runtime, reshade::api::command_list* commands,
                   reshade::api::resource_view view, reshade::api::resource_view) {
  if (!runtime || !attached_outputs.load(std::memory_order_relaxed)) return;
  const auto source = Target(runtime, commands, view);
  std::unique_lock lock(observations.mutex);
  if (const auto it = observations.frames.find(runtime); it != observations.frames.end()) {
    if (!source.resource || it->second.source != source || it->second.commands != commands) observations.frames.erase(it);
    else it->second.complete = true;
  }
}

inline void Forget(reshade::api::effect_runtime* runtime) {
  std::unique_lock lock(observations.mutex);
  observations.frames.erase(runtime);
}

inline void FinishPresent(reshade::api::command_queue*, reshade::api::swapchain* swapchain) {
  if (!swapchain || !attached_outputs.load(std::memory_order_relaxed)) return;
  const auto native = swapchain->get_native();
  const auto window = swapchain->get_hwnd();
  std::unique_lock lock(observations.mutex);
  std::erase_if(observations.frames, [&](const auto& entry) {
    return entry.second.swapchain == native && entry.second.source.window == window;
  });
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
