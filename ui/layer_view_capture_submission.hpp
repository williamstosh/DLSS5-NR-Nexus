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
        if (!record || !record->submitted.load() || !record->closed.load()) return false;
        // The GUI queue is not necessarily this game's submission queue.
        // Completion without reset or owner discard still permits replay into
        // the same UAV. A completed, non-replayable recording is sufficient;
        // native private lists do not require a separate intercepted Close.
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
// A real successful borrowed SDK recording. Common for original NGX and FFX
// interfaces. The caller is responsible for its existing native state
// envelope; metadata does not depend on the availability of that envelope.
inline void ObserveBorrowedDx12(ID3D12GraphicsCommandList* commands, Details details, Inputs input,
                                NativeBindingsDx12 resources,
                                const std::array<D3D12_RESOURCE_STATES, 3>& states, bool can_restore) noexcept {
  if (!ObserveWanted(details.consumer)) return;
  try {
    StampDetails(details);
    PublishDetails(details);
    if (!commands || !Wanted(details.consumer) || !can_restore) return;
    auto [ready, retired] = RecordingProof(submission::ObserveRecording(commands));
    static std::mutex mutex;
    static std::unordered_map<uintptr_t, std::unique_ptr<CaptureDx12>> captures;
    std::lock_guard lock(mutex);
    auto& capture = captures[details.device];
    if (!capture) capture = std::make_unique<CaptureDx12>();
    capture->Record(commands, details, input, resources, states, std::move(ready), std::move(retired));
  } catch (...) {}
}
} // namespace renodx::addons::dlss5::ui::layer_view
