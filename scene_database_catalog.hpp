/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "scene_database_view.hpp"
#include "temporal/scene_rule.hpp"

namespace renodx::addons::dlss5::scene_feed::database::catalog {

using Json = nlohmann::json;
inline constexpr std::array API_NAMES{"", "dx9", "dx9ex", "dx10", "dx11", "dx12", "vulkan", "opengl"};
inline constexpr std::array ROUTE_NAMES{"", "native", "bridge", "carrier"};
inline constexpr std::array FIELD_NAMES{"motion", "depth", "camera", "jitter", "reset", "history",
                                        "hudless", "ui", "layers", "dimensions", "pass", "sr", "color"};
inline constexpr std::array STATE_NAMES{"unknown", "learning", "confirmed"};
inline constexpr std::array SOURCE_NAMES{"", "shared", "local", "combined"};
inline constexpr double DIRECT_SCORE = 95;

template <typename Enum, size_t N>
inline Enum Parse(const std::array<const char*, N>& names, std::string_view value) {
  const auto it = std::find(names.begin(), names.end(), value);
  if (it == names.end()) throw std::invalid_argument("unknown scene database key");
  return static_cast<Enum>(it - names.begin());
}

inline std::string Hex(uint64_t hash) {
  std::string result(16, '0');
  char digits[16];
  const auto end = std::to_chars(digits, digits + sizeof(digits), hash, 16).ptr;
  std::copy(digits, end, result.end() - (end - digits));
  return result;
}

inline uint64_t Fingerprint(std::string_view text) noexcept {
  uint64_t layout = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, layout, 16);
  return text.size() == 16 && parsed.ec == std::errc{} && parsed.ptr == end ? layout : 0;
}

inline std::string Fold(std::string name) {
  for (auto& c : name) {
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  }
  return name;
}

struct Application {
  std::string executable, app_id, build, engine;
};

// Only evidence explicitly pooled for an engine release has this scope.
// Game rules, shader bindings and motion families keep their own matching.
inline bool VersionedEngine(const Json& rule) {
  if (!rule.at("game_id").is_null() || !rule.at("game_build").is_null()) return false;
  const auto& match = rule.at("match");
  const auto version = match.find("engine_version");
  return version != match.end() && version->is_string() && !version->get_ref<const std::string&>().empty()
      && *version != "*" && Fold(version->get<std::string>()) != "unknown"
      && (!match.contains("scope") || match.at("scope") == "engine")
      && (!match.contains("tested_build") || match.at("tested_build").is_null());
}

// Match the same identity as NNM. A missing store ID is not a mismatch,
// but a known ID belonging to another title must not win on basename.
inline const Json* Identify(const Json& games, const Application& app) {
  const auto exe = Fold(app.executable);
  const Json* match = nullptr;
  const bool known = !app.app_id.empty() && std::any_of(games.begin(), games.end(), [&](const Json& game) {
    return game.at("app_id") == app.app_id;
  });
  for (const auto& game : games) {
    const bool by_id = !app.app_id.empty() && game.at("app_id") == app.app_id;
    const auto& binaries = game.at("executables");
    const bool by_exe = std::any_of(binaries.begin(), binaries.end(), [&](const Json& file) {
      return Fold(file.get<std::string>()) == exe;
    });
    const bool use_id = known || (!app.app_id.empty() && !game.at("app_id").is_null());
    if (use_id ? !by_id || (!exe.empty() && !binaries.empty() && !by_exe) : !by_exe) continue;
    if (match) return nullptr;
    match = &game;
  }
  return match;
}

struct Locator {
  Api api{};
  Route route{};
  Field field{};
  uint32_t format{};
  uint64_t layout{};
  std::string method;
  auto operator<=>(const Locator&) const = default;

  bool Valid() const {
    return api != Api::SOURCE && static_cast<size_t>(api) < API_NAMES.size()
        && route != Route::PROCESS && static_cast<size_t>(route) < ROUTE_NAMES.size()
        && static_cast<size_t>(field) < FIELD_NAMES.size() && layout && !method.empty()
        && method.size() <= 47 && method.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") == std::string::npos;
  }
};

inline Locator ReadKey(const Json& rule, const Json& row) {
  return {Parse<Api>(API_NAMES, rule.at("api").get<std::string_view>()),
          Parse<Route>(ROUTE_NAMES, rule.at("route").get<std::string_view>()),
          Parse<Field>(FIELD_NAMES, row.at("field").get<std::string_view>()),
          row.at("format").get<uint32_t>(),
          Fingerprint(rule.at("layout").get<std::string_view>()),
          row.at("method").get<std::string>()};
}

