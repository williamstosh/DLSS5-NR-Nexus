/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <detours.h>
#include <dxgi1_6.h>
#include <intrin.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <utility>

#include "../temporal_xefg_pacing_api.hpp"
#include "standalone_xefg_compatibility.hpp"
#include "standalone_xefg_physical_group.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct {

using Microsoft::WRL::ComPtr;

inline int64_t Qpc() noexcept {
  LARGE_INTEGER now{};
  return QueryPerformanceCounter(&now) ? now.QuadPart : 0;
}

struct RelaySource {
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  uint32_t present_id = 0;

  bool operator==(const RelaySource&) const = default;
};

namespace internal {

inline int64_t Frequency() noexcept {
  static const auto frequency = [] {
    LARGE_INTEGER value{};
    return QueryPerformanceFrequency(&value) ? value.QuadPart : 0;
  }();
  return frequency;
}

inline int64_t ToNs(int64_t qpc) noexcept {
  const auto frequency = Frequency();
  if (qpc <= 0 || frequency <= 0) return 0;
  // Split quotient and remainder to preserve precision on long-running systems.
  return qpc / frequency * 1'000'000'000 + qpc % frequency * 1'000'000'000 / frequency;
}

inline int64_t AsQpc(int64_t nanoseconds) noexcept {
  const auto frequency = Frequency();
  if (nanoseconds <= 0 || frequency <= 0) return 0;
  return nanoseconds / 1'000'000'000 * frequency + nanoseconds % 1'000'000'000 * frequency / 1'000'000'000;
}

template <typename T>
inline bool Read(uintptr_t address, T* result) noexcept {
  SIZE_T bytes = 0;
  return address != 0 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                                           result, sizeof(*result), &bytes) && bytes == sizeof(*result);
}

inline bool SameComObject(IUnknown* left, IUnknown* right) noexcept {
  ComPtr<IUnknown> left_id;
  ComPtr<IUnknown> right_id;
  return left != nullptr && right != nullptr && SUCCEEDED(left->QueryInterface(IID_PPV_ARGS(&left_id)))
      && SUCCEEDED(right->QueryInterface(IID_PPV_ARGS(&right_id))) && left_id != nullptr && left_id.Get() == right_id.Get();
}

// XeFG 1.3.1.78 x64, compatibility::XEFG_IMAGE. Relative call sites identify
// native frame roles. Each site is checked independently of generation edits.
inline constexpr uint32_t NATIVE_PRESENT = 0x21f730;
inline constexpr uint32_t SDK_PACE = 0x21ee30;
inline constexpr uint32_t FIRST_RETURN = 0x220db2;
inline constexpr uint32_t EXTRA_RETURN = 0x2202ed;
inline constexpr uint32_t BASE_RETURN = 0x220467;
inline constexpr uint32_t BASE_ONLY_RETURN = 0x220a57;
inline constexpr uint32_t QUEUED_PACE_RETURN = 0x220416;
inline constexpr uint32_t CONTEXT_TABLE = 0x157c3a0;
inline constexpr uint32_t CHAIN_TABLE = 0x157a980;
inline constexpr uint32_t CHAIN_GETTER = 0xf410;

enum class Role { UNKNOWN, FIRST, EXTRA, BASE };

struct Call {
  void* presenter;
  UINT sync;
  UINT flags;
  uint64_t frame;
  const DXGI_PRESENT_PARAMETERS* parameters;
  ID3D12Resource* const* resource;
  bool generated;
  uintptr_t return_address;
  uintptr_t return_slot;
};

struct Submission {
  uint64_t generation = 0;
  uint64_t batch = 0;
  Role role = Role::UNKNOWN;
  RelaySource source;
  uint32_t position = 0;
  uint32_t outputs = 0;
};

}  // namespace internal

class Controller {
 public:
  explicit Controller(uintptr_t image) noexcept : image_(image) {}

