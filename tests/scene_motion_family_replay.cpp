/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// CPU side of tools/scene-feed/replay_motion_family.py. No device or active game.
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "scene_database_program.hpp"
#include "scene_database_validate.hpp"
#include "temporal/scene_motion_profile.hpp"
#include "temporal/scene_rule_dx11.hpp"

namespace {
namespace feed = renodx::addons::dlss5::scene_feed;
namespace db = feed::database;
namespace catalog = db::catalog;
namespace dx = feed::dx11;
namespace program = db::program;
namespace policy = ::scene_feed::live_policy;
using Json = catalog::Json;

catalog::Catalog book;
catalog::Application application;
struct Lookup {
  catalog::Locator key;
  db::Reading result;
};
std::vector<Lookup> lookups;

// Mirror only the host's native-route transport. The same engine default
// may win with or without the rule, so retain actual lookup results.
void __stdcall Exchange(uint32_t size, const db::Key* key, db::Evidence event, const db::Recipe*,
                        db::Reading* result) noexcept {
  if (size != sizeof(db::Reading) || !key || !key->method || !result || event != db::Evidence::LOOKUP) return;
  catalog::Locator locator{key->api, key->route == db::Route::PROCESS ? db::Route::NATIVE : key->route,
                           key->field, key->format, key->layout, key->method};
  if (!locator.Valid()) return;
  *result = book.Find(locator);
  lookups.push_back({locator, *result});
}

Json TakeQueries(const Json& data) {
  Json queries = Json::array();
  for (const auto& [key, result] : lookups) {
    Json ids = Json::array();
    if (result.Known()) {
      for (const auto& rule : data.at("rules")) {
        if (catalog::Fingerprint(rule.at("layout").get<std::string_view>()) != key.layout) continue;
        // Reuse the catalog's API, route and game matching when attributing
        // a resolved recipe. Identical names can have different arguments.
        catalog::Catalog origin;
        origin.Import({{"games", data.at("games")}, {"rules", Json::array({rule})}}, application, db::Route::NATIVE);
        const auto entry = origin.entries.find(key);
        if (entry != origin.entries.end() && entry->second.shared.contains(result.recipe)) {
          ids.push_back(rule.at("rule_id"));
        }
      }
    }
    queries.push_back({{"layout", catalog::Hex(key.layout)}, {"method", key.method},
                       {"field", catalog::FIELD_NAMES[size_t(key.field)]}, {"format", key.format},
                       {"value", result.recipe.value}, {"score", result.score}, {"rules", ids},
                       {"state", catalog::STATE_NAMES[size_t(result.state)]},
                       {"source", catalog::SOURCE_NAMES[size_t(result.source)]}});
  }
  lookups.clear();
  return queries;
}

auto ObservedFamily(const Json& receipt) {
  using namespace feed::motion_policy;
  if (receipt.value("confidence", "") != "known" || !receipt.value("modules_complete", false)
      || receipt.value("competing", false)) return Family::eNone;
  const auto name = receipt.value("family", "");
  for (unsigned i = 1; i <= unsigned(Family::eRespawn); ++i) {
    const auto family = static_cast<feed::motion_policy::Family>(i);
    if (name == FamilyName(family)) return family;
  }
  return Family::eNone;
}

void Views(const Json& rows, auto& views, uint32_t& count) {
  for (const auto& row : rows) {
    auto& view = views.at(count++);
    view.slot = row.at("slot");
    view.format = static_cast<DXGI_FORMAT>(row.at("format").get<unsigned>());
    view.id = row.at("id");
    view.width = row.at("width");
    view.height = row.at("height");
    const auto& kind = row.at("kind");
    view.kind = kind == "motion" ? dx::Kind::MOTION : kind == "depth" ? dx::Kind::DEPTH
                    : kind == "color" ? dx::Kind::COLOR : dx::Kind::OTHER;
  }
}

// Select an engine prior for the named candidate in isolation. Captures
// do not establish a stable producer signature or a prior proof.
std::optional<policy::Decode> Select(const Json& data, const dx::Pass& pass, const dx::Surface& motion,
                                     feed::MotionEncoding encoding, Json& report) {
  feed::MotionProfile profile{.family = pass.frame.family, .valid = true, .encoding = encoding};
  feed::MotionAudits<> cache;
  const auto& item = cache.Select(pass.frame.sequence, motion.id, 0, motion.width, motion.height, motion.format,
                                  feed::MotionReadingFormat(motion.format), {.route = feed::ReadingLayout::Route::DX11}, profile);
  report = {{"queries", TakeQueries(data)}, {"hypotheses", item.count}, {"hinted", item.audit.Hinted()},
            {"known", item.audit.FlipKnown()}, {"direct", item.learned.Direct()}};
  const auto index = item.audit.Measured();
  if (index >= item.count || (!item.audit.Hinted() && !item.learned.Direct())) return {};
  const auto& chosen = item.readings[index];
  char name[48]{};
  policy::DescribeHypothesis(chosen, name, sizeof(name));
  const auto decode = profile.Decode(chosen, motion.width, motion.height);
  report.update({{"selected", name}, {"marker", decode.marker}, {"curve", decode.curve}, {"flipped", decode.flipped},
                 {"bias", {decode.biasX, decode.biasY}}, {"scale", {decode.scaleX, decode.scaleY}}});
  return decode;
}
}  // namespace

