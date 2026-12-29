/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bridge/identity.hpp"
#include "presentmon_metrics.hpp"
#include "presentmon_hardware.hpp"
#include "presentmon_trace_ownership.hpp"

namespace renodx::addons::dlss5::presentmon::client {

// The collector and its trace belong to the process making the DXGI calls.
// Source identity scopes the measurement, but must never redirect that trace
// to the game's own passthrough swapchain.
struct CarrierOutput {
  uint32_t source_pid = 0, output_pid = 0;
  uint64_t source_window = 0, output_window = 0;
  uint64_t generation = 0, display_epoch = 0;
  bool operator==(const CarrierOutput&) const = default;

  static CarrierOutput Current() {
    if (!bridge::IsCarrierProcess()) return {};
    CarrierOutput output{.output_pid = GetCurrentProcessId()};
    if (const auto source = bridge::ReadSourceIdentity()) {
      output.source_pid = source->source_pid;
      output.source_window = source->source_window;
      output.output_window = source->output_window;
      output.generation = source->generation;
      if (source->sequence && source->visible && !source->editing && !source->redraw) {
        output.display_epoch = source->display_epoch;
      }
    }
    return output;
  }
};

struct Target {
  uint64_t chain = 0;
  uintptr_t hwnd = 0;
  uint64_t epoch = 0;
  bool detailed = false;
  CarrierOutput carrier;
  uint64_t adapter_luid = 0;
  bool board_power = false;
  bool SameFrameTarget(const Target& other) const noexcept {
    return chain==other.chain && hwnd==other.hwnd && epoch==other.epoch
        && detailed==other.detailed && carrier==other.carrier;
  }
  bool SamePowerTarget(const Target& other) const noexcept {
    return board_power==other.board_power && (!board_power || adapter_luid==other.adapter_luid);
  }
  bool operator==(const Target&) const = default;
};

// Source status is published by the same parser that owns metric validity.
struct Reading {
  Metrics metrics;
  bool requested = false;
  hardware::Sample board_power;
};

struct Publication {
  Reading reading;
  uint64_t records = 0;
  std::array<char, 240> rejected{};
  CarrierOutput carrier;
};

namespace internal {

struct Handle {
  HANDLE value = nullptr;
  ~Handle() { Close(); }
  void Close() {
    if (value && value != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(value, nullptr));
  }
};

struct State {
  SRWLOCK lock = SRWLOCK_INIT;
  HMODULE addon = nullptr;
  uint64_t heartbeat = 0, sequence = 0, target_begin_qpc = 0;
  bool running = false;
  Target target;
  Reading reading;
  uint64_t records = 0;
  std::array<char, 240> rejected{};
  std::atomic<uint64_t> target_revision{}, power_revision{};
};
inline State state;
inline constexpr uint64_t LEASE_MS = 5000;

// Negotiate only in the private child's environment. An old EXE ignores
// the variable, and an old client never requests the extension. No process
// probing, game/global environment modification or failed old CLI retry.
inline std::wstring CollectorEnvironment() noexcept {
  try {
    std::unique_ptr<wchar_t,decltype(&FreeEnvironmentStringsW)> block(GetEnvironmentStringsW(),FreeEnvironmentStringsW);
    if (!block) return {};
    std::wstring result;
    const std::wstring variable=std::wstring(hardware::kProtocolVariable)+L"=1";
    const std::wstring prefix=std::wstring(hardware::kProtocolVariable)+L"=";
    bool inserted=false;
    for (auto* line=block.get(); *line;) {
      const std::wstring_view entry(line);
      line+=entry.size()+1;
      if (entry.size()>=prefix.size() &&
          CompareStringOrdinal(entry.data(),static_cast<int>(prefix.size()),prefix.data(),
                               static_cast<int>(prefix.size()),TRUE)==CSTR_EQUAL) continue;
      if (!inserted && CompareStringOrdinal(entry.data(),static_cast<int>(entry.size()),
            variable.data(),static_cast<int>(variable.size()),TRUE)==CSTR_GREATER_THAN) {
        result.append(variable); result.push_back(L'\0'); inserted=true;
      }
      result.append(entry); result.push_back(L'\0');
    }
    if (!inserted) { result.append(variable); result.push_back(L'\0'); }
    result.push_back(L'\0');
    return result;
  } catch (...) { return {}; }
}

inline DWORD WINAPI Work(void* parameter) {
  const auto module = static_cast<HMODULE>(parameter);
  // Scope every C++ owner above FreeLibraryAndExitThread: it does not unwind the stack.
  try {
    const auto run = [&]() {
      struct Session {
        Handle input, output, child;
        GUID trace_id{};
        std::string line;
        uint64_t sampled = 0;
        uint64_t started = 0;
        bool failed = false, power_protocol = false, discard_power_line=false;
        uint64_t sequence = 0, begin_qpc = 0, hello_at=0, power_sent_revision=0;
        hardware::Subscription power;
        Target target;
        Aggregator metrics;
        Reading reading;
        uint64_t records = 0;
        std::array<char, 240> rejected{};

        bool Close(DWORD timeout = 100, bool final = false) {
          input.Close();
          output.Close();
          line.clear();
          if (!child.value) return true;
          if (WaitForSingleObject(child.value, timeout) != WAIT_OBJECT_0) {
            if (!final) return false;
            // The child is privately spawned. A stuck subscriber must not keep a
            // logger alive after its last owner unloads.
            if (!TerminateProcess(child.value, ERROR_CANCELLED) || WaitForSingleObject(child.value, 3000) != WAIT_OBJECT_0) return false;
          }
          ownership::Retire(GetCurrentProcessId(), GetProcessId(child.value), trace_id);
          child.Close();
          return true;
        }
        ~Session() { Close(3000, true); }
      } s;
      LARGE_INTEGER qpc_frequency{};
      QueryPerformanceFrequency(&qpc_frequency);
      for (;;) {
        AcquireSRWLockExclusive(&state.lock);
        const auto now = GetTickCount64();
        const auto target = state.target;
        const auto sequence = state.sequence;
        const auto target_begin_qpc = state.target_begin_qpc;
        const auto power_revision=state.power_revision.load(std::memory_order_relaxed);
        const bool active = state.addon == module && target.hwnd != 0 && now - state.heartbeat < LEASE_MS;
        if (!active) state.reading = {};
        ReleaseSRWLockExclusive(&state.lock);
        if (!active) break;

        if (s.sequence == sequence && s.begin_qpc != target_begin_qpc && s.child.value != nullptr && !s.failed && s.target.detailed == target.detailed) {
          // Retarget the same process feed without restarting its ETW logger. No display
          // samples survive an output/window generation change.
          s.metrics.Retarget(target.chain, target.hwnd, target_begin_qpc);
          s.begin_qpc = target_begin_qpc;
          s.target = target;
          s.sampled = 0;
        }
        if (s.sequence != sequence || !s.target.SameFrameTarget(target)) {
          // EOF can take a short while to retire the ETW session. Wait on this worker
          // for our own child only, before starting another logger for the same game.
          if (!s.Close()) continue;
          s.sequence = sequence;
          s.begin_qpc = target_begin_qpc;
          s.target = target;
          s.failed = false;
          s.power_protocol=false;
          s.discard_power_line=false;
          s.hello_at=s.power_sent_revision=0;
          s.power={};
          s.sampled = 0;
          s.started = now;
          s.records = 0;
          s.rejected = {};
          s.metrics.Reset(GetCurrentProcessId(), target.chain, target.hwnd, target_begin_qpc);
          s.reading = {.requested = true};
          std::wstring path(32768, L'\0');
          const auto n = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
          DWORD error = 0;
          if (FAILED(CoCreateGuid(&s.trace_id))) {
            error = ERROR_GEN_FAILURE;
          } else if (n == 0 || n >= path.size()) {
            error = n == 0 ? GetLastError() : ERROR_INSUFFICIENT_BUFFER;
          } else {
            path.resize(n);
            const auto exe = std::filesystem::path(path).parent_path() / L"NR-Nexus" / L"monitor" / L"nexus-presentmon.exe";
            std::wstring command = L"\"" + exe.wstring() + L"\" --pid " + std::to_wstring(GetCurrentProcessId());
            command += L" --session-id " + ownership::Token(s.trace_id);
            // The helper's own input pings do not measure the source game's
            // input-to-display latency. SDK output markers are always enabled.
            if (target.detailed && !target.carrier.output_pid) command += L" --pcl";
            SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
            Handle child_in, child_out, child_err;
            if (!CreatePipe(&child_in.value, &s.input.value, &sa, 0)
                || !SetHandleInformation(s.input.value, HANDLE_FLAG_INHERIT, 0)
                || !CreatePipe(&s.output.value, &child_out.value, &sa, 64 * 1024)
                || !SetHandleInformation(s.output.value, HANDLE_FLAG_INHERIT, 0)) {
              error = GetLastError();
            } else {
              child_err.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
              HANDLE inherited[] = {child_in.value, child_out.value, child_err.value};
              SIZE_T bytes = 0;
              InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
              std::vector<BYTE> storage(bytes);
              auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
              if (child_err.value == INVALID_HANDLE_VALUE || !InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) {
                error = GetLastError();
              } else {
                STARTUPINFOEXW startup{};
                startup.StartupInfo.cb = sizeof(startup);
                startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                startup.StartupInfo.hStdInput = child_in.value;
                startup.StartupInfo.hStdOutput = child_out.value;
                startup.StartupInfo.hStdError = child_err.value;
                startup.lpAttributeList = attributes;
                PROCESS_INFORMATION process{};
                auto environment=CollectorEnvironment();
                const DWORD flags=EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW|
                    (environment.empty()?0u:CREATE_UNICODE_ENVIRONMENT);
                if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                               inherited, sizeof(inherited), nullptr, nullptr)
                    || !CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                       flags, environment.empty()?nullptr:environment.data(),
                                       exe.parent_path().c_str(), &startup.StartupInfo, &process)) {
                  error = GetLastError();
                } else {
                  s.child.value = process.hProcess;
                  CloseHandle(process.hThread);
                }
                DeleteProcThreadAttributeList(attributes);
              }
            }
          }
          if (error != 0) {
            s.failed = true;
            s.reading.metrics = {.state = error == ERROR_ACCESS_DENIED ? SourceState::DENIED : SourceState::FAILED,
                                 .status_code = error};
            s.Close();
          }
        }

        s.target=target;
        const hardware::Request demand{power_revision,target.adapter_luid,target.board_power && target.adapter_luid!=0};
        s.power.Retarget(demand);
        if (!s.failed) {
          DWORD available = 0;
          if (!PeekNamedPipe(s.output.value, nullptr, 0, nullptr, &available, nullptr)) {
            s.failed = true;
            const auto error = GetLastError();
            LARGE_INTEGER end{};
            QueryPerformanceCounter(&end);
            const auto last = s.metrics.Snapshot(end.QuadPart, false);
            if (last.state == SourceState::DENIED || last.state == SourceState::FAILED) {
              s.reading.metrics = {.state = last.state, .status_code = last.status_code};
            } else {
              s.reading.metrics = {.state = SourceState::FAILED, .status_code = error};
            }
          } else if (available != 0) {
            std::array<char, 16384> buffer;
            DWORD size = 0;
            if (!ReadFile(s.output.value, buffer.data(), (std::min)(available, static_cast<DWORD>(buffer.size())), &size, nullptr)) {
              s.failed = true;
              s.reading.metrics = {.state = SourceState::FAILED, .status_code = GetLastError()};
            } else {
              std::string_view bytes(buffer.data(),size);
              if (s.discard_power_line) {
                const auto end=bytes.find('\n');
                if (end==bytes.npos) bytes={};
                else { bytes.remove_prefix(end+1); s.discard_power_line=false; }
              }
              if (!bytes.empty()) s.line.append(bytes);
              size_t from = 0;
              for (;;) {
                const auto nl = s.line.find('\n', from);
                if (nl == std::string::npos) break;
                const auto line = std::string_view(s.line).substr(from, nl - from);
                ++s.records;
                if (line==hardware::kCapability || (line.ends_with('\r')
                    && line.substr(0,line.size()-1)==hardware::kCapability)) {
                  s.power_protocol=true;
                } else if (line.starts_with("NPM1 HC ")) {
                  s.power.ProtocolUnavailable();
                } else if (line.starts_with("NPM1 H ")) {
                  // Damaged hardware records are local to the optional metric;
                  // old and valid P/D/TIMING records keep their own authority.
                  s.power.Submit(line);
                } else if (!s.metrics.SubmitLine(line)) {
                  // Store only the bounded numeric wire record, never an arbitrary child's text.
                  if ((line.starts_with("NPM1 P ") || line.starts_with("NPM1 D "))
                      && line.size() < s.rejected.size()
                      && line.find_first_not_of(" NPMDSUGORBH0123456789-") == std::string_view::npos) {
                    std::copy(line.begin(), line.end(), s.rejected.begin());
                  }
                  s.failed = true;
                  s.reading.metrics = {.state = SourceState::FAILED, .status_code = ERROR_INVALID_DATA};
                  break;
                } else if (line.starts_with("NPM1 HELLO ")) {
                  s.hello_at=now;
                }
                from = nl + 1;
              }
              s.line.erase(0, from);
              if (s.line.size() > 4096) {
                if (s.line.starts_with("NPM1 H ") || s.line.starts_with("NPM1 HC ")) {
                  s.power.TransportFailed();
                  s.discard_power_line=true;
                  s.line.clear();
                } else {
                  s.failed = true;
                  s.reading.metrics = {.state = SourceState::FAILED, .status_code = ERROR_INVALID_DATA};
                }
              }
            }
          }
        }
        if (!s.failed && s.power_protocol && s.power_sent_revision!=demand.revision
            && (demand.enabled || s.power_sent_revision)) {
          const auto command=hardware::RequestLine(demand);
          DWORD sent=0;
          if (!WriteFile(s.input.value,command.data(),static_cast<DWORD>(command.size()),&sent,nullptr)
              || sent!=static_cast<DWORD>(command.size())) {
            s.power.TransportFailed();
          }
          s.power_sent_revision=demand.revision;
        } else if (!s.power_protocol && s.hello_at && now-s.hello_at>=500) {
          s.power.ProtocolUnavailable();
        }
        if (s.failed && s.child.value) s.Close();

        if (now - s.sampled >= 100 || s.sampled == 0) {
          s.sampled = now;
          LARGE_INTEGER qpc{};
          QueryPerformanceCounter(&qpc);
          if (!s.failed) {
            s.reading.metrics = s.metrics.Snapshot(qpc.QuadPart, target.detailed, !target.carrier.output_pid);
            s.reading.board_power=s.power.Read(static_cast<uint64_t>(qpc.QuadPart),
                static_cast<uint64_t>(qpc_frequency.QuadPart));
            if (target.board_power && !target.adapter_luid) {
              s.reading.board_power={.revision=power_revision,.state=hardware::State::ADAPTER_UNKNOWN};
            }
          } else {
            s.reading.board_power={.revision=power_revision,.luid=target.adapter_luid,
                .state=target.board_power?hardware::State::FAILED:hardware::State::INACTIVE};
          }
          AcquireSRWLockExclusive(&state.lock);
          if (state.sequence == sequence && state.target == target && state.target_begin_qpc == target_begin_qpc) {
            state.reading = s.reading;
            state.records = s.records;
            state.rejected = s.rejected;
          }
          ReleaseSRWLockExclusive(&state.lock);
        }
        Sleep(s.failed ? 100 : 20);
      }
    };
    run();
  } catch (...) { /* The optional collector must not terminate its host. */ }
  AcquireSRWLockExclusive(&state.lock);
  state.reading = {};
  state.running = false;
  ReleaseSRWLockExclusive(&state.lock);
  FreeLibraryAndExitThread(module, 0);
}

}  // namespace internal

