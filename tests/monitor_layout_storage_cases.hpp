/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "ui/monitor_layout_storage.hpp"

template <typename Check>
void RunMonitorLayoutStorageCases(const Check& check) {
  namespace ml = renodx::addons::dlss5::ui::monitor_layout;
  const auto root = std::filesystem::current_path();
  const auto folder = root / L"monitor-layout-fixture";
  const auto path = folder / L"monitor-layouts.json";
  // The layout test runner owns this isolated D: directory for every run.
  const auto initial = ml::Execute({.job=ml::Job::LOAD,.path=path});
  check(initial.ok, "first layout storage load opens the real isolated user directory");
  auto layout = ml::MakeLayout("draft", "功耗 café", {"fps","fg_multiplier","board_power"});
  layout.cards.front().display_name = "A very long custom title";
  layout.cards.front().hide_name = true;
  const auto saved = ml::Execute({.job=ml::Job::SAVE_AS,.path=path,.layout=layout});
  check(saved.ok && !saved.id.empty(), "real atomic save creates a stable ID");
  if (!saved.ok || saved.id.empty()) return;
  const auto reopened = ml::Execute({.job=ml::Job::LOAD,.path=path});
  auto all = reopened.document.Readable();
  const auto it = std::ranges::find_if(all,[&](const auto& value){return value.id==saved.id;});
  check(reopened.ok && it!=all.end() && it->name==layout.name
        && it->cards.front().hide_name && it->cards.front().display_name==layout.cards.front().display_name,
        "cross-game read preserves custom UTF-8 title, hidden name and card identity");
  if(it==all.end())return;
  auto updated=*it;
  updated.name="Renamed";
  const auto replacement=ml::Execute({.job=ml::Job::SAVE,.path=path,.layout=updated});
  check(replacement.ok&&replacement.id==saved.id,"update keeps the named layout identity");
  const auto other=ml::Execute({.job=ml::Job::SAVE_AS,.path=path,.layout=layout});
  check(other.ok&&other.id!=saved.id,"Save As creates an independent layout");
  const auto erased=ml::Execute({.job=ml::Job::ERASE,.path=path,.id=saved.id});
  check(erased.ok&&!std::ranges::any_of(erased.document.Readable(),[&](const auto& value){return value.id==saved.id;})
      &&std::ranges::any_of(erased.document.Readable(),[&](const auto& value){return value.id==other.id;}),
      "explicit deletion removes only the selected named layout");
  if(other.ok){
    const auto removed=ml::Execute({.job=ml::Job::ERASE,.path=path,.id=other.id});
    check(removed.ok,"the fixture removes only the second generated layout");
  }
  const auto blocked=ml::Execute({.job=ml::Job::SAVE,.path=path,.layout=ml::Layout{}});
  check(!blocked.ok,"invalid layout write preserves the valid document");
}