  bool Bind(void* handle, HWND window, IDXGISwapChain4* factory_chain, ID3D12CommandQueue* factory_queue,
            IDXGISwapChain4* relay_receiver = nullptr, ID3D12CommandQueue* display_queue = nullptr) {
    using internal::Read;
    if (handle == nullptr || window == nullptr || factory_chain == nullptr || factory_queue == nullptr
        || (relay_receiver == nullptr) != (display_queue == nullptr) || context_.handle != 0) return false;
    context_.handle = reinterpret_cast<uintptr_t>(handle);
    uintptr_t table = 0;
    uintptr_t getter = 0;
    if (!Read(context_.handle + 8, &context_.implementation) || !Read(context_.implementation, &table)
        || table != image_ + internal::CONTEXT_TABLE || !Read(table + 0x80, &getter) || getter != image_ + internal::CHAIN_GETTER
        || !Read(context_.implementation + 8, &context_.chain) || !Read(context_.chain, &table)
        || table != image_ + internal::CHAIN_TABLE || !Read(context_.chain + 0x120, &context_.presenter)
        || !Read(context_.chain + 0x30, &context_.native) || !Read(context_.chain + 0x28, &context_.queue)
        || !Read(context_.presenter, &context_.device) || !Live(context_.presenter)) return false;

    auto* const sdk_chain = (relay_receiver == nullptr ? factory_chain : relay_receiver);
    if (!internal::SameComObject(reinterpret_cast<ID3D12CommandQueue*>(context_.queue), factory_queue)
        || !internal::SameComObject(reinterpret_cast<IDXGISwapChain1*>(context_.native), sdk_chain)
        || factory_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || FAILED(factory_queue->GetDevice(IID_PPV_ARGS(&device_)))
        || !internal::SameComObject(reinterpret_cast<ID3D12Device*>(context_.device), device_.Get())) return false;
    if (relay_receiver != nullptr) {
      ComPtr<ID3D12Device> display_device;
      if (internal::SameComObject(relay_receiver, factory_chain) || internal::SameComObject(display_queue, factory_queue)
          || display_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
          || FAILED(display_queue->GetDevice(IID_PPV_ARGS(&display_device)))
          || !internal::SameComObject(display_device.Get(), device_.Get())) return false;
    }
    HWND actual = nullptr;
    if (FAILED(factory_chain->GetHwnd(&actual)) || actual != window) return false;
    relay_receiver_ = relay_receiver;
    bound_ = true;
    return true;
  }

  bool CanPublish(HMODULE image) const noexcept {
    std::shared_lock lock(mutex_);
    return bound_ && !retired_ && image_ == reinterpret_cast<uintptr_t>(image);
  }

  bool Owns(void* presenter) const noexcept {
    return reinterpret_cast<uintptr_t>(presenter) == context_.presenter;
  }

  const IDXGISwapChain4* RelayReceiver() const noexcept { return relay_receiver_; }

  PacingOwner ReadRelayOwner() const noexcept {
    std::shared_lock lock(mutex_);
    return relay_owner_;
  }

  void BeginApplicationSource(uint64_t epoch, uint64_t sequence, uint32_t sdk_present_id,
                              bool base_only = false, std::shared_ptr<PhysicalGroup> physical = {}) noexcept {
    std::unique_lock lock(mutex_);
    if (retired_) return;
    application_source_ = {.epoch = epoch, .sequence = sequence, .sdk_present_id = sdk_present_id,
                           .thread = GetCurrentThreadId(), .base_only = base_only, .physical = std::move(physical)};
  }

  // An empty receipt leaves the output's most recent confirmed batch intact.
  // A receipt survives a later proxy error if the actual first I was submitted.
  std::optional<PacingOwner> EndApplicationSource() noexcept {
    std::unique_lock lock(mutex_);
    if (application_source_.thread != GetCurrentThreadId()) return std::nullopt;
    return std::exchange(application_source_, {}).owner;
  }

  void Reset() noexcept {
    std::unique_lock lock(mutex_);
    ResetLocked();
  }

  bool Quiesce() noexcept { return Quiesce(true); }

  bool TryQuiesce(bool* sealed = nullptr) noexcept { return Quiesce(false, sealed); }

