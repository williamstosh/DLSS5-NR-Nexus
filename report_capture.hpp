/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bridge/identity.hpp"
#include "report_bundle.hpp"

namespace renodx::addons::dlss5::report::capture {

// Absolute paths and raw bytes are confined to the report worker. The public
// manifest uses fixed relative entries and these acquisition facts only.
struct Metadata {
  std::string owner;
  std::string availability;
  std::string session;
  uint64_t original_bytes = 0;
  uint64_t captured_filetime = 0;
  uint64_t modified_filetime = 0;
  bool truncated = false;
};

struct Evidence {
  const char* label = "";
  std::string entry;
  std::string text;
  Metadata meta;
  bool json = false;
};

inline constexpr size_t kTextLimit = 16u << 20;
inline constexpr size_t kHeaderLimit = 64u << 10;

inline uint64_t Time(FILETIME time) {
  return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

inline uint64_t Now() {
  FILETIME time{};
  GetSystemTimeAsFileTime(&time);
  return Time(time);
}

struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  ~Handle() {
    if (value != INVALID_HANDLE_VALUE && value != nullptr) CloseHandle(value);
  }
  bool Valid() const { return value != INVALID_HANDLE_VALUE && value != nullptr; }
};

struct Process {
  uint32_t pid = 0;
  uint32_t bits = 0;
  uint64_t created = 0;
  std::filesystem::path image;
};

inline Process ReadProcess(uint32_t pid, uint32_t bits = 0) {
  Process result{.pid = pid, .bits = bits};
  if (!pid) return result;
  Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid)};
  if (!process.Valid() || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT) return result;
  std::wstring path(32768, L'\0');
  DWORD size = static_cast<DWORD>(path.size());
  FILETIME created{}, exited{}, kernel{}, user{};
  if (QueryFullProcessImageNameW(process.value, 0, path.data(), &size) &&
      GetProcessTimes(process.value, &created, &exited, &kernel, &user)) {
    path.resize(size);
    result.image = path;
    result.created = Time(created);
  }
  return result;
}

struct Request {
  bool carrier = false;
  std::optional<bridge::SourceIdentity> source;
  Process output;
  Process game;
  std::filesystem::path base;
  std::filesystem::path lastgasp_path;
  std::string log_marker;
};

inline Request ResolveRequest(const std::optional<bridge::SourceIdentity>& source,
                              bool carrier, const std::filesystem::path& base,
                              const std::filesystem::path& lastgasp_path) {
  Request request;
  request.carrier = carrier;
  request.source = source;
  request.output = ReadProcess(GetCurrentProcessId(), sizeof(void*) * 8);
  request.base = base;
  request.lastgasp_path = lastgasp_path;
  if (!carrier) {
    request.game = request.output;
  } else if (source) {
    // The frozen source relation was confirmed by ReadSourceIdentity at the
    // request. Reconfirm the live source window before querying its process.
    const auto current = bridge::ReadSourceIdentity();
    if (current && current->source_pid == source->source_pid && current->source_window == source->source_window) {
      request.game = ReadProcess(source->source_pid, source->source_bits);
    } else {
      request.game.pid = source->source_pid;
      request.game.bits = source->source_bits;
    }
  }
  request.log_marker = "NR-REPORT capture-session pid=" + std::to_string(GetCurrentProcessId())
      + " token=" + std::to_string(GetTickCount64());
  return request;
}

inline std::string GameName(const Request& request) {
  return request.game.image.empty() ? "unknown" : Utf8(request.game.image.filename().wstring());
}

struct TextFile {
  Metadata meta;
  std::string head;
  std::string text;
};

