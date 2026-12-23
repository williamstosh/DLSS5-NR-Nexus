#pragma once
#include <array>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include "TraceConsumer.hpp"

namespace nexus {
enum class RecordKind { OTHER_EVENT,
                        INPUT,
                        MARKER };
struct MarkerRecord {
  RecordKind kind{};
  uint64_t marker{}, token{}, value{}, message{}, destination{};
};

// NVIDIA uses self-describing TraceLogging: many event layouts share provider ID
// and event number 0. Decode each distinct schema once, not once per frame.
inline MarkerRecord DecodeMarker(EVENT_RECORD* rec) {
  struct Field {
    unsigned offset{}, bytes{};
  };
  struct Layout {
    RecordKind kind{};
    std::array<Field, 5> fields{};
  };
  static std::map<std::string, Layout, std::less<>> schemas;
  std::string_view schema;
  for (unsigned i = 0; i < rec->ExtendedDataCount; ++i) {
    const auto& e = rec->ExtendedData[i];
    if (e.ExtType == EVENT_HEADER_EXT_TYPE_EVENT_SCHEMA_TL && e.DataPtr && e.DataSize) {
      schema = {reinterpret_cast<const char*>(e.DataPtr), e.DataSize};
      break;
    }
  }
  if (schema.empty()) {
    return {};
  }
  auto it = schemas.find(schema);
  if (it == schemas.end()) {
    if (schemas.size() >= 128) {
      return {};
    }
    Layout layout{};
    ULONG bytes = 0;
    if (TdhGetEventInformation(rec, 0, nullptr, nullptr, &bytes) != ERROR_INSUFFICIENT_BUFFER) {
      return {};
    }
    std::vector<BYTE> data(bytes);
    auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(data.data());
    if (TdhGetEventInformation(rec, 0, nullptr, info, &bytes) != ERROR_SUCCESS) {
      return {};
    }
    const auto name_offset = (info->EventNameOffset ? info->EventNameOffset : info->TaskNameOffset);
    if (!name_offset) {
      return {};
    }
    const std::wstring_view name(reinterpret_cast<wchar_t*>(data.data() + name_offset));
    if (name == L"PCLStatsInput" || name == L"ReflexStatsInput") {
      layout.kind = RecordKind::INPUT;
    }
    if (name == L"PCLStatsEvent" || name == L"ReflexStatsEvent" || name == L"PCLStatsEventV3" || name == L"ReflexStatsEventV3") {
      layout.kind = RecordKind::MARKER;
    }
    constexpr std::array<std::wstring_view, 5> names = {L"Marker", L"FrameID", L"Value", L"MsgId", L"IdThread"};
    unsigned offset = 0;
    for (unsigned i = 0; layout.kind != RecordKind::OTHER_EVENT && i < info->TopLevelPropertyCount; ++i) {
      const auto& prop = info->EventPropertyInfoArray[i];
      if (!prop.NameOffset || prop.count != 1 || (prop.Flags & (PropertyStruct | PropertyParamCount | PropertyParamLength))) {
        break;
      }
      unsigned size = 0;
      switch (prop.nonStructType.InType) {
        case TDH_INTYPE_INT8:
        case TDH_INTYPE_UINT8:    size = 1; break;
        case TDH_INTYPE_INT16:
        case TDH_INTYPE_UINT16:   size = 2; break;
        case TDH_INTYPE_INT32:
        case TDH_INTYPE_UINT32:
        case TDH_INTYPE_HEXINT32: size = 4; break;
        case TDH_INTYPE_INT64:
        case TDH_INTYPE_UINT64:
        case TDH_INTYPE_HEXINT64: size = 8; break;
        default:                  break;
      }
      if (!size) {
        break;
      }
      const std::wstring_view field(reinterpret_cast<wchar_t*>(data.data() + prop.NameOffset));
      for (unsigned j = 0; j < names.size(); ++j) {
        if (field == names[j]) {
          layout.fields[j] = {offset, size};
        }
      }
      offset += size;
    }
    it = schemas.emplace(std::string(schema), layout).first;
  }
  const auto& layout = it->second;
  if (layout.kind == RecordKind::OTHER_EVENT) {
    return {};
  }
  if (layout.kind == RecordKind::MARKER && (!layout.fields[0].bytes || !layout.fields[1].bytes)) {
    return {};
  }
  if (layout.kind == RecordKind::INPUT && !layout.fields[3].bytes && !layout.fields[4].bytes) {
    return {};
  }
  std::array<uint64_t, 5> values{};
  for (unsigned i = 0; i < values.size(); ++i) {
    const auto& f = layout.fields[i];
    if (!f.bytes) {
      continue;
    }
    if (f.offset + f.bytes > rec->UserDataLength) {
      return {};
    }
    std::memcpy(&values[i], static_cast<const BYTE*>(rec->UserData) + f.offset, f.bytes);
  }
  return {layout.kind, values[0], values[1], values[2], values[3], values[4]};
}
}  // namespace nexus