  // The relay holds the physical submission lock across writer transfer.
  template <typename Transfer>
  bool TryTransferRelayHandoff(Transfer&& transfer, bool nonblocking) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return false;
    } else {
      lock.lock();
    }
    if (bound_ && FAILED(device_->GetDeviceRemovedReason())) return false;
    if (!transfer()) return false;
    if (bound_ && !retired_) {
      StopAdmissionLocked();
    }
    return true;
  }

 private:
  void StopAdmissionLocked() noexcept {
    retired_ = true;
    application_source_ = {};
    relay_owner_ = PacingOwner::UNCONFIRMED;
    batch_.reset();
  }

  bool Quiesce(bool wait, bool* sealed = nullptr) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (wait) {
      lock.lock();
    } else if (!lock.try_lock()) {
      return false;
    }
    if (!bound_) return true;
    StopAdmissionLocked();
    if (sealed != nullptr) *sealed = true;
    return true;
  }

 public:
  internal::Submission Before(const internal::Call& call) {
    using namespace internal;
    std::unique_lock lock(mutex_);
    if ((call.flags & DXGI_PRESENT_TEST) != 0 || retired_) return {};
    const auto site = call.return_address - image_;
    if (!Live(reinterpret_cast<uintptr_t>(call.presenter))) {
      batch_.reset();
      return {};
    }
    const bool is_base = !call.generated && site == BASE_RETURN;
    if (site == FIRST_RETURN && call.generated) {
      uintptr_t resources = 0;
      const auto generated = FirstCount(call, &resources);
      if (generated == 0 || batch_) {
        batch_.reset();
        return {};
      }
      batch_ = Batch{.id = ++batch_serial_, .frame = call.frame, .resources = resources,
                     .count = generated + 1, .sync = call.sync, .flags = call.flags};
      const bool claimed = application_source_.thread == GetCurrentThreadId() && !application_source_.claimed;
      if (claimed) {
        application_source_.claimed = true;
        if (!application_source_.base_only) {
          batch_->source = {.epoch = application_source_.epoch, .sequence = application_source_.sequence,
                            .present_id = application_source_.sdk_present_id};
          if (application_source_.physical != nullptr && application_source_.physical->multiplier == batch_->count) {
            batch_->physical = application_source_.physical;
          }
        }
      }
      return {.generation = generation_, .batch = batch_->id, .role = Role::FIRST,
              .source = batch_->source, .position = 0, .outputs = batch_->count};
    }

    if (batch_ && call.frame == batch_->frame && call.sync == batch_->sync && call.flags == batch_->flags
        && batch_->next < batch_->count) {
      const auto position = batch_->next;
      const bool is_extra = site == EXTRA_RETURN && call.generated && position + 1 < batch_->count
          && reinterpret_cast<uintptr_t>(call.resource) == batch_->resources + position * sizeof(uintptr_t);
      if (is_extra || (is_base && position + 1 == batch_->count)) {
        ++batch_->next;
        return {.generation = generation_, .batch = batch_->id, .role = (is_extra ? Role::EXTRA : Role::BASE),
                .source = batch_->source, .position = position, .outputs = batch_->count};
      }
    }
    // A standalone B is identifiable only in a bound, synchronous B-only
    // request. A queued generated batch keeps its own source through its tail.
    const bool is_base_only = !call.generated && (site == BASE_ONLY_RETURN || is_base);
    if (is_base_only && !batch_ && (relay_receiver_ != nullptr || application_source_.physical != nullptr)
        && application_source_.base_only
        && !application_source_.claimed && application_source_.thread == GetCurrentThreadId()) {
      if (relay_receiver_ != nullptr) application_source_.claimed = true;
      return {.generation = generation_, .role = Role::BASE,
              .source = {.epoch = application_source_.epoch, .sequence = application_source_.sequence,
                         .present_id = application_source_.sdk_present_id},
              .outputs = 1};
    }
    if (is_base || batch_) batch_.reset();
    return {};
  }

  void After(const internal::Submission& submitted, int64_t returned, HRESULT result,
             int64_t entered, UINT sync, UINT flags) noexcept {
    using internal::Role;
    if (submitted.role == Role::UNKNOWN) return;
    std::unique_lock lock(mutex_);
    if (submitted.generation != generation_) return;
    if (!batch_) {
      if (result == S_OK && submitted.role == Role::BASE && submitted.outputs == 1
          && application_source_.physical != nullptr && application_source_.base_only
          && submitted.source == RelaySource{.epoch = application_source_.epoch,
              .sequence = application_source_.sequence, .present_id = application_source_.sdk_present_id}) {
        application_source_.physical->Accepted(0, returned, PacingOwner::UNCONFIRMED, entered, true, sync, flags);
      }
      return;
    }
    if (submitted.batch != batch_->id) return;
    if (submitted.role == Role::FIRST && result == S_OK) {
      batch_->accepted_owner = PacingOwner::INTEL_SDK;
      if (relay_receiver_ != nullptr) relay_owner_ = batch_->accepted_owner;
      if (application_source_.claimed && application_source_.thread == GetCurrentThreadId()) {
        application_source_.owner = batch_->accepted_owner;
      }
    }
    if (result == S_OK && batch_->physical != nullptr && submitted.source == batch_->source) {
      const auto phase = (submitted.role == Role::BASE ? 0u : submitted.position + 1);
      batch_->physical->Accepted(phase, returned, batch_->accepted_owner, entered, true, sync, flags);
    }
    if (result != S_OK || submitted.role == Role::BASE) batch_.reset();
  }

 private:
  struct Context {
    uintptr_t handle = 0;
    uintptr_t implementation = 0;
    uintptr_t chain = 0;
    uintptr_t presenter = 0;
    uintptr_t native = 0;
    uintptr_t queue = 0;
    uintptr_t device = 0;
  };

  struct Batch {
    uint64_t id;
    uint64_t frame;
    uintptr_t resources;
    uint32_t count;
    UINT sync;
    UINT flags;
    uint32_t next = 1;
    RelaySource source;
    std::shared_ptr<PhysicalGroup> physical;
    PacingOwner accepted_owner = PacingOwner::UNCONFIRMED;
  };

  struct ApplicationSource {
    uint64_t epoch = 0;
    uint64_t sequence = 0;
    uint32_t sdk_present_id = 0;
    DWORD thread = 0;
    bool base_only = false;
    bool claimed = false;
    std::optional<PacingOwner> owner;
    std::shared_ptr<PhysicalGroup> physical;
  };

  bool Live(uintptr_t presenter) const noexcept {
    using internal::Read;
    uint32_t magic = 0;
    uintptr_t implementation = 0;
    uintptr_t chain = 0;
    uintptr_t current_presenter = 0;
    uintptr_t native = 0;
    uintptr_t chain_native = 0;
    uintptr_t queue = 0;
    uintptr_t chain_queue = 0;
    uint8_t intel = 0;
    uint8_t hardware = 0;
    uint8_t software = 0;
    return presenter != 0 && presenter == context_.presenter
        && Read(context_.handle, &magic) && magic == 0x47466558
        && Read(context_.handle + 8, &implementation) && implementation == context_.implementation
        && Read(implementation + 8, &chain) && chain == context_.chain
        && Read(chain + 0x120, &current_presenter) && current_presenter == presenter
        && Read(chain + 0x30, &chain_native) && chain_native == context_.native
        && Read(presenter + 0x18, &native) && native == chain_native
        && Read(chain + 0x28, &chain_queue) && chain_queue == context_.queue
        && Read(presenter + 0x10, &queue) && queue == chain_queue
        && Read(presenter + 0x64, &intel) && intel == 0
        && Read(presenter + 0x340, &hardware) && hardware == 0
        && Read(presenter + 0x341, &software) && software == 1;
  }

  static uint32_t FirstCount(const internal::Call& call, uintptr_t* resources) noexcept {
    using internal::Read;
    ULONG_PTR low = 0;
    ULONG_PTR high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    const auto slot = call.return_slot;
    if ((slot & 7) != 0 || slot < low || slot >= high || high - slot < 0xf4) return 0;
    uintptr_t saved_return = 0;
    uintptr_t pair = 0;
    uintptr_t parameters = 0;
    uintptr_t first_resource = 0;
    uint64_t frame = 0;
    uint64_t count = 0;
    uint32_t presented = 0;
    uint32_t sync = 0;
    uint32_t flags = 0;
    // Attribute the SDK batch only when the intercepted arguments and its locked caller agree.
    if (!Read(slot, &saved_return) || saved_return != call.return_address
        || !Read(slot + 0xe8, &pair) || pair == 0 || !Read(slot + 0xf0, &presented) || presented != 1
        || !Read(slot + 0xd8, &frame) || frame != call.frame
        || !Read(slot + 0xe0, &parameters) || parameters != reinterpret_cast<uintptr_t>(call.parameters)
        || !Read(slot + 0xc8, &sync) || sync != call.sync || !Read(slot + 0xd0, &flags) || flags != call.flags
        || !Read(pair, resources) || *resources != reinterpret_cast<uintptr_t>(call.resource)
        || !Read(pair + 8, &count) || count == 0 || count > compatibility::MAX_INTERPOLATIONS
        || !Read(*resources, &first_resource) || first_resource == 0) return 0;
    return static_cast<uint32_t>(count);
  }

  void ResetLocked() noexcept {
    batch_.reset();
    application_source_ = {};
    relay_owner_ = PacingOwner::UNCONFIRMED;
    ++generation_;
  }

  mutable std::shared_mutex mutex_;
  const uintptr_t image_;
  Context context_;
  const IDXGISwapChain4* relay_receiver_ = nullptr;  // Borrowed from the Window through controller retirement.
  ComPtr<ID3D12Device> device_;
  std::optional<Batch> batch_;
  ApplicationSource application_source_{};
  uint64_t generation_ = 1;
  uint64_t batch_serial_ = 0;
  PacingOwner relay_owner_ = PacingOwner::UNCONFIRMED;
  bool bound_ = false;  // Immutable once published.
  bool retired_ = false;
};