// Some original bytecode is identical on both D3D11 and D3D12. The reader
// runs on the actual source API, including when a wrapper owns the device.
inline bool SharedDxbc(const Json& match) {
  if (!match.contains("apis")) return false;
  const auto& names = match.at("apis");
  return names.is_array() && std::find(names.begin(), names.end(), "dx11") != names.end()
      && std::find(names.begin(), names.end(), "dx12") != names.end();
}

// The DX11 Bridge uses the native temporal graph, motion audit and VS
// observer before transport. Carrier sees different resources and layouts.
inline bool SharedDx11Layout(const Locator& key) noexcept {
  if (key.api != Api::DX11 || key.route != Route::NATIVE) return false;
  if (key.method == "motion.decode") return key.field == Field::MOTION;
  if (key.method == "camera.vs") return key.field == Field::CAMERA;
  return key.method == "dx11.temporal"
      && (key.field == Field::PASS || key.field == Field::HISTORY || key.field == Field::MOTION || key.field == Field::DEPTH);
}

inline bool Usable(const Recipe& recipe) noexcept {
  const auto* end = static_cast<const char*>(std::memchr(recipe.value, 0, sizeof(recipe.value)));
  return recipe.count <= recipe.words.size() && end && end != recipe.value
      && std::all_of(recipe.value, end, [](char c) { return c >= 32 && c <= 126; });
}

inline Recipe ReadRecipe(const Json& row) {
  Recipe result;
  const auto& words = row.at("words");
  if (!words.is_array() || words.size() > result.words.size() || !result.Set(row.at("value").get<std::string_view>())) {
    return {};
  }
  for (const auto& word : words) {
    if (!word.is_number_unsigned() || word.get<uint64_t>() > UINT32_MAX) return {};
    result.words[result.count++] = word.get<uint32_t>();
  }
  return result;
}

struct Less {
  bool operator()(const Recipe& left, const Recipe& right) const noexcept {
    const int order = std::strcmp(left.value, right.value);
    if (order) return order < 0;
    return std::lexicographical_compare(left.words.begin(), left.words.begin() + left.count,
                                        right.words.begin(), right.words.begin() + right.count);
  }
};

struct Event {
  Locator key;
  Recipe recipe;
  Evidence evidence;
};

// A session is one source-game launch, including its Bridge and Carrier.
// Store independent proofs only. Replaying a write, reopening a menu or
// restarting a companion process cannot count as another observation.
struct Session {
  std::string id;
  std::string date;
};

struct Local {
  std::vector<std::string> evidence_ids;
  // Only the local cache relates a private launch key to a public event.
  std::map<std::string, std::string> calibrations;
  std::string last_verified_at;
  uint32_t verified_sessions = 0;
  uint32_t contradictions = 0;
  uint32_t proofs_since_conflict = 0;

  double Score() const noexcept {
    if (proofs_since_conflict > 1) return 96;
    if (proofs_since_conflict) return 88;
    return contradictions ? 0 : 55;
  }

  bool Apply(Evidence evidence, const Session& session) {
    if (evidence == Evidence::LOCATED) {
      if (!evidence_ids.empty()) return false;
      evidence_ids.emplace_back("located");
      return true;
    }
    const bool proof = evidence == Evidence::PROVEN;
    if (!proof && evidence != Evidence::CONTRADICTION) return false;
    const auto id = (proof ? "proof-" : "conflict-") + session.id;
    if (std::find(evidence_ids.begin(), evidence_ids.end(), id) != evidence_ids.end()) return false;
    if (proof) {
      // Entry::Observe stops new proofs once a reading is direct. Merges
      // and reloads must keep independent proofs already collected.
      // A companion can publish its result before or after the game.
      // A disputed launch cannot count as independent reconfirmation.
      if (contradictions && std::find(evidence_ids.begin(), evidence_ids.end(), "conflict-" + session.id)
                                != evidence_ids.end()) return false;
      ++verified_sessions;
      ++proofs_since_conflict;
      last_verified_at = (std::max)(last_verified_at, session.date);
    } else {
      const auto superseded = "proof-" + session.id;
      if (std::erase(evidence_ids, superseded)) {
        calibrations.erase(superseded);
        --verified_sessions;
      }
      if (!verified_sessions) last_verified_at.clear();
      ++contradictions;
      proofs_since_conflict = 0;
    }
    evidence_ids.push_back(id);
    return true;
  }
};