inline TextFile ReadText(const std::filesystem::path& path, bool header_only = false,
                         size_t limit = kTextLimit) {
  TextFile file;
  file.meta.captured_filetime = Now();
  Handle handle{CreateFileW(path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
  if (!handle.Valid()) {
    const auto error = GetLastError();
    file.meta.availability = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
        ? "missing" : error == ERROR_SHARING_VIOLATION ? "busy" : "unreadable";
    return file;
  }
  LARGE_INTEGER size{};
  FILETIME modified{};
  if (!GetFileSizeEx(handle.value, &size) || size.QuadPart < 0 ||
      !GetFileTime(handle.value, nullptr, nullptr, &modified)) {
    file.meta.availability = "unreadable";
    return file;
  }
  const uint64_t bytes = static_cast<uint64_t>(size.QuadPart);
  file.meta.original_bytes = bytes;
  file.meta.modified_filetime = Time(modified);
  const auto read = [&](uint64_t offset, size_t count) {
    std::string result(count, '\0');
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset);
    DWORD actual = 0;
    if (!SetFilePointerEx(handle.value, pos, nullptr, FILE_BEGIN) ||
        !ReadFile(handle.value, result.data(), static_cast<DWORD>(count), &actual, nullptr)) {
      return std::string{};
    }
    result.resize(actual);
    return result;
  };
  const size_t first = static_cast<size_t>((std::min)(bytes, static_cast<uint64_t>((std::min)(kHeaderLimit, limit))));
  file.head = read(0, first);
  if (file.head.size() != first) {
    file.meta.availability = "unreadable";
    return file;
  }
  file.meta.availability = "available";
  if (header_only) return file;
  if (bytes <= limit) {
    file.text = first == bytes ? file.head : read(0, static_cast<size_t>(bytes));
    if (file.text.size() != bytes) {
      file.meta.availability = "unreadable";
      file.text.clear();
    }
    return file;
  }
  file.meta.truncated = true;
  const auto tail_size = limit - first;
  auto tail = read(bytes - tail_size, tail_size);
  if (tail.size() != tail_size) {
    file.meta.availability = "unreadable";
    return file;
  }
  // Keep actual initialization and final error/receipt records; the marker is
  // conspicuous and states the exact omitted byte count.
  // Omit partial boundary lines too: a detached credential suffix must
  // never enter a redacted preview without its assignment context.
  const auto last_newline = file.head.rfind('\n');
  const size_t keep_head = last_newline == std::string::npos ? 0 : last_newline + 1;
  const auto first_newline = tail.find('\n');
  const size_t skip_tail = first_newline == std::string::npos ? tail.size() : first_newline + 1;
  const auto omitted = bytes - limit + (first - keep_head) + skip_tail;
  file.text = file.head.substr(0, keep_head) + "[omitted " + std::to_string(omitted) +
      " middle bytes]\n" + tail.substr(skip_tail);
  return file;
}

inline std::wstring Wide(std::string_view text) {
  if (text.empty()) return {};
  const int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), nullptr, 0);
  if (chars <= 0) return {};
  std::wstring wide(chars, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), chars);
  return wide;
}

