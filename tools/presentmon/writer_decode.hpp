// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#include "TraceConsumer.hpp"
#include "writer_match.hpp"

namespace nexus {
inline constexpr GUID WRITER_PROVIDER{0x493c0e7b, 0x43ae, 0x4243, {0xac, 0xf2, 0x90, 0x94, 0xd6, 0x5d, 0xac, 0xb4}};

// TraceLogging metadata identifies the event name and ordered field schema.
// Cache its validation; the fixed V1 payload is then decoded without TDH work
// for each presented image. This provider does not accept historical DEV events.
inline std::optional<WriterMarker> DecodeWriter(EVENT_RECORD* record) {
  const auto& h = record->EventHeader;
  if (h.ProviderId != WRITER_PROVIDER || h.EventDescriptor.Level != 5 || record->UserDataLength != 51) return std::nullopt;
  std::string_view schema;
  for (unsigned i = 0; i < record->ExtendedDataCount; ++i) {
    const auto& data = record->ExtendedData[i];
    if (data.ExtType == EVENT_HEADER_EXT_TYPE_EVENT_SCHEMA_TL && data.DataPtr && data.DataSize) {
      schema = {reinterpret_cast<const char*>(data.DataPtr), data.DataSize};
      break;
    }
  }
  if (schema.empty()) return std::nullopt;
  static std::map<std::string, bool, std::less<>> schemas;
  auto found = schemas.find(schema);
  if (found == schemas.end()) {
    if (schemas.size() >= 16) return std::nullopt;
    constexpr std::array<std::wstring_view, 10> names = {L"Version", L"PhysicalSwapChain", L"PresentBeginQpc",
        L"PresentEndQpc", L"HResult", L"Role", L"SourceEpoch", L"SourceSequence", L"Phase", L"Backend"};
    constexpr std::array<USHORT, 10> types = {TDH_INTYPE_UINT8, TDH_INTYPE_UINT64, TDH_INTYPE_UINT64,
        TDH_INTYPE_UINT64, TDH_INTYPE_INT32, TDH_INTYPE_UINT8, TDH_INTYPE_UINT64, TDH_INTYPE_UINT64,
        TDH_INTYPE_UINT32, TDH_INTYPE_UINT8};
    ULONG bytes = 0;
    if (TdhGetEventInformation(record, 0, nullptr, nullptr, &bytes) != ERROR_INSUFFICIENT_BUFFER) return std::nullopt;
    std::vector<BYTE> data(bytes);
    auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(data.data());
    if (TdhGetEventInformation(record, 0, nullptr, info, &bytes) != ERROR_SUCCESS) return std::nullopt;
    const auto name_offset = (info->EventNameOffset ? info->EventNameOffset : info->TaskNameOffset);
    bool valid = name_offset && std::wstring_view(reinterpret_cast<const wchar_t*>(data.data() + name_offset)) == L"PhysicalPresent"
        && info->TopLevelPropertyCount == names.size() && info->PropertyCount == names.size();
    for (unsigned i = 0; valid && i < names.size(); ++i) {
      const auto& p = info->EventPropertyInfoArray[i];
      valid = p.NameOffset && p.count == 1 && !(p.Flags & (PropertyStruct | PropertyParamCount | PropertyParamLength))
          && p.nonStructType.InType == types[i] && std::wstring_view(reinterpret_cast<const wchar_t*>(data.data() + p.NameOffset)) == names[i];
    }
    found = schemas.emplace(std::string(schema), valid).first;
  }
  if (!found->second) return std::nullopt;
  const auto* at = static_cast<const BYTE*>(record->UserData);
  const auto read = [&at]<typename T>(T* value) {
    std::memcpy(value, at, sizeof(T));
    at += sizeof(T);
  };
  WriterMarker marker{.tid = h.ThreadId};
  uint8_t version{};
  int32_t result{};
  read(&version);
  read(&marker.chain);
  read(&marker.begin);
  read(&marker.end);
  read(&result);
  read(&marker.role);
  read(&marker.epoch);
  read(&marker.sequence);
  read(&marker.phase);
  read(&marker.backend);
  if (version != 1 || result != 0 || marker.end > uint64_t(h.TimeStamp.QuadPart) || !ValidWriter(marker)) return std::nullopt;
  return marker;
}
}  // namespace nexus