using Records = std::map<Locator, std::map<Recipe, Local, Less>>;

struct Shared {
  double score = 0;
  bool confirmed = false;
  std::string en, zh;

  void Combine(const Shared& other) {
    // Multiple publishers may describe exactly the same binding. Preserve
    // reviewed equivalence even when a newer learning hint scores as high.
    const bool prefer = confirmed != other.confirmed ? other.confirmed
                      : score != other.score ? other.score > score : other.en < en;
    if (!other.en.empty() && (prefer || en.empty())) {
      en = other.en;
      zh = other.zh;
    }
    score = (std::max)(score, other.score);
    confirmed |= other.confirmed;
  }
};

struct Selection {
  Reading result{};
  std::string en, zh;
  bool missing = false;
};

struct Entry {
  std::map<Recipe, Shared, Less> shared;
  std::map<Recipe, Local, Less> learned;
  Selection selection;
  bool active = false;

  // Called only while importing or after a new piece of evidence. The
  // producer caches the result on its own pass/binding, not on each frame.
  void Resolve() {
    const bool missing = selection.missing;
    selection = {};
    auto& best = selection.result;
    const auto consider = [&](const Recipe& recipe, const Shared* prior, const Local* local) {
      // Contradictions concern one reading, not every interpretation of a
      // texture or any other field on the same pass.
      const bool disputed = local && local->contradictions != 0;
      const bool trusted = prior && prior->confirmed && !disputed;
      double score = prior && !disputed ? prior->score : 0;
      if (local) {
        score = (std::max)(score, local->Score());
        if (prior && prior->score >= 80 && local->proofs_since_conflict && !disputed && !trusted) {
          score = (std::max)(score, DIRECT_SCORE);
        }
      }
      if (!score || score < best.score) return;
      if (score == best.score) {
        // Equal, conflicting recipes remain candidates for normal learning.
        best.state = State::LEARNING;
        return;
      }
      const auto source = prior ? (local ? Source::COMBINED : Source::SHARED) : Source::LOCAL;
      const bool direct = score >= DIRECT_SCORE && (trusted || (local && local->proofs_since_conflict));
      best = {recipe, direct ? State::CONFIRMED : State::LEARNING, source, score};
      selection.en = prior ? prior->en : "";
      selection.zh = prior ? prior->zh : "";
    };
    for (const auto& [recipe, prior] : shared) {
      const auto match = learned.find(recipe);
      consider(recipe, &prior, match != learned.end() ? &match->second : nullptr);
    }
    for (const auto& [recipe, local] : learned) {
      if (!shared.contains(recipe)) consider(recipe, nullptr, &local);
    }
    selection.missing = missing && best.Known();
  }

  bool Observe(const Event& event, const Session& session) {
    active = true;
    if (event.evidence == Evidence::MISSING || event.evidence == Evidence::AVAILABLE) {
      selection.missing = event.evidence == Evidence::MISSING && selection.result.Known();
      return false;
    }
    if (!Usable(event.recipe)) return false;
    if (event.evidence == Evidence::PROVEN) selection.missing = false;
    if (event.evidence != Evidence::CONTRADICTION && selection.result.Direct()
        && !Less{}(selection.result.recipe, event.recipe) && !Less{}(event.recipe, selection.result.recipe)) return false;
    if (!learned[event.recipe].Apply(event.evidence, session)) return false;
    Resolve();
    return true;
  }
};

class Catalog {
  using Entries = std::map<Locator, Entry>;
  std::map<std::string, Entries> by_engine_;

 public:
  std::string game_id, game_build, engine;
  std::string game_name_en, game_name_zh;
  Entries entries;

  bool NeedsEngine() const noexcept { return engine.empty() && !by_engine_.empty(); }

  // The existing engine observer may finish after the background load.
  // All recipes have already been decoded, so activation never parses JSON.
  void AssociateEngine(std::string_view name) {
    if (!NeedsEngine() || name.empty()) return;
    engine = name;
    if (auto it = by_engine_.find(Fold(engine)); it != by_engine_.end()) {
      for (const auto& [key, candidate] : it->second) {
        auto& entry = entries[key];
        for (const auto& [recipe, prior] : candidate.shared) entry.shared[recipe].Combine(prior);
        entry.Resolve();
      }
    }
    by_engine_.clear();
  }

