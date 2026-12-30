/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include "temporal/scene_rule.hpp"

namespace renodx::addons::dlss5::scene_feed::database {

struct FieldView {
  std::string field, method, state, source;
  double score = 0;
  std::string en, zh;
  bool missing = false;
  std::string route, layout;
};

struct View {
  std::string game_id, game_build, api, route;
  std::vector<FieldView> fields;
  uint64_t data_version = 0, pending_version = 0;
  uint32_t save_error = 0;
  bool update_failed = false, update_checking = false, update_checked = false;
  std::string game_name_en, game_name_zh;
  // Only the local digest keys the learned file. It never enters a network payload.
  std::string learned_key;
  // Community attribution uses a separately verified identity; the runtime
  // catalog matcher and manual v1 report keep their established behavior.
  std::string contribution_game_id;
  uint64_t learned_revision = 0;
  nlohmann::json public_identity;
};

// The add-on owns the session. Tests and consumers without a database can
// still open the report editor and enter the game ID manually.
struct ViewProvider {
  View (*snapshot)();
  nlohmann::json (*export_rules)();
  std::filesystem::path (*directory)();
  void (*check)(bool automatic) noexcept = nullptr;
  std::shared_ptr<const View> (*share)() = nullptr;
  nlohmann::json (*contribution_rules)(std::string_view learned_key, std::string_view api,
                                      std::string_view route) = nullptr;
};
inline std::atomic<const ViewProvider*> view_provider{nullptr};
inline std::atomic_bool startup_update_pending{false};
inline std::atomic<Api> device_api{Api::SOURCE};

constexpr Api SourceApi(uint32_t wire) noexcept {
  switch (wire) {  // ReShade device_api, also used by the existing Bridge contract
    case 0x9000: return Api::DX9;
    case 0xa000: return Api::DX10;
    case 0xb000: return Api::DX11;
    case 0xc000: return Api::DX12;
    case 0x10000: return Api::OPENGL;
    case 0x20000: return Api::VULKAN;
    default: return Api::SOURCE;
  }
}

inline void CheckForUpdates(bool automatic = false) noexcept {
  if (automatic) startup_update_pending.store(true, std::memory_order_release);
  const auto* provider = view_provider.load(std::memory_order_acquire);
  if (provider && provider->check) {
    if (!automatic || startup_update_pending.exchange(false, std::memory_order_acq_rel))
      provider->check(automatic);
  }
}

inline View Snapshot() {
  const auto* provider = view_provider.load(std::memory_order_acquire);
  return provider ? provider->snapshot() : View{};
}

inline std::shared_ptr<const View> SharedSnapshot() {
  const auto* provider = view_provider.load(std::memory_order_acquire);
  if (provider && provider->share) return provider->share();
  if (provider) return std::make_shared<View>(provider->snapshot());
  static const auto empty = std::make_shared<const View>();
  return empty;
}

inline nlohmann::json ExportRules() {
  const auto* provider = view_provider.load(std::memory_order_acquire);
  return provider ? provider->export_rules() : nlohmann::json::array();
}

inline nlohmann::json ContributionRules(std::string_view key, std::string_view api, std::string_view route) {
  const auto* provider = view_provider.load(std::memory_order_acquire);
  return provider && provider->contribution_rules ? provider->contribution_rules(key, api, route) : nlohmann::json::array();
}

inline std::filesystem::path ReportsDirectory() {
  const auto* provider = view_provider.load(std::memory_order_acquire);
  return provider ? provider->directory() : std::filesystem::path{};
}

}  // namespace renodx::addons::dlss5::scene_feed::database