namespace internal {

using NativePresent = HRESULT (*)(void*, UINT, UINT, uint64_t, const DXGI_PRESENT_PARAMETERS*,
                                  ID3D12Resource* const*, bool);
using NativePace = bool (*)(void*, const void*, uint8_t, const void*, uint32_t);

inline std::shared_mutex attach_mutex;
inline HMODULE attached_image = nullptr;
inline NativePresent original_present = nullptr;
inline NativePace original_pace = nullptr;
// A failed drain must keep the published owner alive even at process exit.
inline auto& current_controller = *new std::atomic<std::shared_ptr<Controller>>{};

struct RelayPresentScope {
  RelayPresentScope(Controller* owner, const IDXGISwapChain4* receiver, Submission submission) noexcept
      : owner(owner), receiver(receiver), submission(submission), previous(std::exchange(active, this)) {}

  ~RelayPresentScope() { active = previous; }

  static inline thread_local RelayPresentScope* active = nullptr;
  Controller* const owner;
  const IDXGISwapChain4* const receiver;
  const Submission submission;
  RelayPresentScope* const previous;
  bool submitted_to_dxgi = false;
};

__declspec(noinline) inline HRESULT HookPresent(void* presenter, UINT sync, UINT flags, uint64_t frame,
                                                const DXGI_PRESENT_PARAMETERS* parameters,
                                                ID3D12Resource* const* resource, bool generated) {
  const auto incoming_error = GetLastError();
  const Call call{.presenter = presenter, .sync = sync, .flags = flags, .frame = frame,
                  .parameters = parameters, .resource = resource, .generated = generated,
                  .return_address = reinterpret_cast<uintptr_t>(_ReturnAddress()),
                  .return_slot = reinterpret_cast<uintptr_t>(_AddressOfReturnAddress())};
  const auto owner = current_controller.load(std::memory_order_acquire);
  const bool owned = owner && owner->Owns(presenter);
  Submission submitted{};
  if (owned) {
    try {
      submitted = owner->Before(call);
    } catch (...) {
      owner->Reset();
    }
  }
  auto* const relay_owner = (owned && owner->RelayReceiver() != nullptr ? owner.get() : nullptr);
  RelayPresentScope relay_scope(relay_owner, relay_owner != nullptr ? relay_owner->RelayReceiver() : nullptr, submitted);
  const auto entered = (submitted.role != Role::UNKNOWN && relay_owner == nullptr ? Qpc() : 0);
  SetLastError(incoming_error);
  const auto result = original_present(presenter, sync, flags, frame, parameters, resource, generated);
  const auto outgoing_error = GetLastError();
  if (submitted.role != Role::UNKNOWN && !relay_scope.submitted_to_dxgi) {
    // A relay callback can return without copying or reaching physical DXGI.
    owner->After(submitted, Qpc(), relay_owner == nullptr ? result : E_UNEXPECTED, entered, sync, flags);
  }
  SetLastError(outgoing_error);
  return result;
}

__declspec(noinline) inline bool HookPace(void* presenter, const void* bundle, uint8_t first_fence,
                                         const void* summary, uint32_t index) {
  const auto incoming_error = GetLastError();
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto begin = (xefg_stage_timing::Enabled() ? Qpc() : 0);
#endif
  SetLastError(incoming_error);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto result = original_pace(presenter, bundle, first_fence, summary, index);
  if (begin != 0) {
    const auto outgoing_error = GetLastError();
    const auto end = Qpc();
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGSdkPaceSpan", TraceLoggingLevel(5),
        TraceLoggingPointer(presenter, "Presenter"), TraceLoggingPointer(bundle, "Bundle"),
        TraceLoggingUInt32(index, "SdkIndex"), TraceLoggingInt64(begin, "BeginQpc"),
        TraceLoggingInt64(end, "EndQpc"), TraceLoggingBool(result, "Result"));
    SetLastError(outgoing_error);
  }
  return result;
#else
  return original_pace(presenter, bundle, first_fence, summary, index);
#endif
}