int wmain(int argc, wchar_t** argv) try {
  if (argc < 2 || argc > 3) throw std::runtime_error("Expected database snapshot and optional shader.");
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);
  const auto data = Json::parse(std::ifstream(std::filesystem::path(argv[1]), std::ios::binary));
  if (!db::Validate(data)) throw std::runtime_error("Invalid database snapshot.");
  std::string line;
  std::getline(std::cin, line);
  const auto request = Json::parse(line);
  application.executable = request.at("executable").get<std::string>();
  book.Import(data, application, db::Route::NATIVE);
  book.Restore({});
  db::BindHost(Exchange);
  dx::Pass pass{};
  pass.frame.sequence = request.at("frame");
  pass.frame.family = ObservedFamily(request.at("engine"));
  pass.compute = request.at("stage") == "cs";
  pass.shader.crc32 = std::stoul(request.at("shader").get<std::string>(), nullptr, 16);
  pass.shader.size = request.at("shader_bytes");
  pass.shader.reflected = request.at("bindings_complete");
  Views(request.at("inputs"), pass.inputs, pass.input_count);
  Views(request.at("outputs"), pass.outputs, pass.output_count);
  const auto& motion = pass.inputs.at(request.at("motion_index").get<size_t>());
  if (!motion.id || motion.kind != dx::Kind::MOTION) throw std::runtime_error("Missing motion candidate.");
  const auto layout = dx::discovery::BindingLayout::Of(pass);
  dx::discovery::BindingRule velocity;
  if (pass.compute) velocity.Read(layout, "dx11.temporal", db::Field::MOTION, motion.format, "velocity");
  Json result{{"game_id", book.game_id}, {"data_version", data.at("data_version")}, {"family", unsigned(pass.frame.family)},
              {"temporal_queries", TakeQueries(data)}, {"motion_slot_confirmed", velocity.Direct(motion.slot)}};
  const auto decode = Select(data, pass, motion, {}, result["cold"]);

  if (argc == 3) {
    std::ifstream input(std::filesystem::path(argv[2]), std::ios::binary);
    const std::string code(std::istreambuf_iterator<char>{input}, {});
    const auto crc = renodx::utils::hash::ComputeCRC32(reinterpret_cast<const uint8_t*>(code.data()), code.size());
    if (code.size() != pass.shader.size || crc != pass.shader.crc32) throw std::runtime_error("Shader identity mismatch.");
    program::Publish(program::Compile(data, book, db::Route::NATIVE));
    pass.shader.program = program::Identify(db::Api::DX11, pass.compute, code.data(), code.size(), crc);
    const auto roles = dx::discovery::ProgramRoles::Read(&pass);
    result["shader_queries"] = TakeQueries(data);
    if (roles.motion < pass.input_count && &pass.inputs[roles.motion] == &motion) {
      Select(data, pass, motion, motion.motion_encoding, result["shader_binding"]);
    }
  }
  db::BindHost(nullptr);
  Select(data, pass, motion, {}, result["without_database"]);
  std::cout << result.dump() << '\n';
  if (decode) {
    std::array<float, 2> rg;
    while (std::cin.read(reinterpret_cast<char*>(&rg), sizeof(rg))) {
      std::array<float, 3> pixel;
      policy::DecodeValue(*decode, rg[0], rg[1], pixel[0], pixel[1]);
      pixel[2] = !(decode->marker && rg[0] == 0.f);
      std::cout.write(reinterpret_cast<const char*>(&pixel), sizeof(pixel));
    }
  }
  return std::cout.good() ? 0 : 1;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
