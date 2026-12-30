/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <regex>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace renodx::addons::dlss5::scene_feed::database {

inline constexpr size_t MAX_ID_BYTES = 160;

inline bool ValidId(std::string_view value, bool filename = false) {
  constexpr std::string_view valid = "0123456789abcdefghijklmnopqrstuvwxyz";
  if (value.empty() || value.size() > MAX_ID_BYTES || valid.find(value.front()) == valid.npos
      || value.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz._-") != value.npos) return false;
  if (!filename) return true;
  const auto base = value.substr(0, value.find('.'));
  return value.back() != '.' && base != "con" && base != "prn" && base != "aux" && base != "nul"
      && !(base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) && base[3] >= '1' && base[3] <= '9');
}

inline bool FitsPublicText(std::string_view text, size_t maximum) {
  // Lengths in the public schema count Unicode code points, not UTF-8 bytes.
  if (text.empty() || text.size() > maximum * 4) return false;
  return text.size() <= maximum || static_cast<size_t>(std::ranges::count_if(text, [](unsigned char byte) {
           return (byte & 0xc0) != 0x80;
         })) <= maximum;
}

// Only an installed/downloaded catalog can carry the license bundle.
// A report, including a proposal with its own "notices" member, is ordinary data.
inline bool PublicData(const nlohmann::json& document, bool catalog_notices = false) {
  using Json = nlohmann::json;
  const auto public_data = [&](const auto& self, const Json& value, unsigned depth) -> bool {
    if (depth > 20) return false;
    if (value.is_object()) {
      for (const auto& [key, child] : value.items()) {
        // Multiline licenses are inert text, never paths to open or write.
        if (catalog_notices && depth == 0 && key == "notices") {
          if (!child.is_object() || child.size() != 3 || !child.contains("LICENSE")
              || !child.contains("THIRD_PARTY_NOTICES.md") || !child.contains("sources/luma-license.md")) return false;
          for (const auto& notice : child) {
            if (!notice.is_string()) return false;
            const std::string_view bytes = notice.get_ref<const std::string&>();
            if (bytes.empty() || bytes.size() > 262144 || std::ranges::any_of(bytes, [](unsigned char c) {
                  return (c < 32 && c != '\n' && c != '\r' && c != '\t') || c == 127;
                })) return false;
          }
          continue;
        }
        if (key.empty() || key.size() > 96) return false;
        std::string normalized;
        for (auto c : key) {
          if (c == '-' || c == '_' || c == '.') continue;
          if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c + 'a' - 'A');
          }
          if ((c < 'a' || c > 'z') && (c < '0' || c > '9')) return false;
          normalized += c;
        }
        for (const auto* suffix : {"token", "secret", "password", "authorization", "username", "computername",
                                   "hostname", "serialnumber", "machineid", "steamid", "accountid", "deviceid",
                                   "userid", "email", "filepath", "ipaddress", "macaddress", "luid", "uuid",
                                   "apikey", "sessionid"}) {
          if (normalized.ends_with(suffix)) return false;
        }
        if (!self(self, child, depth + 1)) return false;
      }
    } else if (value.is_array()) {
      for (const auto& child : value) {
        if (!self(self, child, depth + 1)) return false;
      }
    } else if (value.is_string()) {
      const std::string_view text = value.get_ref<const std::string&>();
      if (text.empty()) return true;
      if (!FitsPublicText(text, 2048) || text.find('\\') != text.npos || text.find("://") != text.npos) return false;
      bool inspect = text.size() >= 17;
      for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 32 || c == 127) return false;
        if (c == 0xc2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) <= 0x9f) return false;
        if (c == 0xe2 && i + 2 < text.size()) {
          const auto last = static_cast<unsigned char>(text[i + 2]);
          const auto second = static_cast<unsigned char>(text[i + 1]);
          if ((second == 0x80 && last >= 0xaa && last <= 0xae) || (second == 0x81 && last >= 0xa6 && last <= 0xa9)) return false;
        }
        if (c == '/' && (!i || std::string_view(" :=").find(text[i - 1]) != text.npos)) {
          const auto end = text.find_first_of("/ ", i + 1);
          if (end != text.npos && end > i + 1 && text[end] == '/') return false;
        }
        if (c == '@' && i && text[i - 1] != ' ' && text[i - 1] != '@') {
          const auto name = text.substr(i + 1, text.find_first_of(" @", i + 1) - (i + 1));
          if (name.size() >= 3 && name.substr(1, name.size() - 2).find('.') != text.npos) return false;
        }
        if (c == '%') {
          const auto end = text.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_", i + 1);
          if (end != text.npos && end > i + 1 && text[end] == '%') return false;
        }
        inspect |= c == ':' || c == '=' || c == ' ' || c == '_' || c == '-';
      }
      if (!inspect) return true;
      // Keep the unbounded path/contact scans above linear. The remaining patterns
      // are bounded tokens from the catalog's public-data contract.
      static const std::regex markers(
          R"(\b(?:[a-z]:/|gh[pousr]_|github_pat_|bearer |akia[a-z0-9]{16}|7656119[0-9]{10}|s-1-5-[0-9]{1,20}-|gpu-[0-9a-f]{8}-|)"
          R"((?:[a-f0-9]{2}:){5}[a-f0-9]{2}\b|[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}\b|)"
          R"((?:token|secret|password|authorization|user_?name|machine_?id|serial_?number|(?:steam|account|device|user)_?id) *[:=]))",
          std::regex::icase | std::regex::optimize);
      return !std::regex_search(text.begin(), text.end(), markers);
    } else if (value.is_number_float()) {
      return std::isfinite(value.get<double>());
    } else if (value.is_binary() || value.is_discarded()) {
      return false;
    }
    return true;
  };
  return public_data(public_data, document, 0);
}

}  // namespace renodx::addons::dlss5::scene_feed::database
