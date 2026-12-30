/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "ui/monitor_layout.hpp"

template <typename Check>
void RunMonitorLayoutCases(const Check& check) {
  namespace ml = renodx::addons::dlss5::ui::monitor_layout;
  auto layout = ml::MakeLayout("sample", "Test", {"fps", "fg", "pcl", "low", "p99", "power"});
  check(ml::Valid(layout) && layout.columns == 3 && layout.rows == 2 && layout.cards.size() == 6,
        "six independent cards fill the default grid");
  auto draft = ml::Draft{.layout = layout};
  const auto original = ml::Encode(layout);
  auto first_id = draft.layout.cards[0].id;
  auto second_id = draft.layout.cards[1].id;
  auto third_id = draft.layout.cards[2].id;
  const auto original_first = ml::Find(&draft.layout, first_id)->rect;
  const auto original_second = ml::Find(&draft.layout, second_id)->rect;
  const auto original_third = ml::Find(&draft.layout, third_id)->rect;
  check(ml::Place(&draft.layout, first_id, original_second), "equal-sized collision swaps cards");
  check(ml::Find(&draft.layout, second_id)->rect == original_first
            && ml::Find(&draft.layout, third_id)->rect == original_third,
        "swap leaves uninvolved card in place");
  auto before_failure = ml::Encode(draft.layout);
  check(!ml::Place(&draft.layout, first_id, {.col = 0, .row = 0, .width = 3, .height = 2})
            && ml::Encode(draft.layout) == before_failure,
        "resize with no available room leaves draft unchanged");
  check(ml::Place(&draft.layout, first_id, {.col = 0, .row = 0, .width = 2, .height = 1}, true)
            && ml::Valid(draft.layout) && draft.layout.rows >= 3,
        "explicit grow permits displacement and retains all cards");
  ml::Find(&draft.layout, first_id)->display_name = "功耗 / café";
  ml::Find(&draft.layout, first_id)->hide_name = true;
  const auto saved_rect = ml::Find(&draft.layout, first_id)->rect;
  check(ml::Remove(&draft, first_id) && ml::Add(&draft, "fps"), "remove and reselect within draft");
  const auto* restored = ml::Find(draft.layout, first_id);
  check(restored && restored->rect == saved_rect && restored->display_name == "功耗 / café" && restored->hide_name,
        "reselect preserves identity, position, span and custom name when space is free");
  ml::Find(&draft.layout, first_id)->ResetLabel();
  check(!ml::Find(&draft.layout, first_id)->display_name && !ml::Find(&draft.layout, first_id)->hide_name,
        "reset name also restores name visibility");
  check(!ml::Add(&draft, "fps"), "default add offers each metric once");
  check(ml::ResizeGrid(&draft.layout, 5, 1) && ml::Valid(draft.layout)
            && draft.layout.cards.size() == layout.cards.size() && draft.layout.columns == 5,
        "grid change retains every card and expands required rows");
  check(ml::Encode(layout) == original, "cancelled draft does not mutate saved layout");

  auto empty = ml::MakeLayout("empty", "Empty", {});
  check(ml::Valid(empty) && empty.cards.empty(), "empty is a valid saved layout");
  check(ml::ResizeGrid(&empty, std::numeric_limits<int>::max(), std::numeric_limits<int>::max())
            && ml::FirstFit(empty, 1, 1) == ml::Rect{},
        "sparse grid uses integer coordinate bounds, not an artificial size maximum");
  check(!ml::Place(&draft.layout, first_id, {.col = std::numeric_limits<int>::max(), .row = 0}),
        "overflowing rectangle rejected in widened arithmetic");

  auto saved = ml::Encode(draft.layout);
  saved["cards"][0]["metricId"] = "future.metric";
  saved["cards"][0]["rendererKind"] = "future.renderer";
  saved["cards"][0]["extraFutureField"] = 77;
  saved["newLayoutAttribute"] = "preserved";
  auto roundtrip = ml::Decode(saved);
  check(roundtrip && ml::Encode(*roundtrip) == saved, "unknown metric, renderer and schema extension round trip");
  ml::Document document;
  document.raw["layouts"].push_back(saved);
  auto unknown = ml::Json{{"id", "unknown"}, {"version", 27}, {"payload", "future"}};
  auto damaged = ml::Json{{"id", "damaged"}, {"version", 1}, {"columns", -2}};
  document.raw["layouts"].push_back(unknown);
  document.raw["layouts"].push_back(damaged);
  auto next = document.Upsert(empty);
  check(next && next->raw["layouts"][1] == unknown && next->raw["layouts"][2] == damaged
            && next->Readable().size() == 2,
        "valid save retains unsupported and damaged records verbatim");
  empty.id = "unknown";
  check(!document.Upsert(empty) && !document.Erase("unknown"), "unsupported record cannot be overwritten");
  empty.id = "damaged";
  check(!document.Upsert(empty), "damaged record cannot be silently overwritten");
  document.raw["version"] = 27;
  check(!document.Writable() && !document.Upsert(empty), "unknown document version is preserved without write");
}