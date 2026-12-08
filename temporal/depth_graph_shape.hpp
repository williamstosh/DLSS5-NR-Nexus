/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "../temporal_depth_policy.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

namespace depth_graph_shape {

constexpr size_t PACKED_GRAPH_BYTES = 98'919'943;

enum class Value : uint32_t {
  HEIGHT_SCALE,
  WIDTH_SCALE,
  PATCH_ROWS,
  PATCH_COLUMNS,
  PATCH_ROWS_X2,
  PATCH_COLUMNS_X2,
  PATCH_ROWS_X4,
  PATCH_COLUMNS_X4,
  HEIGHT,
  WIDTH,
  TOKEN_COUNT,
};

enum class Encoding { FLOAT32, INT64, VARINT };

struct Field {
  size_t offset;
  Value value;
  Encoding encoding;
};

// These offsets address only the packed graph checked by DepthSession's SHA-256.
// Regenerate and validate the table if the locked model changes.
constexpr std::array FIELDS{
    Field{2250, Value::HEIGHT_SCALE, Encoding::FLOAT32},
    Field{2254, Value::WIDTH_SCALE, Encoding::FLOAT32},
    Field{44763, Value::PATCH_ROWS, Encoding::INT64},
    Field{44771, Value::PATCH_COLUMNS, Encoding::INT64},
    Field{45707, Value::PATCH_ROWS, Encoding::INT64},
    Field{45715, Value::PATCH_COLUMNS, Encoding::INT64},
    Field{46661, Value::PATCH_ROWS, Encoding::INT64},
    Field{46669, Value::PATCH_COLUMNS, Encoding::INT64},
    Field{47302, Value::PATCH_ROWS, Encoding::INT64},
    Field{47310, Value::PATCH_COLUMNS, Encoding::INT64},
    Field{51166, Value::PATCH_ROWS, Encoding::INT64},
    Field{51174, Value::PATCH_COLUMNS, Encoding::INT64},
    Field{55598, Value::PATCH_ROWS_X2, Encoding::INT64},
    Field{55606, Value::PATCH_COLUMNS_X2, Encoding::INT64},
    Field{60030, Value::PATCH_ROWS_X4, Encoding::INT64},
    Field{60038, Value::PATCH_COLUMNS_X4, Encoding::INT64},
    Field{65322, Value::HEIGHT, Encoding::INT64},
    Field{65330, Value::WIDTH, Encoding::INT64},
    Field{98919814, Value::TOKEN_COUNT, Encoding::INT64},
    Field{98919874, Value::HEIGHT, Encoding::VARINT},
    Field{98919879, Value::WIDTH, Encoding::VARINT},
    Field{98919913, Value::HEIGHT, Encoding::VARINT},
    Field{98919918, Value::WIDTH, Encoding::VARINT},
};

inline bool SpecializeVerifiedGraph(std::span<uint8_t> graph, DepthModelExtent extent) {
  if (graph.size() != PACKED_GRAPH_BYTES) return false;
  const uint64_t rows = extent.height / 14;
  const uint64_t columns = extent.width / 14;
  const std::array<float, 2> positional_scales{
      static_cast<float>((static_cast<double>(rows) + 0.1) / 37.0),
      static_cast<float>((static_cast<double>(columns) + 0.1) / 37.0),
  };
  const std::array<uint64_t, static_cast<size_t>(Value::TOKEN_COUNT) + 1> values{
      0, 0, rows, columns, rows * 2, columns * 2, rows * 4, columns * 4,
      extent.height, extent.width, rows * columns + 1,
  };
  for (const auto& field : FIELDS) {
    const auto index = static_cast<size_t>(field.value);
    auto* bytes = graph.data() + field.offset;
    switch (field.encoding) {
      case Encoding::FLOAT32:
        std::memcpy(bytes, &positional_scales[index], sizeof(float));
        break;
      case Encoding::INT64:
        std::memcpy(bytes, &values[index], sizeof(uint64_t));
        break;
      case Encoding::VARINT:
        // All supported sizes fit the original two-byte protobuf field.
        bytes[0] = static_cast<uint8_t>((values[index] & 0x7f) | 0x80);
        bytes[1] = static_cast<uint8_t>(values[index] >> 7);
        break;
    }
  }
  return true;
}

}  // namespace depth_graph_shape

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