  void Import(const Json& data, const Application& app, Route route = Route::PROCESS) {
    game_build = app.build;
    engine = app.engine;
    game_name_en.clear();
    game_name_zh.clear();
    if (data.empty()) return;
    const auto* game = Identify(data.at("games"), app);
    if (game) {
      game_id = game->at("game_id").get<std::string>();
      // Names are presentation metadata for the same identified game.
      const auto& title = game->at("name");
      game_name_en = title.at("en").get<std::string>();
      game_name_zh = title.at("zh").get<std::string>();
      if (!game->at("engine").is_null()) engine = game->at("engine").get<std::string>();
    }
    for (const auto& rule : data.at("rules")) {
      const bool generic = rule.at("game_id").is_null();
      if (!generic && rule.at("game_id") != game_id) continue;
      if (!rule.at("game_build").is_null() && rule.at("game_build") != game_build) continue;
      const auto target = Fold(rule.at("engine").get<std::string>());
      const auto& match = rule.at("match");
      const bool shader = match.contains("scope") && match.at("scope") == "shader";
      // A motion-family query already addresses the observed engine family
      // and view format. A second check against a marketing name would lose
      // the hint on unlisted games and on Bridge/Carrier source engines.
      const bool family = match.contains("scope") && match.at("scope") == "motion-family";
      const bool by_name = generic && !shader && !family;
      if (by_name && !engine.empty() && target != Fold(engine)) continue;
      // Cross-game measurements belong to a particular engine release.
      // Keep the recipe available for learning on other releases and on
      // unlisted games. Local proofs still resolve on the actual layout.
      const bool measured_elsewhere = by_name && VersionedEngine(rule)
                                   && (!game || game->at("engine_version") != match.at("engine_version"));
      auto& destination = by_name && engine.empty() ? by_engine_[target] : entries;
      for (const auto& row : rule.at("fields")) {
        auto key = ReadKey(rule, row);
        if (shader && !key.method.starts_with("shader.")) continue;
        if (family && key.method != "motion.decode") continue;
        const bool bridge_layout = route == Route::BRIDGE && !match.contains("scope") && SharedDx11Layout(key);
        if ((shader || family || bridge_layout) && route != Route::PROCESS && route != key.route) {
          if (match.contains("routes")) {
            const auto& routes = match.at("routes");
            if (std::find(routes.begin(), routes.end(), ROUTE_NAMES[static_cast<size_t>(route)]) == routes.end()) continue;
          } else if (!bridge_layout) {
            continue;
          }
          key.route = route;
        }
        const auto recipe = ReadRecipe(row);
        if (!key.Valid() || !Usable(recipe)) continue;
        const auto& confidence = row.at("confidence");
        Shared prior{confidence.at("score").get<double>(), confidence.at("state") == "confirmed"};
        if (measured_elsewhere && confidence.at("source") == "nexus") prior.confirmed = false;
        if (game) {
          const auto& ids = rule.at("settings");
          for (const auto& setting : game->at("settings")) {
            const auto& fields = setting.at("fields");
            if (std::find(ids.begin(), ids.end(), setting.at("id")) == ids.end()
                || std::find(fields.begin(), fields.end(), row.at("field")) == fields.end()) continue;
            prior.en = setting.at("en").get<std::string>();
            prior.zh = setting.at("zh").get<std::string>();
            break;
          }
        }
        if (family && match.contains("apis") && match.at("apis").is_array()) {
          for (const auto& name : match.at("apis")) {
            const auto api = std::find(API_NAMES.begin() + 1, API_NAMES.end(), name);
            if (api == API_NAMES.end()) continue;
            key.api = static_cast<Api>(api - API_NAMES.begin());
            destination[key].shared[recipe].Combine(prior);
          }
          continue;
        }
        destination[key].shared[recipe].Combine(prior);
        if (shader && key.api == Api::DX11 && SharedDxbc(match)) {
          key.api = Api::DX12;
          destination[key].shared[recipe].Combine(prior);
        }
      }
    }
  }

  void Restore(Records records) {
    for (auto& [key, local] : records) entries[key].learned = std::move(local);
    for (auto& [key, entry] : entries) entry.Resolve();
  }

  Reading Find(const Locator& key, bool* activated = nullptr) {
    const auto found = entries.find(key);
    if (found == entries.end()) return {};
    if (activated) *activated = !found->second.active;
    found->second.active = true;
    return found->second.selection.result;
  }

  bool Record(const Event& event, const Session& session) {
    if (event.evidence == Evidence::MISSING || event.evidence == Evidence::AVAILABLE) {
      const auto it = entries.find(event.key);
      if (it != entries.end()) it->second.Observe(event, session);
      return false;
    }
    return entries[event.key].Observe(event, session);
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::database::catalog