inline bool VerifySites(HMODULE image) noexcept {
  struct Site {
    uint32_t rva;
    size_t size;
    std::string_view sha256;
  };
  constexpr std::array sites{
      Site{NATIVE_PRESENT, 32, "36CB0C7E859A03325ABB47433C3D2C57B021FD519E566341B73862A5A507C740"},
      Site{SDK_PACE, 32, "C8313468FD85E34620B4C193AA87403890B34A9E03C3B55BE6ABECCD8546E5D6"},
      Site{0x220c70, 322, "F48DFD88DBB48C7D396FE4F13A0AC61AB50FB1447F17D568660DB6AC8CA68BED"},
      Site{EXTRA_RETURN - 5, 5, "B585A29EB442CEA0C2903A30D64876CCDF642E5EAF511CBA5E2CA9DA91E3ED5D"},
      Site{BASE_RETURN - 5, 5, "8ABEC3451735F6E4C43846BD1E6CB22D6FE6953CCAA2BC04277B7EB53899EF31"},
      Site{BASE_ONLY_RETURN - 5, 5, "472CE835C7DDBC20A462A6320E5C1176EB9D1A863F287C447944FC81E31DA2CB"},
      Site{0x25c0, 5, "36AE4424862D96AD67E86EBEAA38AA78BC2A5DAC29D24CB36E12E458BEA88CD1"},
      Site{0x3100, 5, "5B31E326E811B9EB8D51A24DA5C40051172B0E68029335480AFE2CC6287A67BA"},
      Site{QUEUED_PACE_RETURN - 5, 10, "35744AD21F2E46A7962A77ADF83631B3EDB11A275469A36499FE08FF799EFEDB"},
  };
  const auto base = reinterpret_cast<uintptr_t>(image);
  for (const auto& site : sites) {
    const auto* address = reinterpret_cast<const uint8_t*>(base + site.rva);
    MEMORY_BASIC_INFORMATION region{};
    if (VirtualQuery(address, &region, sizeof(region)) != sizeof(region) || region.AllocationBase != image
        || region.Type != MEM_IMAGE || region.State != MEM_COMMIT || region.Protect != PAGE_EXECUTE_READ) return false;
    const auto offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(region.BaseAddress);
    if (offset >= region.RegionSize || site.size > region.RegionSize - offset
        || !compatibility::MatchesHash({address, site.size}, site.sha256)) return false;
  }
  return true;
}

}  // namespace internal