inline void Attach(HMODULE module) {
  AcquireSRWLockExclusive(&internal::state.lock);
  internal::state.addon = module;
  ReleaseSRWLockExclusive(&internal::state.lock);
}

inline void Stop(bool unload = false) {
  AcquireSRWLockExclusive(&internal::state.lock);
  ++internal::state.sequence;
  ++internal::state.target_revision;
  ++internal::state.power_revision;
  internal::state.target = {};
  internal::state.reading = {};
  if (unload) internal::state.addon = nullptr;
  ReleaseSRWLockExclusive(&internal::state.lock);
}

// Existing opt-in telemetry can inspect the same publication as the HUD, without
// starting collection, blocking the game, or taking a second measurement.
inline std::optional<Publication> Published() {
  auto& state = internal::state;
  if (!TryAcquireSRWLockShared(&state.lock)) return {};
  const Publication sample{state.reading, state.records, state.rejected, state.target.carrier};
  const bool current = state.running && sample.reading.requested && state.target.hwnd != 0
      && GetTickCount64() - state.heartbeat < internal::LEASE_MS;
  ReleaseSRWLockShared(&state.lock);
  if (!current || sample.carrier != CarrierOutput::Current()) return {};
  return sample;
}

inline Reading Observe(const Target& target) {
  auto& state = internal::state;
  // A busy publish must not flicker the HUD or expose a different target's last sample.
  thread_local Target previous_target;
  thread_local Reading previous;
  thread_local uint64_t read_at = 0, read_revision = 0, read_power_revision=0;
  if (target.hwnd == 0 || (target.carrier.output_pid
      && (!target.carrier.display_epoch || target.carrier.output_window != target.hwnd))) return {};
  if (!TryAcquireSRWLockExclusive(&state.lock)) {
    if (!target.SameFrameTarget(previous_target) || read_revision!=state.target_revision.load(std::memory_order_relaxed)
        || GetTickCount64()-read_at>200) return {};
    auto reading=previous;
    if (!target.SamePowerTarget(previous_target) || read_power_revision!=state.power_revision.load(std::memory_order_relaxed)) {
      reading.board_power={};
    }
    return reading;
  }
  const bool start = state.addon != nullptr && !state.running;
  const bool frame_changed=!state.target.SameFrameTarget(target)
      || GetTickCount64()-state.heartbeat>=internal::LEASE_MS;
  if (frame_changed) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    ++state.target_revision;
    state.target_begin_qpc = static_cast<uint64_t>(now.QuadPart);
    state.reading = {};
  }
  if (frame_changed || !state.target.SamePowerTarget(target)) {
    ++state.power_revision;
    state.reading.board_power={};
  }
  state.heartbeat = GetTickCount64();
  state.target = target;
  read_at = state.heartbeat;
  read_revision = state.target_revision.load(std::memory_order_relaxed);
  read_power_revision=state.power_revision.load(std::memory_order_relaxed);
  previous_target = target;
  previous = state.reading;
  const Reading reading = previous;
  if (start) state.running = true;
  ReleaseSRWLockExclusive(&state.lock);
  if (start) {
    HMODULE hold = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&internal::Work), &hold)) {
      if (const auto thread = CreateThread(nullptr, 0, internal::Work, hold, 0, nullptr)) {
        CloseHandle(thread);
        return reading;
      }
      FreeLibrary(hold);
    }
    AcquireSRWLockExclusive(&state.lock);
    state.running = false;
    ReleaseSRWLockExclusive(&state.lock);
  }
  return reading;
}

}  // namespace renodx::addons::dlss5::presentmon::client
