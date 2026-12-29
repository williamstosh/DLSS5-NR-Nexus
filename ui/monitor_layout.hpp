/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../preset_store.hpp"

namespace renodx::addons::dlss5::ui::monitor_layout {

using Json = presets::Json;
inline constexpr int kVersion = 1;

struct Rect {
  int col = 0;
  int row = 0;
  int width = 1;
  int height = 1;
  bool operator==(const Rect&) const = default;
  [[nodiscard]] int64_t Right() const { return int64_t(col) + width; }
  [[nodiscard]] int64_t Bottom() const { return int64_t(row) + height; }
  [[nodiscard]] bool Positive() const {
    return col >= 0 && row >= 0 && width > 0 && height > 0
        && Right() <= std::numeric_limits<int>::max() && Bottom() <= std::numeric_limits<int>::max();
  }
};

struct Card {
  uint64_t id = 0;
  std::string metric;
  Rect rect;
  std::optional<std::string> display_name;
  bool hide_name = false;
  std::string renderer_kind = "value";
  Json raw = Json::object();

  void ResetLabel() {
    display_name.reset();
    hide_name = false;
  }
};

struct Layout {
  std::string id;
  std::string name;
  int columns = 3;
  int rows = 2;
  std::vector<Card> cards;
  Json appearance = Json::object();
  Json raw = Json::object();
};

inline bool Overlaps(const Rect& a, const Rect& b) {
  return a.col < b.Right() && b.col < a.Right()
      && a.row < b.Bottom() && b.row < a.Bottom();
}

inline bool Fits(const Layout& layout, const Rect& rect) {
  return rect.Positive() && rect.Right() <= layout.columns && rect.Bottom() <= layout.rows;
}

inline bool Valid(const Layout& layout) {
  if (layout.id.empty() || layout.columns < 1 || layout.rows < 1) return false;
  for (size_t i = 0; i < layout.cards.size(); ++i) {
    const auto& card = layout.cards[i];
    if (card.id == 0 || card.metric.empty() || !Fits(layout, card.rect)) return false;
    for (size_t j = 0; j < i; ++j) {
      if (card.id == layout.cards[j].id || Overlaps(card.rect, layout.cards[j].rect)) return false;
    }
  }
  return true;
}

inline Card* Find(Layout* layout, uint64_t id) {
  const auto it = std::find_if(layout->cards.begin(), layout->cards.end(),
                               [&](const Card& card) { return card.id == id; });
  return it != layout->cards.end() ? &*it : nullptr;
}

inline const Card* Find(const Layout& layout, uint64_t id) {
  const auto it = std::find_if(layout.cards.begin(), layout.cards.end(),
                               [&](const Card& card) { return card.id == id; });
  return it != layout.cards.end() ? &*it : nullptr;
}

// Sparse row-major search. A first valid row begins at zero or a blocker bottom;
// horizontal intervals skip directly to a blocker right edge. No grid-size allocation.
inline std::optional<Rect> FirstFit(const Layout& layout, int width, int height) {
  if (width < 1 || height < 1 || width > layout.columns || height > layout.rows) return {};
  std::vector<int> candidate_rows{0};
  for (const auto& card : layout.cards) {
    if (card.rect.Bottom() <= int64_t(layout.rows) - height) {
      candidate_rows.push_back(static_cast<int>(card.rect.Bottom()));
    }
  }
  std::sort(candidate_rows.begin(), candidate_rows.end());
  candidate_rows.erase(std::unique(candidate_rows.begin(), candidate_rows.end()), candidate_rows.end());
  for (int row : candidate_rows) {
    int64_t col = 0;
    while (col + width <= layout.columns) {
      Rect candidate{.col = static_cast<int>(col), .row = row, .width = width, .height = height};
      int64_t next = col;
      for (const auto& card : layout.cards) {
        if (Overlaps(candidate, card.rect)) {
          next = std::max(next, card.rect.Right());
        }
      }
      if (next == col) return candidate;
      col = next;
    }
  }
  return {};
}

// Used only in edit operations. Preserve all occupied coordinates and add rows
// only when the current sparse grid has no room.
inline bool Append(Layout* layout, Card card, bool grow) {
  if (card.rect.width < 1 || card.rect.height < 1) return false;
  auto destination = FirstFit(*layout, card.rect.width, card.rect.height);
  if (!destination && grow) {
    // Search the expanded integer coordinate space sparsely, then commit
    // only the required grid extent (not the temporary search extent).
    const int old_columns = layout->columns;
    const int old_rows = layout->rows;
    layout->columns = std::max(layout->columns, card.rect.width);
    layout->rows = std::numeric_limits<int>::max();
    destination = FirstFit(*layout, card.rect.width, card.rect.height);
    if (destination) {
      layout->rows = std::max(old_rows, static_cast<int>(destination->Bottom()));
    } else {
      layout->columns = old_columns;
      layout->rows = old_rows;
    }
  }
  if (!destination) return false;
  card.rect = *destination;
  layout->cards.push_back(std::move(card));
  return true;
}

struct Draft {
  Layout layout;
  std::vector<Card> removed;
};

inline bool Add(Draft* draft, std::string_view metric) {
  if (metric.empty()) return false;
  if (std::any_of(draft->layout.cards.begin(), draft->layout.cards.end(),
                  [&](const Card& card) { return card.metric == metric; })) return false;
  Draft next = *draft;
  auto removed = std::find_if(next.removed.begin(), next.removed.end(),
                              [&](const Card& card) { return card.metric == metric; });
  if (removed != next.removed.end()) {
    Card card = *removed;
    const bool free = Fits(next.layout, card.rect)
        && std::none_of(next.layout.cards.begin(), next.layout.cards.end(),
                        [&](const Card& other) { return Overlaps(card.rect, other.rect); });
    if (free) {
      next.layout.cards.push_back(std::move(card));
    } else if (!Append(&next.layout, std::move(card), true)) {
      return false;
    }
    next.removed.erase(removed);
  } else {
    uint64_t id = 1;
    const auto used = [&](uint64_t candidate) {
      return std::any_of(next.layout.cards.begin(), next.layout.cards.end(),
                         [&](const Card& card) { return card.id == candidate; })
          || std::any_of(next.removed.begin(), next.removed.end(),
                         [&](const Card& card) { return card.id == candidate; });
    };
    while (used(id)) {
      if (id == std::numeric_limits<uint64_t>::max()) return false;
      ++id;
    }
    if (!Append(&next.layout, Card{.id = id, .metric = std::string(metric)}, true)) return false;
  }
  *draft = std::move(next);
  return true;
}

inline bool Remove(Draft* draft, uint64_t id) {
  auto& cards = draft->layout.cards;
  const auto it = std::find_if(cards.begin(), cards.end(), [&](const Card& card) { return card.id == id; });
  if (it == cards.end()) return false;
  draft->removed.push_back(*it);
  cards.erase(it);
  return true;
}

// Move and resize share one candidate transaction. Non-colliding cards never
// move. Exact equal-sized collisions swap; other colliders reflow in list order.
inline bool Place(Layout* layout, uint64_t id, Rect target, bool grow = false) {
  if (!target.Positive()) return false;
  Layout next = *layout;
  Card* moving = Find(&next, id);
  if (moving == nullptr) return false;
  const Rect old = moving->rect;
  if (!Fits(next, target)) {
    if (!grow) return false;
    next.columns = std::max(next.columns, static_cast<int>(target.Right()));
    next.rows = std::max(next.rows, static_cast<int>(target.Bottom()));
  }
  std::vector<Card> displaced;
  for (const auto& other : next.cards) {
    if (other.id != id && Overlaps(target, other.rect)) {
      displaced.push_back(other);
    }
  }
  moving->rect = target;
  if (displaced.size() == 1 && displaced.front().rect == target
      && old.width == target.width && old.height == target.height) {
    Find(&next, displaced.front().id)->rect = old;
  } else {
    std::erase_if(next.cards, [&](const Card& card) {
      return card.id != id && Overlaps(card.rect, target);
    });
    for (auto& card : displaced) {
      if (!Append(&next, std::move(card), grow)) return false;
    }
    // Restore original list order (focus/ID order stays independent of reflow).
    for (size_t i = 0; i < layout->cards.size(); ++i) {
      const auto it = std::find_if(next.cards.begin() + i, next.cards.end(),
                                   [&](const Card& card) { return card.id == layout->cards[i].id; });
      std::iter_swap(next.cards.begin() + i, it);
    }
  }
  if (!Valid(next)) return false;
  *layout = std::move(next);
  return true;
}

// Preserve all in-range placements, then put only displaced cards into free
// positions. A shrink that cannot fit becomes an explicit grown result.
inline bool ResizeGrid(Layout* layout, int columns, int rows) {
  if (columns < 1 || rows < 1) return false;
  Layout next = *layout;
  next.columns = columns;
  next.rows = rows;
  for (const auto& card : next.cards) {
    next.columns = std::max(next.columns, card.rect.width);
    next.rows = std::max(next.rows, card.rect.height);
  }
  next.cards.clear();
  for (const Card& card : layout->cards) {
    if (Fits(next, card.rect)) {
      next.cards.push_back(card);
    }
  }
  for (const Card& card : layout->cards) {
    if (Find(&next, card.id) == nullptr && !Append(&next, card, true)) return false;
  }
  for (size_t i = 0; i < layout->cards.size(); ++i) {
    const auto it = std::find_if(next.cards.begin() + i, next.cards.end(),
                                 [&](const Card& card) { return card.id == layout->cards[i].id; });
    std::iter_swap(next.cards.begin() + i, it);
  }
  if (!Valid(next)) return false;
  *layout = std::move(next);
  return true;
}

inline Layout MakeLayout(std::string id, std::string name, const std::vector<std::string_view>& metrics) {
  Draft draft{.layout = Layout{.id = std::move(id), .name = std::move(name)}};
  for (const auto metric : metrics) {
    Add(&draft, metric);
  }
  return std::move(draft.layout);
}

inline Json Encode(const Layout& layout) {
  Json result = layout.raw;
  result["version"] = kVersion;
  result["id"] = layout.id;
  result["name"] = layout.name;
  result["columns"] = layout.columns;
  result["rows"] = layout.rows;
  result["appearance"] = layout.appearance;
  result["cards"] = Json::array();
  for (const auto& card : layout.cards) {
    Json value = card.raw;
    value["instanceId"] = card.id;
    value["metricId"] = card.metric;
    value["col"] = card.rect.col;
    value["row"] = card.rect.row;
    value["width"] = card.rect.width;
    value["height"] = card.rect.height;
    value["displayName"] = card.display_name && !card.display_name->empty() ? Json(*card.display_name) : Json(nullptr);
    value["hideName"] = card.hide_name;
    value["rendererKind"] = card.renderer_kind;
    result["cards"].push_back(std::move(value));
  }
  return result;
}

inline std::optional<Layout> Decode(const Json& record) {
  try {
    const auto integer = [](const Json& value) -> int {
      if (!value.is_number_integer()) throw std::invalid_argument("Expected integer");
      if (value.is_number_unsigned()) {
        if (value.get<uint64_t>() > uint64_t(std::numeric_limits<int>::max())) throw std::out_of_range("Integer");
      } else if (value.get<int64_t>() < std::numeric_limits<int>::min()
                 || value.get<int64_t>() > std::numeric_limits<int>::max()) {
        throw std::out_of_range("Integer");
      }
      return value.get<int>();
    };
    if (integer(record.at("version")) != kVersion || !record.at("cards").is_array()) return {};
    Layout result{.id = record.at("id").get<std::string>(),
                  .name = record.at("name").get<std::string>(),
                  .columns = integer(record.at("columns")),
                  .rows = integer(record.at("rows")),
                  .appearance = record.value("appearance", Json::object()),
                  .raw = record};
    for (const auto& input : record.at("cards")) {
      const auto& instance = input.at("instanceId");
      if (!instance.is_number_integer() || (!instance.is_number_unsigned() && instance.get<int64_t>() <= 0)) return {};
      Card card{.id = instance.get<uint64_t>(),
                .metric = input.at("metricId").get<std::string>(),
                .rect = {.col = integer(input.at("col")), .row = integer(input.at("row")),
                         .width = integer(input.at("width")), .height = integer(input.at("height"))},
                .hide_name = input.value("hideName", false),
                .renderer_kind = input.value("rendererKind", std::string("value")),
                .raw = input};
      if (input.contains("displayName") && !input["displayName"].is_null()) {
        auto label = input["displayName"].get<std::string>();
        if (!label.empty()) {
          card.display_name = std::move(label);
        }
      }
      result.cards.push_back(std::move(card));
    }
    if (Valid(result)) return result;
  } catch (const std::exception&) {
    return {};
  }
  return {};
}

struct Document {
  Json raw = {{"version", kVersion}, {"layouts", Json::array()}};