inline const internal::Submission* CurrentRelaySubmission(const IDXGISwapChain4* receiver) noexcept {
  const auto* scope = internal::RelayPresentScope::active;
  if (scope == nullptr || receiver == nullptr || scope->receiver != receiver || scope->submitted_to_dxgi
      || scope->submission.role == internal::Role::UNKNOWN) return nullptr;
  return &scope->submission;
}

template <typename Present>
HRESULT PresentRelay(IDXGISwapChain4* receiver, UINT sync, UINT flags, Present&& present,
                     bool require_source = false) noexcept {
  if (CurrentRelaySubmission(receiver) == nullptr) {
    return (require_source ? DXGI_ERROR_WAS_STILL_DRAWING : present());
  }
  auto* const scope = internal::RelayPresentScope::active;

  scope->submitted_to_dxgi = true;
  const auto incoming_error = GetLastError();
  const auto entered = (scope->owner != nullptr ? Qpc() : 0);
  SetLastError(incoming_error);
  const auto result = present();
  const auto outgoing_error = GetLastError();
  if (scope->owner != nullptr) {
    scope->owner->After(scope->submission, Qpc(), result, entered, sync, flags);
  }
  SetLastError(outgoing_error);
  return result;
}

// Call on the loader's exclusively admitted, compatibility-verified image
// before creating its first context. Detach after the context and proxy exit.
inline bool Attach(HMODULE image) noexcept {
  using namespace internal;
  std::unique_lock lock(attach_mutex);
  if (image == nullptr || attached_image != nullptr || !VerifySites(image)) return false;
  const auto base = reinterpret_cast<uintptr_t>(image);
  original_present = reinterpret_cast<NativePresent>(base + NATIVE_PRESENT);
  original_pace = reinterpret_cast<NativePace>(base + SDK_PACE);
  if (DetourTransactionBegin() != NO_ERROR) return false;
  if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR
      || DetourAttach(&original_present, &HookPresent) != NO_ERROR
      || DetourAttach(&original_pace, &HookPace) != NO_ERROR) {
    DetourTransactionAbort();
    return false;
  }
  if (DetourTransactionCommit() != NO_ERROR) return false;
  attached_image = image;
  return true;
}