inline bool SamePath(const std::filesystem::path& a, const std::filesystem::path& b) {
  if (a.empty() || b.empty()) return false;
  const auto left = a.lexically_normal().make_preferred().wstring();
  const auto right = b.lexically_normal().make_preferred().wstring();
  return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// Official ReShade release header includes the full exe, not its name only.
// Debug headers include command line instead; do not broaden that guess to
// another game's log.
inline std::filesystem::path HeaderImage(std::string_view head) {
  const auto init = head.find("Initializing crosire's ReShade version '");
  if (init == std::string_view::npos) return {};
  const auto end = head.find('\n', init);
  auto line = head.substr(init, end == std::string_view::npos ? end : end - init);
  const auto into = line.find(" into '");
  if (into == std::string_view::npos) return {};
  line.remove_prefix(into + 7);
  const auto close = line.rfind("' (0x");
  if (close == std::string_view::npos) return {};
  return std::filesystem::path(Wide(line.substr(0, close)));
}

inline bool BelongsToExe(std::string_view head, const Process& process) {
  return SamePath(HeaderImage(head), process.image);
}

inline std::string Version(std::string_view head) {
  constexpr std::string_view prefix = "ReShade version '";
  const auto at = head.find(prefix);
  if (at == std::string_view::npos) return {};
  const auto begin = at + prefix.size();
  const auto end = head.find('\'', begin);
  return end == std::string_view::npos ? std::string{} : std::string(head.substr(begin, end - begin));
}

inline bool Token(std::string_view line, std::string_view key, uint64_t value) {
  const std::string token = std::string(key) + "=" + std::to_string(value);
  const auto pos = line.find(token);
  if (pos == std::string_view::npos) return false;
  const auto end = pos + token.size();
  return (pos == 0 || line[pos - 1] == ' ') &&
      (end == line.size() || line[end] == ' ' || line[end] == '\r' || line[end] == '\n');
}

inline bool SourceReceipt(std::string_view text, const Request& request) {
  if (!request.source) return false;
  for (size_t pos = 0; (pos = text.find("NR-BRIDGE source_pid=", pos)) != std::string_view::npos; ++pos) {
    auto line = text.substr(pos);
    line = line.substr(0, line.find('\n'));
    if (Token(line, "source_pid", request.source->source_pid) && Token(line, "carrier_pid", request.output.pid) &&
        Token(line, "generation", request.source->generation)) return true;
  }
  return false;
}

struct LogCandidate {
  std::filesystem::path base;
  std::filesystem::path path;
  TextFile file;
  bool confirmed = false;
};

inline std::vector<LogCandidate> FindLogs(const std::vector<std::filesystem::path>& bases,
                                          const Process& process, const Request& request, bool source,
                                          std::string* unavailable) {
  std::vector<LogCandidate> found;
  *unavailable = "missing";
  for (const auto& base : bases) {
    if (base.empty()) continue;
    for (int suffix = 0; suffix <= 10; ++suffix) {
      const auto path = base / (suffix == 0 ? "ReShade.log" : "ReShade.log" + std::to_string(suffix));
      const auto header = ReadText(path, true);
      if (header.meta.availability != "available") {
        if (header.meta.availability != "missing") *unavailable = header.meta.availability;
        continue;
      }
      if (*unavailable == "missing") *unavailable = "no_matching_current_log";
      // Exact instance marker is stronger than filename/path conventions.
      // A source receipt is only read once the startup exe and time match.
      if (process.created && header.meta.modified_filetime < process.created) continue;
      const bool matching = BelongsToExe(header.head, process);
      if (!matching) {
        // A live marker proves this host even when ReShade's debug header
        // names a command line. If the source already exited, use only an
        // exact previous Bridge receipt in the known installation folder.
        if (source && (!process.image.empty() || HeaderImage(header.head).empty() ||
            (request.output.created && header.meta.modified_filetime < request.output.created))) continue;
        const auto probe = ReadText(path, false, 2 * kHeaderLimit);
        const bool marker = source ? SourceReceipt(probe.text, request)
                                  : probe.text.find(request.log_marker) != std::string::npos;
        if (probe.meta.availability != "available" || !marker) continue;
      }
      auto file = ReadText(path);
      if (file.meta.availability != "available" ||
          (process.created && file.meta.modified_filetime < process.created)) continue;
      const bool confirmed = source ? SourceReceipt(file.text, request)
          : file.text.find(request.log_marker) != std::string::npos;
      if (!confirmed && !BelongsToExe(file.head, process)) continue;
      found.push_back({.base = base, .path = path, .file = std::move(file), .confirmed = confirmed});
    }
  }
  return found;
}

inline Evidence Missing(const char* label, std::string entry, const char* owner,
                        const char* reason, const char* session = "unknown") {
  return {.label = label, .entry = std::move(entry),
          .meta = {.owner = owner, .availability = reason, .session = session, .captured_filetime = Now()}};
}

inline Evidence MakeEvidence(const char* label, std::string entry, TextFile file,
                             const char* owner, const char* session) {
  file.meta.owner = owner;
  file.meta.session = session;
  return {.label = label, .entry = std::move(entry), .text = std::move(file.text), .meta = std::move(file.meta)};
}

inline void AppendBase(std::vector<std::filesystem::path>* bases, const std::filesystem::path& path) {
  if (path.empty()) return;
  if (std::ranges::none_of(*bases, [&](const auto& existing) { return SamePath(existing, path); })) {
    bases->push_back(path.lexically_normal());
  }
}

// Bridge's installed source and Carrier directories are separate. Only use
// the actual source image and sibling NR-Nexus-Carrier deployment; no other
// game, process, drive or recursive search. ReShade's explicit BasePath is
// resolved relative to the known proxy locations from Manage.ps1.
inline std::vector<std::filesystem::path> SourceBases(const Request& request) {
  std::vector<std::filesystem::path> bases;
  const auto exe_dir = request.game.image.parent_path();
  AppendBase(&bases, exe_dir);
  const auto carrier_dir = request.output.image.parent_path();
  if (request.source && carrier_dir.filename() == L"NR-Nexus-Carrier") {
    AppendBase(&bases, carrier_dir.parent_path());
  }
  if (exe_dir.empty()) return bases;
  std::wstring configured(32768, L'\0');
  const DWORD size = GetPrivateProfileStringW(L"INSTALL", L"BasePath", L"", configured.data(),
      static_cast<DWORD>(configured.size()), (exe_dir / L"ReShade.ini").c_str());
  if (size && size < configured.size() - 1) {
    configured.resize(size);
    const std::filesystem::path value(configured);
    if (value.is_absolute()) {
      AppendBase(&bases, value);
    } else {
      AppendBase(&bases, exe_dir / value);
    }
  }
  return bases;
}

inline Redaction RequestRedaction(const Request& request, bool include_source_config_bases=true) {
  auto redaction=SystemRedaction();
  std::vector<std::filesystem::path> roots;
  AppendBase(&roots,request.game.image.parent_path());
  AppendBase(&roots,request.output.image.parent_path());
  AppendBase(&roots,request.base);
  if (request.carrier && include_source_config_bases) {
    for (const auto& base:SourceBases(request)) AppendBase(&roots,base);
  }
  for(const auto& root:roots) {
    // A drive root is not a game-specific installation directory.
    if(root.is_absolute() && root!=root.root_path()) redaction.install_roots.push_back(Utf8(root.wstring()));
  }
  return redaction;
}

struct Collected {
  std::vector<Evidence> items;
  std::string output_version;
  std::string source_version;
  std::string source_api;
  std::string source_game;
};

inline void AppendOwner(Collected* result, const std::vector<std::filesystem::path>& bases,
                        const Process& process, const Request& request, bool source) {
  const char* owner = source ? "source" : request.carrier ? "carrier" : "game";
  const std::string prefix = std::string("logs/") + owner + "/";
  std::string unavailable;
  auto candidates = FindLogs(bases, process, request, source, &unavailable);
  const auto count = std::ranges::count_if(candidates, [](const auto& c) { return c.confirmed; });
  std::vector<std::filesystem::path> config_bases;
  for (auto& candidate : candidates) {
    if (count == 1 && !candidate.confirmed) continue;
    const auto filename = candidate.path.filename().string();
    const auto session = count == 1 ? "confirmed_current" : "related_session_unconfirmed";
    if (count == 1) {
      auto& version = source ? result->source_version : result->output_version;
      version = Version(candidate.file.head);
      if (source) {
        result->source_game = Utf8(HeaderImage(candidate.file.head).filename().wstring());
        for (size_t pos = 0; (pos = candidate.file.text.find("NR-BRIDGE source_pid=", pos)) != std::string::npos; ++pos) {
          auto line = std::string_view(candidate.file.text).substr(pos);
          line = line.substr(0, line.find('\n'));
          if (!request.source || !Token(line, "source_pid", request.source->source_pid) ||
              !Token(line, "carrier_pid", request.output.pid) || !Token(line, "generation", request.source->generation)) continue;
          const auto at = line.find(" api=");
          if (at != std::string_view::npos) {
            auto value = line.substr(at + 5);
            result->source_api = std::string(value.substr(0, value.find(' ')));
          }
          break;
        }
      }
    }
    AppendBase(&config_bases, candidate.base);
    const auto base_index = std::ranges::find_if(config_bases, [&](const auto& b) {
      return SamePath(candidate.base, b);
    }) - config_bases.begin();
    const std::string entry = prefix + (count == 1 ? "ReShade.log" :
        "candidate-" + std::to_string(base_index + 1) + "-" + filename);
    result->items.push_back(MakeEvidence("ReShade log", entry, std::move(candidate.file), owner, session));
  }
  if (candidates.empty()) {
    result->items.push_back(Missing("ReShade log", prefix + "ReShade.log", owner,
        process.image.empty() ? "owner_unavailable" : unavailable.c_str()));
  }
  // A native/global path is known from actual ReShadeGetBasePath. For the
  // remote source, a confirmed receipt identifies the actual config base;
  // otherwise include the explicitly relevant candidate config(s) as such.
  if (!source || config_bases.empty()) config_bases = bases;
  for (size_t i = 0; i < config_bases.size(); ++i) {
    const auto entry = prefix + (config_bases.size() == 1 ? "ReShade.ini" :
        "candidate-" + std::to_string(i + 1) + "-ReShade.ini");
    result->items.push_back(MakeEvidence("ReShade settings (ReShade.ini)", entry,
        ReadText(config_bases[i] / L"ReShade.ini"), owner,
        !source || count == 1 ? "current_config_owner" : "related_config_owner_unconfirmed"));
  }
  if (config_bases.empty()) {
    result->items.push_back(Missing("ReShade settings (ReShade.ini)", prefix + "ReShade.ini",
        owner, "owner_unavailable"));
  }
}

// Lastgasp's append-only file has no date or start timestamp per section.
// Keep only the latest matching current PID/EXE section and an explicitly
// named previous unclean section of the same executable, never arbitrary
// earlier sessions. File timestamp and limited history are made explicit.
inline std::string CurrentCrashSection(std::string_view text, const Process& process) {
  if (process.image.empty() || !process.pid) return {};
  const auto filename = Utf8(process.image.filename().wstring());
  struct Section { size_t begin, end; uint64_t pid; std::string_view exe; };
  std::vector<Section> sections;
  for (size_t pos = 0; (pos = text.find("[session] ", pos)) != std::string_view::npos; ++pos) {
    if (pos && text[pos - 1] != '\n') continue;
    const auto end = text.find('\n', pos);
    auto line = text.substr(pos, end == std::string_view::npos ? end : end - pos);
    const auto pid_at = line.find(" pid=");
    const auto exe_at = line.find(" exe=");
    if (pid_at == std::string_view::npos || exe_at == std::string_view::npos) continue;
    const auto digits = line.substr(pid_at + 5, line.find(' ', pid_at + 5) - pid_at - 5);
    uint64_t pid = 0;
    if (digits.empty() || digits.size() > 10) continue;
    bool valid = true;
    for (const char digit : digits) {
      if (digit < '0' || digit > '9') { valid = false; break; }
      pid = pid * 10 + static_cast<uint64_t>(digit - '0');
    }
    if (!valid) continue;
    auto exe = line.substr(exe_at + 5);
    if (exe.ends_with('\r')) exe.remove_suffix(1);
    if (!sections.empty()) sections.back().end = pos;
    sections.push_back({pos, text.size(), pid, exe});
  }
  if (sections.empty()) return {};
  for (size_t i = sections.size(); i-- > 0;) {
    const auto& section = sections[i];
    if (section.pid != process.pid || section.exe != filename) continue;
    size_t begin = section.begin;
    if (i != 0 && sections[i - 1].exe == filename) {
      const auto prev = sections[i - 1];
      const std::string marker = "[unclean] prev_pid=" + std::to_string(prev.pid) + " ";
      const auto previous = text.substr(prev.begin, prev.end - prev.begin);
      bool crashed = false;
      for (size_t pos = 0; (pos = previous.find("[crash] ", pos)) != std::string_view::npos; ++pos) {
        auto line = previous.substr(pos);
        line = line.substr(0, line.find('\n'));
        if (Token(line, "pid", prev.pid)) { crashed = true; break; }
      }
      if (previous.find(marker) != std::string_view::npos || crashed) begin = prev.begin;
    }
    return std::string(text.substr(begin, section.end - begin));
  }
  return {};
}

inline Collected Collect(const Request& request) {
  Collected output;
  AppendOwner(&output, {request.base}, request.output, request, false);
  if (request.carrier) AppendOwner(&output, SourceBases(request), request.game, request, true);
  const char* owner = request.carrier ? "carrier" : "game";
  const auto entry = std::string("logs/") + owner + "/RenoDX-DLSS5-crash.log";
  if (request.lastgasp_path.empty()) {
    output.items.push_back(Missing("Crash log (NR Nexus)", entry, owner, "not_generated"));
  } else {
    auto file = ReadText(request.lastgasp_path);
    if (file.meta.availability == "available") {
      const bool time_matches = !request.output.created || file.meta.modified_filetime >= request.output.created;
      std::string selected;
      if (time_matches && file.meta.truncated) {
        // A section must not span the omitted middle: its missing boundary
        // might belong to another game. Prefer the intact recent tail.
        const auto marker = file.text.find("[omitted ");
        if (marker != std::string::npos) {
          const auto end = file.text.find('\n', marker);
          if (end != std::string::npos) selected = CurrentCrashSection(std::string_view(file.text).substr(end + 1), request.output);
          if (selected.empty()) selected = CurrentCrashSection(std::string_view(file.text).substr(0, marker), request.output);
        }
      } else if (time_matches) {
        selected = CurrentCrashSection(file.text, request.output);
      }
      file.meta.truncated |= selected.size() != file.text.size();
      file.text = selected;
      if (file.text.empty()) file.meta.availability = "no_matching_current_session";
      // A non-current section is never copied. Current/related historical
      // sections lack per-section dates, even when the open path is known.
    }
    output.items.push_back(MakeEvidence("Crash log (NR Nexus)", entry, std::move(file), owner,
        "current_pid_same_exe_and_related_unclean_date_unavailable"));
  }
  return output;
}

// Bind the stored values to the very same captured INI that appears in the
// review, not another host-cache read after the snapshot. A truncated or
// missing INI cannot establish absence of a stored field.
inline void AppendStoredConfig(nlohmann::json* document, const Collected& collected, bool carrier) {
  const char* owner = carrier ? "carrier" : "game";
  const auto entry = std::string("logs/") + owner + "/ReShade.ini";
  const auto found = std::ranges::find_if(collected.items, [&](const auto& item) { return item.entry == entry; });
  if (found == collected.items.end() || found->meta.availability != "available" || found->meta.truncated) {
    (*document)["stored_basis"] = "unavailable_or_truncated_owner_ini";
    return;
  }
  (*document)["stored_basis"] = "same_captured_owner_ini_as_review";
  (*document)["stored_captured_filetime_utc"] = found->meta.captured_filetime;
  auto& fields = (*document)["fields"];
  if (!fields.is_object()) return;
  const auto trim = [](std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return std::string_view{};
    return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
  };
  bool section = false;
  auto text = std::string_view(found->text);
  if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
  while (!text.empty()) {
    const auto end = text.find('\n');
    const auto line = trim(text.substr(0, end));
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    if (line.empty() || line.front() == ';' || line.front() == '#') continue;
    if (line.front() == '[' && line.back() == ']') {
      section = line == "[RenoDX.DLSS5]";
      continue;
    }
    if (!section) continue;
    const auto equal = line.find('=');
    if (equal == std::string_view::npos) continue;
    const auto key = std::string(trim(line.substr(0, equal)));
    auto field = fields.find(key);
    if (field != fields.end()) (*field)["stored_request"] = std::string(trim(line.substr(equal + 1)));
  }
}

inline nlohmann::json MetadataJson(const Metadata& metadata) {
  return {{"owner", metadata.owner}, {"availability", metadata.availability}, {"session", metadata.session},
          {"original_bytes", metadata.original_bytes}, {"captured_filetime_utc", metadata.captured_filetime},
          {"modified_filetime_utc", metadata.modified_filetime}, {"truncated", metadata.truncated}};
}

}  // namespace renodx::addons::dlss5::report::capture
