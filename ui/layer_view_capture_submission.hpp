/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_capture_dx.hpp"
#include "../submission_tracker.hpp"

namespace renodx::addons::dlss5::ui::layer_view {
// The producer already records its real SDK use in submission_tracker.
// Restrict diagnostics to that exact recording, not another reader's use.
// No new production submission gate, queue wait or independent fence.
inline std::pair<Ready, Retired> RecordingProof(std::shared_ptr<submission::RecordingStatus> record) {
  return {
      [record](uintptr_t) {
        if (!record || !record->submitted.load() || !record->commands_closed.load()
            || !record->closed.load()) return false;
        // The GUI queue is not necessarily this game's submission queue.
        // Completion without reset still permits replay into the same UAV;
        // a private preview may be consumed only once that writer retires.
        std::lock_guard lock(submission::tracker_mutex);
        if (record->completed_healthy && record->completed_submission_count != 0) {
          return true;
        }
        const auto list = submission::tracked_lists.find(record->list);
        if (list == submission::tracked_lists.end()) return false;
        const auto generation = list->second.generations.find(record->generation);
        if (generation == list->second.generations.end() || generation->second.unreserved_submissions
            || generation->second.submissions.empty()) return false;
        for (const auto& value : generation->second.submissions) {
          if (submission::ReadSubmission(value).state != submission::SubmissionProofState::kComplete) return false;
        }
        return true;
      },
      [record] {
        if (!record || !record->closed.load()) return false;
        std::lock_guard lock(submission::tracker_mutex);
        const auto list = submission::tracked_lists.find(record->list);
        if (list == submission::tracked_lists.end()) return true;
        const auto generation = list->second.generations.find(record->generation);
        if (generation == list->second.generations.end()) return true;
        if (generation->second.unreserved_submissions) return false;
        for (const auto& value : generation->second.submissions) {
          const auto state = submission::ReadSubmission(value).state;
          if (state != submission::SubmissionProofState::kComplete && state != submission::SubmissionProofState::kDeviceRemoved) return false;
        }
        return true;
      }};
}
} // namespace renodx::addons::dlss5::ui::layer_view
