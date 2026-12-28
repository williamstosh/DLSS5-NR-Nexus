/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "protocol.hpp"

namespace renodx::addons::dlss5::bridge {

// DEV observations only. Keep the source facts separate from this
// acquisition's imports, decode result and resources passed to Present.
struct SceneDiagnostics {
  bool source_game_reset = false, source_jitter_known = false;
  bool source_other_motion = false, source_other_depth = false;
  bool motion_loaded = false, depth_loaded = false;
  bool other_motion_loaded = false, other_depth_loaded = false;
  bool imported = false, decoded = false, depth = false, hudless = false;
  bool depth_reversed = false, depth_reversed_known = false, depth_bottom_up = false, depth_flipped = false;
  bool source_jitter_declared = false, source_jitter_mixed = false;
  bool source_coverage = false, coverage_loaded = false;
};

struct AcquisitionTimes {
  int64_t source_fence_pending_qpc = 0;
  int64_t source_fence_ready_qpc = 0;
  int64_t pacing_ready_qpc = 0;
  int64_t copy_reusable_qpc = 0;
};

// CPU observations bound completion. A fence already signalled on the first
// check cannot show how long it had to wait for an output opportunity.
struct FenceObservation {
  uint64_t value = 0;
  int64_t pending = 0;
  int64_t ready = 0;

  void Pending(uint64_t expected, int64_t before) {
    value = expected;
    pending = before;
    ready = 0;
  }

  void Observe(uint64_t completed, int64_t before, int64_t after) {
    if (!value || ready || completed == UINT64_MAX) return;
    if (completed == value) ready = after;
    else if (completed < value) pending = before;
    else *this = {};  // A replaced slot cannot attest to the earlier signal.
  }

  AcquisitionTimes Times(uint64_t expected, int64_t pacing, int64_t reusable) const {
    return {value == expected ? pending : 0, value == expected ? ready : 0, pacing, reusable};
  }
};

// Owned by a single carrier loop. Destroy before unmapping Session or closing
// its inherited source handle. The writer drains accepted records on exit.
class Diagnostics {
  struct Sample {
    Frame frame;
    int64_t acquired_qpc;
    int64_t submitted_qpc;
    int64_t presented_qpc;
    bool visible;
    bool editing;
    bool redraw;
    double gpu_copy_us;
    uint64_t display_epoch;
    HRESULT present_result;
    HRESULT metadata_result;
    bool metadata_temporal;
    LONG client_width;
    LONG client_height;
    AcquisitionTimes timing;
    SceneDiagnostics scene;
    int64_t output_qpc = 0;
    uint32_t output_flags = 0;
    const char* output_phase = nullptr;
  };

  struct Queue {
    std::array<Sample, 1024> samples;
    std::atomic_uint64_t posted = 0;
    std::atomic_uint64_t dropped = 0;
    std::atomic_uint64_t consumed = 0;
    std::atomic_bool failed = false;
  };

  std::unique_ptr<Queue> queue_;
  std::jthread writer_;  // Stop and join before destroying the queue.

