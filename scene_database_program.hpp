/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <charconv>
#include <memory>
#include <string>
#include <vector>

#include "scene_database_catalog.hpp"
#include "temporal/scene_program.hpp"

namespace renodx::addons::dlss5::scene_feed::database::program {

inline Bindings* Register(Index& index, Api api, uint64_t layout, const catalog::Json& match) {
  const auto stage = match.value("stage", "");
  if (stage == "vs" && (api == Api::DX9 || api == Api::DX9EX) && match.contains("ctab")) {
    return &index.Named(api);
  }
  if (stage != "cs" && stage != "ps" && stage != "vs") return nullptr;
  if (match.contains("shader_markers")) {
    const auto& names = match.at("shader_markers");
    if (!names.is_array() || names.empty()) return nullptr;
    std::vector<std::string> terms;
    for (const auto& name : names) {
      if (!name.is_string() || name.get_ref<const std::string&>().empty()) return nullptr;
      terms.push_back(name.get<std::string>());
    }
    return &index.Add(api, stage == "cs", Hash::MARKERS, layout, std::move(terms), stage == "vs");
  }
  if (!match.contains("shader")) return nullptr;
  const auto& signature = match.at("shader");
  const auto algorithm = signature.value("algorithm", "");
  const auto hash = signature.value("hash", "");
  Hash kind;
  if (algorithm == "crc32") kind = Hash::CRC32;
  else if (algorithm == "fnv1a32") kind = Hash::FNV32;
  else if (algorithm == "dxbc-digest64-le") kind = Hash::DIGEST64;
  else if (algorithm == "fnv1a64-short") kind = Hash::SHORT64;
  else return nullptr;
  uint64_t fingerprint = 0;
  const auto* end = hash.data() + hash.size();
  const auto parsed = std::from_chars(hash.data(), end, fingerprint, 16);
  if (!fingerprint || parsed.ec != std::errc{} || parsed.ptr != end) return nullptr;
  return &index.Add(api, stage == "cs", kind, fingerprint, {}, stage == "vs");
}

// Resolve the same local/shared evidence as the layout readers, once on the
// database worker. Shaders are selected by actual code, including on titles
// absent from the game list. Carrier consumes the source's delivered fields.
inline std::shared_ptr<Index> Compile(const catalog::Json& data, const catalog::Catalog& book, Route route) {
  auto index = std::make_shared<Index>();
  if (data.empty() || route == Route::CARRIER) return index;
  for (const auto& rule : data.at("rules")) {
    if (!rule.contains("match")) continue;
    const auto& match = rule.at("match");
    if (!match.contains("scope") || match.at("scope") != "shader") continue;
    if (!rule.at("game_id").is_null() && rule.at("game_id") != book.game_id) continue;
    if (!rule.at("game_build").is_null() && rule.at("game_build") != book.game_build) continue;
    const auto add = [&](bool alias) {
      Bindings* program = nullptr;
      for (const auto& row : rule.at("fields")) {
        auto locator = catalog::ReadKey(rule, row);
        if (alias) locator.api = Api::DX12;
        if (route != Route::PROCESS) locator.route = route;
        const auto found = book.entries.find(locator);
        if (found == book.entries.end() || !locator.method.starts_with("shader.")) continue;
        const auto& selected = found->second.selection.result;
        if (!selected.Known()) continue;
        if (!program) {
          try {
            program = Register(*index, locator.api, locator.layout, match);
            if (!program) break;
            program->layout = locator.layout;
            program->pass = match.value("pass", "");
          } catch (const catalog::Json::exception&) {
            break;  // Unsupported metadata concerns only this descriptor.
          }
        }
        auto& binding = program->Get(locator.field);
        const auto& recipe = selected.recipe;
        if (selected.score < binding.score) continue;
        if (binding.Known() && selected.score == binding.score) {
          if (binding.method != locator.method || binding.value != recipe.value || binding.words != recipe.words
              || binding.count != recipe.count || (binding.format && locator.format && binding.format != locator.format)) {
            binding.state = State::LEARNING;
          } else if (!locator.format) {
            binding.format = 0;
          }
          continue;
        }
        binding.state = selected.state;
        binding.score = selected.score;
        binding.source = selected.source;
        binding.layout = locator.layout;
        binding.slot = recipe.count ? recipe.words[0] : UINT32_MAX;
        binding.format = locator.format;
        binding.method = locator.method;
        binding.value = recipe.value;
        binding.count = recipe.count;
        binding.words = recipe.words;
      }
    };
    add(false);
    if (rule.at("api") == "dx11" && catalog::SharedDxbc(match)) add(true);
  }
  return index;
}

}  // namespace renodx::addons::dlss5::scene_feed::database::program