  [[nodiscard]] bool Writable() const {
    if (!raw.is_object() || !raw.contains("version") || !raw["version"].is_number_integer()
        || raw["version"] != kVersion || !raw.contains("layouts")) return false;
    return raw["layouts"].is_array();
  }
  [[nodiscard]] std::vector<Layout> Readable() const {
    std::vector<Layout> result;
    if (!Writable()) return result;
    for (const auto& record : raw["layouts"]) {
      if (auto layout = Decode(record)) {
        result.push_back(std::move(*layout));
      }
    }
    return result;
  }
  // Returns a candidate document. File worker publishes it only after the
  // established atomic write succeeds; never edit the original on failure.
  [[nodiscard]] std::optional<Document> Upsert(const Layout& layout) const {
    if (!Writable() || !Valid(layout)) return {};
    Document next = *this;
    Json& records = next.raw["layouts"];
    Json* matching = nullptr;
    for (auto& record : records) {
      if (record.is_object() && record.contains("id") && record["id"] == layout.id) {
        if (matching != nullptr || !Decode(record)) return {};
        matching = &record;
      }
    }
    if (matching != nullptr) {
      *matching = Encode(layout);
    } else {
      records.push_back(Encode(layout));
    }
    return next;
  }
  [[nodiscard]] std::optional<Document> Erase(std::string_view id) const {
    if (!Writable()) return {};
    Document next = *this;
    auto& records = next.raw["layouts"];
    size_t count = 0;
    auto matching = records.end();
    for (auto it = records.begin(); it != records.end(); ++it) {
      if (it->is_object() && it->contains("id") && (*it)["id"] == std::string(id)) {
        if (!Decode(*it)) return {};
        ++count;
        matching = it;
      }
    }
    if (count != 1) return {};
    records.erase(matching);
    return next;
  }
};

}  // namespace renodx::addons::dlss5::ui::monitor_layout