  static void Write(std::stop_token stop, Queue* queue, const Session* session, int64_t session_qpc, uint64_t output_window,
                    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter) noexcept {
    const auto fail = [queue] {
      queue->failed.store(true, std::memory_order_relaxed);
      OutputDebugStringA("Bridge diagnostics writer unavailable. Frame processing continues.\n");
    };
    try {
      std::wstring path(32768, L'\0');
      const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
      if (!length || length >= path.size()) return fail();
      path.resize(length);
      const auto slash = path.find_last_of(L"\\/");
      if (slash == std::wstring::npos) return fail();
      path.resize(slash + 1);
      path += L"NR-Nexus-Bridge.jsonl";
      OwnedHandle file(CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                   FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
      if (file.get() == INVALID_HANDLE_VALUE) {
        file.release();
        return fail();
      }
      BY_HANDLE_FILE_INFORMATION info{};
      if (!GetFileInformationByHandle(file.get(), &info) || info.nNumberOfLinks != 1
          || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return fail();

      const auto& route = session->route;
      // PIDs can be reused and generation numbers restart with the game.
      const auto prefix = std::format(R"({{"schema":1,"source_pid":{},"processor_pid":{},"generation":{},"session_qpc":{},)",
                                      route.source_pid, GetCurrentProcessId(), route.generation, session_qpc);
      const auto append = [&](const std::string& fields) {
        // A single append per row allows multiple generations to share the file.
        const auto line = prefix + fields + "}\n";
        DWORD written = 0;
        return WriteFile(file.get(), line.data(), static_cast<DWORD>(line.size()), &written, nullptr)
            && written == line.size();
      };
      const auto metric = [](bool known, auto value) {
        return (known ? std::format("{}", value) : std::string("null"));
      };
      const auto memory = [&](const ProcessMemory& value) {
        const bool range = (value.valid & ProcessMemory::ADDRESS_SPACE) != 0;
        const bool counters = (value.valid & ProcessMemory::COUNTERS) != 0;
        return std::format(R"({{"valid":{},"total_bytes":{},"free_bytes":{},"largest_free_bytes":{},)"
                           R"("free_regions":{},"fragmentation_permille":{},"committed_bytes":{},)"
                           R"("private_commit_bytes":{},"working_set_bytes":{}}})",
                           value.valid, metric(range, value.total_bytes), metric(range, value.free_bytes),
                           metric(range, value.largest_free_bytes), metric(range, value.free_regions),
                           metric(value.valid & ProcessMemory::FRAGMENTATION, value.fragmentation_permille),
                           metric(range, value.committed_bytes), metric(counters, value.private_commit_bytes),
                           metric(counters, value.working_set_bytes));
      };
      const auto gpu = [&](const GpuMemory& value) {
        const bool local = (value.valid & GpuMemory::LOCAL) != 0;
        const bool nonlocal = (value.valid & GpuMemory::NONLOCAL) != 0;
        return std::format(R"({{"valid":{},"local_usage":{},"local_budget":{},"nonlocal_usage":{},"nonlocal_budget":{}}})",
                           value.valid, metric(local, value.local_usage), metric(local, value.local_budget),
                           metric(nonlocal, value.nonlocal_usage), metric(nonlocal, value.nonlocal_budget));
      };
      const auto& space = route.source_space;
      if (!append(std::format(R"("type":"session","qpc":{},"frequency":{},"wire_version":{},"source_bits":{},)"
                              R"("source_window":{},"output_window":{},"laa":{},"api":{},"luid_high":{},"luid_low":{},"width":{},"height":{},)"
                              R"("output_width":{},"output_height":{},"format":{},"color":{},"has_metadata":{})",
                              Counter(), route.frequency, route.version, space.pointer_bits,
                              route.source_window, output_window,
                              metric(space.flags & AddressSpace::IMAGE_KNOWN, (space.flags & AddressSpace::LARGE_ADDRESS_AWARE) != 0),
                              static_cast<uint32_t>(route.api), route.luid.HighPart, route.luid.LowPart, route.width,
                              route.height, route.output_width, route.output_height, static_cast<uint32_t>(route.format),
                              static_cast<uint32_t>(route.color), route.has_metadata != 0))) return fail();

      const auto processor_space = CurrentAddressSpace();
      auto next_memory = (std::chrono::steady_clock::time_point::min)();
      uint64_t consumed = 0, frames_written = 0;
      for (;;) {
        const bool stopping = stop.stop_requested();
        const auto posted = queue->posted.load(std::memory_order_acquire);
        while (consumed != posted) {
          const auto& sample = queue->samples[consumed % queue->samples.size()];
          const auto& frame = sample.frame;
          if (sample.output_qpc) {
            if (!append(std::format(R"("type":"output","qpc":{},"sequence":{},"display_epoch":{},)"
                                    R"("source_window":{},"output_window":{},"flags":{},"hr":0,"phase":"{}")",
                                    sample.output_qpc, frame.sequence, sample.display_epoch,
                                    route.source_window, output_window, sample.output_flags, sample.output_phase))) return fail();
            queue->consumed.store(++consumed, std::memory_order_release);
            continue;
          }
          const auto& raw = frame.candidate;
          const auto& scene = sample.scene;
          const bool candidate = raw.texture != 0;
          if (!append(std::format(R"("type":"frame","sequence":{},"ready_value":{},"source_qpc":{},)"
                                  R"("input_qpc":{},"input_ping":{},"source_submitted_qpc":{},"acquired_qpc":{},)"
                                  R"("source_fence_pending_qpc":{},"source_fence_ready_qpc":{},"pacing_ready_qpc":{},"copy_reusable_qpc":{},)"
                                  R"("submitted_qpc":{},"presented_qpc":{},"display_epoch":{},"present_result":{},)"
                                  R"("metadata_kind":{},"metadata_result":{},"metadata_temporal":{},)"
                                  R"("mastering_max_nits":{},"client_width":{},"client_height":{},)"
                                  R"("source_depth":{},"source_depth_camera":{},"source_scene_camera":{},)"
                                  R"("source_motion_candidate":{},"source_motion_key_known":{},"source_motion_format":{},)"
                                  R"("source_motion_width":{},"source_motion_height":{},"source_motion_reference":{},)"
                                  R"("source_decoded":{},"source_decoded_reference":{},"source_jitter_known":{},"source_game_reset":{},)"
                                  R"("source_jitter_declared":{},"source_jitter_mixed":{},)"
                                  R"("source_other_motion":{},"source_other_depth":{},)"
                                  R"("source_motion_coverage":{},"carrier_coverage_loaded":{},)"
                                  R"("carrier_motion_loaded":{},"carrier_depth_loaded":{},)"
                                  R"("carrier_other_motion_loaded":{},"carrier_other_depth_loaded":{},)"
                                  R"("carrier_imported":{},"carrier_decoded":{},"carrier_depth":{},"carrier_hudless":{},)"
                                  R"("carrier_depth_raw_reversed":{},"carrier_depth_raw_known":{},"carrier_depth_raw_bottom_up":{},"carrier_depth_flipped":{},)"
                                  R"("visible":{},"editing":{},"redraw":{},"gpu_copy_us":{})",
                                  frame.sequence, frame.ready_value, metric(frame.source_qpc > 0, frame.source_qpc),
                                  metric(frame.input_qpc > 0, frame.input_qpc), frame.input_ping,
                                  metric(frame.submitted_qpc > 0, frame.submitted_qpc),
                                  metric(sample.acquired_qpc > 0, sample.acquired_qpc),
                                  metric(sample.timing.source_fence_pending_qpc > 0, sample.timing.source_fence_pending_qpc),
                                  metric(sample.timing.source_fence_ready_qpc > 0, sample.timing.source_fence_ready_qpc),
                                  metric(sample.timing.pacing_ready_qpc > 0, sample.timing.pacing_ready_qpc),
                                  metric(sample.timing.copy_reusable_qpc > 0, sample.timing.copy_reusable_qpc),
                                  metric(sample.submitted_qpc > 0, sample.submitted_qpc),
                                  metric(sample.presented_qpc > 0, sample.presented_qpc),
                                  sample.display_epoch, sample.present_result, static_cast<uint32_t>(frame.hdr.kind),
                                  sample.metadata_result, sample.metadata_temporal,
                                  metric(frame.hdr.kind == HdrMetadataKind::HDR10, frame.hdr.value.MaxMasteringLuminance),
                                  sample.client_width, sample.client_height, frame.depth.texture != 0,
                                  frame.depth.texture && static_cast<bool>(frame.depth.camera),
                                  frame.scene.camera_known || static_cast<bool>(frame.depth.camera),
                                  candidate, raw.key != 0,
                                  metric(candidate && raw.format != DXGI_FORMAT_UNKNOWN, static_cast<uint32_t>(raw.format)),
                                  metric(candidate && raw.width, raw.width), metric(candidate && raw.height, raw.height),
                                  metric(candidate, raw.reference), frame.scene.motion != 0,
                                  metric(frame.scene.motion != 0, frame.scene.reference),
                                  frame.scene.jitter_known || scene.source_jitter_known, scene.source_game_reset,
                                  scene.source_jitter_declared, scene.source_jitter_mixed,
                                  scene.source_other_motion, scene.source_other_depth,
                                  scene.source_coverage, scene.coverage_loaded,
                                  scene.motion_loaded, scene.depth_loaded, scene.other_motion_loaded, scene.other_depth_loaded,
                                  scene.imported, scene.decoded, scene.depth, scene.hudless,
                                  metric(scene.depth, scene.depth_reversed), scene.depth && scene.depth_reversed_known,
                                  metric(scene.depth, scene.depth_bottom_up), metric(scene.depth, scene.depth_flipped),
                                  sample.visible, sample.editing, sample.redraw,
                                  metric(std::isfinite(sample.gpu_copy_us) && sample.gpu_copy_us >= 0, sample.gpu_copy_us)))) {
            return fail();
          }
          ++frames_written;
          queue->consumed.store(++consumed, std::memory_order_release);
        }
        const auto now = std::chrono::steady_clock::now();
        if (stopping || now >= next_memory) {
          next_memory = now + std::chrono::seconds(2);
          const auto begin = Counter();
          const auto source = SampleProcessMemory(Inherited(route.source), space);
          const auto processor = SampleProcessMemory(GetCurrentProcess(), processor_space);
          GpuMemory source_gpu{};
          const bool uploaded = session->ReadBudget(&source_gpu) && source_gpu.pid == route.source_pid;
          const auto processor_gpu = SampleGpuMemory(adapter.Get());
          // Counters advance independently on both sides of the transport.
          // They are interval observations, not an atomic balance sheet.
          if (!append(std::format(R"("type":"memory","qpc":{},"end_qpc":{},"final":{},"source":{},"processor":{},)"
                                  R"("source_gpu":{},"processor_gpu":{},"status":{},"error":{},"attempted":{},)"
                                  R"("submitted":{},"busy":{},"replaced":{},"source_us":{},"presented":{},"superseded":{},)"
                                  R"("visible":{},"editing":{},"records_written":{},"records_dropped":{})",
                                  begin, Counter(), stopping, memory(source), memory(processor),
                                  (uploaded ? gpu(source_gpu) : "null"), gpu(processor_gpu),
                                  static_cast<LONG>(session->status), static_cast<LONG>(session->error),
                                  static_cast<uint32_t>(session->attempted), static_cast<uint32_t>(session->submitted),
                                  static_cast<uint32_t>(session->busy), static_cast<uint32_t>(session->replaced),
                                  metric(session->submitted != 0, static_cast<LONG>(session->source_us)),
                                  static_cast<uint32_t>(session->presented), static_cast<uint32_t>(session->superseded),
                                  session->visible != 0, session->editing != 0, frames_written,
                                  queue->dropped.load(std::memory_order_relaxed)))) return fail();
        }
        if (stopping) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    } catch (...) {
      fail();
    }
  }

 public:
  Diagnostics() = default;
  Diagnostics(const Diagnostics&) = delete;
  Diagnostics& operator=(const Diagnostics&) = delete;

  bool Start(const Session* session, IDXGIAdapter3* adapter, uint64_t output_window = 0) noexcept {
    wchar_t enabled[2]{};
    if (queue_ || !session
        || !session->route.source_pid || GetProcessId(Inherited(session->route.source)) != session->route.source_pid) {
      return false;
    }
    try {
      if (GetEnvironmentVariableW(L"NR_NEXUS_BRIDGE_STATS", enabled, 2) != 1 || enabled[0] != L'1') {
        // Launchers such as Steam don't inherit the test runner's environment.
        std::wstring ini(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, ini.data(), static_cast<DWORD>(ini.size()));
        if (!length || length >= ini.size()) return false;
        ini.resize(length);
        const auto slash = ini.find_last_of(L"\\/");
        if (slash == std::wstring::npos) return false;
        ini.resize(slash + 1);
        ini += L"ReShade.ini";
        if (GetPrivateProfileIntW(L"NR-Nexus-Bridge", L"Statistics", 0, ini.c_str()) != 1) return false;
      }
      auto queue = std::make_unique<Queue>();
      writer_ = std::jthread(Write, queue.get(), session, Counter(), output_window, Microsoft::WRL::ComPtr<IDXGIAdapter3>(adapter));
      queue_ = std::move(queue);
      return true;
    } catch (...) {
      return false;
    }
  }

  // Single producer. Never wait for disk, allocate, or query memory here.
  void Output(int64_t qpc, uint64_t sequence, uint64_t epoch, uint32_t flags, const char* phase) noexcept {
    Sample sample{};
    sample.frame.sequence = sequence;
    sample.display_epoch = epoch;
    sample.output_qpc = qpc;
    sample.output_flags = flags;
    sample.output_phase = phase;
    Push(sample);
  }

  void Record(const Frame& frame, int64_t acquired_qpc, int64_t submitted_qpc, int64_t presented_qpc,
              bool visible, bool editing, bool redraw, double gpu_copy_us, uint64_t display_epoch = 0,
              HRESULT present_result = S_OK, HRESULT metadata_result = S_FALSE, bool metadata_temporal = false,
              LONG client_width = 0, LONG client_height = 0, AcquisitionTimes timing = {},
              SceneDiagnostics scene = {}) noexcept {
    Push({
        .frame = frame, .acquired_qpc = acquired_qpc, .submitted_qpc = submitted_qpc, .presented_qpc = presented_qpc,
        .visible = visible, .editing = editing, .redraw = redraw, .gpu_copy_us = gpu_copy_us,
        .display_epoch = display_epoch, .present_result = present_result,
        .metadata_result = metadata_result, .metadata_temporal = metadata_temporal,
        .client_width = client_width, .client_height = client_height,
        .timing = timing, .scene = scene,
    });
  }

 private:
  void Push(const Sample& sample) noexcept {
    if (!queue_ || queue_->failed.load(std::memory_order_relaxed)) return;
    const auto posted = queue_->posted.load(std::memory_order_relaxed);
    if (posted - queue_->consumed.load(std::memory_order_acquire) >= queue_->samples.size()) {
      queue_->dropped.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    queue_->samples[posted % queue_->samples.size()] = sample;
    queue_->posted.store(posted + 1, std::memory_order_release);
  }
};

}  // namespace renodx::addons::dlss5::bridge

#endif