inline bool Publish(const std::shared_ptr<Controller>& owner) noexcept {
  using namespace internal;
  std::shared_lock lock(attach_mutex);
  if (owner == nullptr || attached_image == nullptr || !owner->CanPublish(attached_image)) return false;
  std::shared_ptr<Controller> vacant;
  return current_controller.compare_exchange_strong(vacant, owner, std::memory_order_acq_rel);
}

// Call before releasing the SDK context or physical chain. Failure leaves the
// controller published and requires the caller to defer teardown.
inline bool Unpublish(const std::shared_ptr<Controller>& owner) noexcept {
  using namespace internal;
  if (owner == nullptr || !owner->Quiesce()) return false;
  auto expected = owner;
  if (current_controller.compare_exchange_strong(expected, {}, std::memory_order_acq_rel)) return true;
  return expected == nullptr;
}

inline bool Detach(HMODULE image) noexcept {
  using namespace internal;
  std::unique_lock lock(attach_mutex);
  if (attached_image != image || image == nullptr || current_controller.load(std::memory_order_acquire) != nullptr
      || DetourTransactionBegin() != NO_ERROR) return false;
  if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR
      || DetourDetach(&original_pace, &HookPace) != NO_ERROR
      || DetourDetach(&original_present, &HookPresent) != NO_ERROR) {
    DetourTransactionAbort();
    return false;
  }
  if (DetourTransactionCommit() != NO_ERROR) return false;
  attached_image = nullptr;
  return VerifySites(image);
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct
