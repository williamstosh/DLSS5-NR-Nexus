/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include "report_capture.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace capture = renodx::addons::dlss5::report::capture;
namespace fs = std::filesystem;

void Check(bool test, const char* message) {
  if (!test) throw std::runtime_error(message);
}

void Write(const fs::path& path, std::string_view data) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  Check(out.good(), "write fixture");
}

std::string Header(const fs::path& image) {
  return "12:00:00:000 [ 1234] | INFO  | Initializing crosire's ReShade version '6.9.1' "
         "(64-bit) loaded from 'D:\\dxgi.dll' into '" +
         renodx::addons::dlss5::report::Utf8(image.wstring()) + "' (0x1234) ...\n";
}

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) return 2;
  const auto root = fs::absolute(argv[1]).lexically_normal();
  Check(root.root_name() == L"D:", "D-only fixture root");
  const auto source = root / "source";
  const auto carrier = root / "carrier";
  const auto game = source / "game.exe";
  const auto carrier_exe = carrier / "nexus-carrier.exe";
  capture::Request request;
  request.carrier = true;
  request.source = renodx::addons::dlss5::bridge::SourceIdentity{.source_pid = 111, .source_bits = 64, .generation = 42};
  request.game = {.pid = 111, .bits = 64, .image = game};
  request.output = {.pid = 222, .bits = 64, .image = carrier_exe};
  request.base = carrier;
  request.log_marker = "NR-REPORT capture-session pid=222 token=synthetic-current";
  request.lastgasp_path = carrier / "RenoDX-DLSS5-crash.log";

  // Same filenames, same-model historical file, a different game newer than
  // both actual logs, and official log rotation suffix 10.
  Write(source / "ReShade.log", Header(game) + "NR-BRIDGE source_pid=111 carrier_pid=999 generation=42 api=DX11\nold\n");
  Write(source / "ReShade.log10", Header(game) + "NR-BRIDGE source_pid=111 carrier_pid=222 generation=42 api=DX11\nsource-live\n");
  Write(source / "ReShade.log1", Header(source / "other.exe") + "unrelated-game\n");
  Write(carrier / "ReShade.log", Header(carrier_exe) + request.log_marker + "\ncarrier-live\n");
  Write(carrier / "ReShade.log1", Header(game) + "same-base-other-exe\n");
  Write(source / "ReShade.ini", "[RenoDX.DLSS5]\nNRIntensity=1\n");
  Write(carrier / "ReShade.ini", "[RenoDX.DLSS5]\nNRIntensity=2\n");
  Write(request.lastgasp_path,
      "[session] v1 pid=12 ends=logged exe=other.exe\nprivate-other-game\n"
      "[session] v1 pid=21 ends=logged exe=nexus-carrier.exe\n[crash] v1 pid=21 failure=related\n"
      "[session] v1 pid=222 ends=logged exe=nexus-carrier.exe\n[current] pid=222\n");
  const auto result = capture::Collect(request);
  Check(result.items.size() == 5, "only two owners with matching log/INI and crash");
  const auto& source_log = result.items[2];
  Check(source_log.entry == "logs/source/ReShade.log" && source_log.meta.session == "confirmed_current" &&
      source_log.text.find("source-live") != std::string::npos, "source receipt selects suffix 10");
  Check(result.items[0].entry == "logs/carrier/ReShade.log" &&
      result.items[0].text.find("carrier-live") != std::string::npos, "carrier instance marker");
  for (const auto& item : result.items) {
    Check(item.text.find("unrelated-game") == std::string::npos && item.text.find("private-other-game") == std::string::npos,
          "no unrelated log or crash section");
  }
  Check(result.items[1].entry == "logs/carrier/ReShade.ini" && result.items[3].entry == "logs/source/ReShade.ini",
      "two distinct configuration entries");
  Check(result.items[4].text.find("failure=related") != std::string::npos &&
      result.items[4].text.find("current") != std::string::npos, "related prior crash and current");
  Check(result.source_api == "DX11" && result.output_version == "6.9.1" &&
      capture::GameName(request) == "game.exe", "actual source API/name and output version");

  nlohmann::json effective = {{"fields", {{"NRIntensity", {{"stored_request", nullptr},
      {"live_configured", 1.75}}}, {"MissingKey", {{"stored_request", nullptr}, {"live_configured", 5}}}}}};
  capture::AppendStoredConfig(&effective, result, true);
  Check(effective["fields"]["NRIntensity"]["stored_request"] == "2" &&
      effective["fields"]["NRIntensity"]["live_configured"] == 1.75 &&
      effective["fields"]["MissingKey"]["stored_request"].is_null(),
      "stored owner INI and unsaved live setting remain distinct");
  // A missing source identity is not a different process fallback.
  auto absent = request;
  absent.game = {};
  absent.source.reset();
  const auto unavailable = capture::Collect(absent);
  Check(capture::GameName(absent) == "unknown", "never use carrier exe as game");
  Check(std::ranges::any_of(unavailable.items, [](const auto& item) {
    return item.meta.owner == "source" && item.meta.availability == "owner_unavailable";
  }), "explicit missing owner");

  // Small files stay complete. Large files preserve true header and tail,
  // including exact omission marker, while missing input has no file bytes.
  const auto long_log = root / "long.log";
  Write(long_log, "startup\n" + std::string(300000, 'a') + "\nlast-error\n");
  const auto truncated = capture::ReadText(long_log, false, 128u << 10);
  Check(truncated.meta.truncated && truncated.text.find("startup") == 0 &&
      truncated.text.find("[omitted ") != std::string::npos && truncated.text.find("last-error") != std::string::npos,
      "bounded head and tail");
  Check(capture::ReadText(root / "missing.log").meta.availability == "missing", "missing is explicit");
  std::cout << "report capture fixtures passed\n";
}
