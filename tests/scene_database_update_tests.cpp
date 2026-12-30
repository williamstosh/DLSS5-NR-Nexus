/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <atomic>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

#include "scene_database_update.hpp"
#include "scene_database_validate.hpp"

namespace db = renodx::addons::dlss5::scene_feed::database;
using Json = nlohmann::json;

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "validate") {
    std::string line;
    while (std::getline(std::cin, line)) {
      std::cout << db::internal::DecodeSnapshot(line, &db::Validate).version << '\n';
    }
    return std::cin.eof() ? 0 : 1;
  }
  const auto root = std::filesystem::current_path();
  const auto paths = db::DatabasePaths(root / "game", root / "Database");
  Json output;
  if (argc == 2 && std::string_view(argv[1]) == "schedule") {
    const auto schedule = db::DatabasePaths(root / "game", root / "schedule");
    std::atomic stop{db::UpdateStop::NONE};
    constexpr int64_t now = 1'000'000;
    const bool first = db::internal::ReserveDatabaseCheck(schedule, stop, now);
    const bool reserved = !db::internal::ReserveDatabaseCheck(schedule, stop, now + 1);
    db::internal::RecordDatabaseCheck(schedule, stop, {.state = db::UpdateState::CURRENT}, now + 10);
    const bool success = !db::internal::ReserveDatabaseCheck(schedule, stop, now + 10 + db::kDatabaseCheckInterval - 1)
        && db::internal::ReserveDatabaseCheck(schedule, stop, now + 10 + db::kDatabaseCheckInterval);
    const auto failed_at = now + 10 + db::kDatabaseCheckInterval + 1;
    db::internal::RecordDatabaseCheck(schedule, stop, {.state = db::UpdateState::FAILED}, failed_at);
    const bool retry = !db::internal::ReserveDatabaseCheck(schedule, stop, failed_at + db::kDatabaseRetryInterval - 1)
        && db::internal::ReserveDatabaseCheck(schedule, stop, failed_at + db::kDatabaseRetryInterval);
    const bool intervals = db::kDatabaseCheckInterval == 21600 && db::kDatabaseRetryInterval == 3600;
    std::cout << Json{{"first", first}, {"reserved", reserved}, {"success", success}, {"retry", retry},
                      {"intervals", intervals}}.dump() << '\n';
    return (first && reserved && success && retry && intervals) ? 0 : 1;
  }
  if (argc == 2 && std::string_view(argv[1]) == "load") {
    output["state"] = "LOCAL";
  } else {
    if (argc != 2 && argc != 3) return 2;
    const std::string_view arg(argv[1]);
    INTERNET_PORT port = 0;
    const auto end = arg.data() + arg.size();
    const auto parsed = std::from_chars(arg.data(), end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !port) return 2;
    if (argc == 3 && std::string_view(argv[2]) != "cancel") return 2;
    std::atomic stop{argc == 3 ? db::UpdateStop::DETACH : db::UpdateStop::NONE};
    const auto result = db::internal::Refresh(paths, &db::Validate, stop, port);
    switch (result.state) {
      case db::UpdateState::CURRENT: output["state"] = "CURRENT"; break;
      case db::UpdateState::UPDATED: output["state"] = "UPDATED"; break;
      case db::UpdateState::REJECTED: output["state"] = "REJECTED"; break;
      case db::UpdateState::FAILED: output["state"] = "FAILED"; break;
      case db::UpdateState::CANCELLED: output["state"] = "CANCELLED"; break;
    }
    output["version"] = result.version;
    output["error"] = static_cast<int>(result.error.code);
    output["os"] = result.error.os_code;
    output["http"] = result.error.http_status;
  }
  const auto loaded = db::LoadSnapshot(paths, &db::Validate);
  output["loaded"] = loaded.version;
  output["cached"] = loaded.cached;
  std::cout << output.dump() << '\n';
}
