/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "vfg_generator_dx12.hpp"
#include "vfg_portable_protocol.hpp"

#include <array>
#include <cwchar>
#include <limits>

namespace renodx::addons::dlss5::temporal_backend::vfg::portable {

class Handle {
 public:
  Handle() = default;
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() { Reset(); }
  void Reset() noexcept { if (value_) CloseHandle(std::exchange(value_, nullptr)); }
  HANDLE* Put() noexcept { Reset(); return &value_; }
  HANDLE Get() const noexcept { return value_; }

 private:
  HANDLE value_ = nullptr;
};

inline HRESULT LastErrorResult() noexcept {
  const auto error = GetLastError();
  return HRESULT_FROM_WIN32(error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error);
}

struct Paths {
  std::filesystem::path worker, shaders, runtime, models;
};

inline Paths InstalledPaths(const CreateInfo& create) {
  const auto sdk = create.sdk_root.lexically_normal();
  // The user can point the SDK at an existing Maxine install. Executable
  // and ORT still come from Nexus, never from the overridden model directory.
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(&InstalledPaths), &module)) return {};
  std::wstring image(32768, L'\0');
  const auto n = GetModuleFileNameW(module, image.data(), static_cast<DWORD>(image.size()));
  if (!n || n == image.size()) return {};
  image.resize(n);
  const auto path = std::filesystem::path(image);
  auto runtime = path.parent_path();
  if (_wcsicmp(path.extension().c_str(), L".dll") || _wcsicmp(runtime.filename().c_str(), L"NR-Nexus")) runtime /= L"NR-Nexus";
  auto models = sdk / L"features" / L"nvvfxvideoframegeneration" / L"bin";
  std::error_code error;
  if (!std::filesystem::is_regular_file(models / L"nvVFXVideoFrameGeneration.dll", error)) {
    models = sdk / L"nvvfx" / L"libs";
  }
  const auto package = runtime / L"vfg-portable";
  return {package / L"nexus-vfg-worker.exe", package / L"shaders", runtime, models};
}

// The child is a normal standalone program on the same adapter. Only the two
// private pipe endpoints and the reply event are inherited, even in a game
// with other inheritable files or handles open.
class Channel {
 public:
  Channel() = default;
  Channel(const Channel&) = delete;
  Channel& operator=(const Channel&) = delete;
  ~Channel() { Close(); }

  HRESULT Open(const Paths& paths) {
    if (!paths.worker.is_absolute() || !paths.runtime.is_absolute() || !paths.shaders.is_absolute()
        || !paths.models.is_absolute()) return E_INVALIDARG;
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    Handle child_read, child_write;
    if (!CreatePipe(child_read.Put(), write_.Put(), &inheritable, 4096)
        || !SetHandleInformation(write_.Get(), HANDLE_FLAG_INHERIT, 0)
        || !CreatePipe(read_.Put(), child_write.Put(), &inheritable, 4096)
        || !SetHandleInformation(read_.Get(), HANDLE_FLAG_INHERIT, 0)) return LastErrorResult();
    *ack_.Put() = CreateEventW(&inheritable, FALSE, FALSE, nullptr);
    if (!ack_.Get()) return LastErrorResult();
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (!size) return LastErrorResult();
    std::vector<std::byte> buffer(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) return LastErrorResult();
    const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>,
                          decltype(&DeleteProcThreadAttributeList)> owner(attributes, &DeleteProcThreadAttributeList);
    HANDLE list[]{child_read.Get(), child_write.Get(), ack_.Get()};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, sizeof(list), nullptr, nullptr))
      return LastErrorResult();
    const auto hex = [](HANDLE value) {
      wchar_t digits[32]{};
      swprintf_s(digits, L"%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(value)));
      return std::wstring(digits);
    };
    const auto quote = [](const std::filesystem::path& path) {
      return L"\"" + path.native() + L"\"";
    };
    std::wstring cmd = quote(paths.worker) + L" --read " + hex(child_read.Get()) + L" --write " + hex(child_write.Get())
        + L" --ack " + hex(ack_.Get()) + L" --models " + quote(paths.models) + L" --runtime " + quote(paths.runtime)
        + L" --shaders " + quote(paths.shaders);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(paths.worker.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, paths.worker.parent_path().c_str(),
                        &startup.StartupInfo, &process)) return LastErrorResult();
    CloseHandle(process.hThread);
    *child_.Put() = process.hProcess;
    return S_OK;
  }

  HRESULT Send(Request request, DWORD timeout = 5000) noexcept {
    if (!child_.Get() || FAILED(failure_)) return FAILED(failure_) ? failure_ : E_UNEXPECTED;
    request.sequence = ++sequence_;
    DWORD written = 0;
    if (!WriteFile(write_.Get(), &request, sizeof(request), &written, nullptr) || written != sizeof(request))
      return failure_ = HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE);
    // Reply before exit also counts when the child is processing CLOSE.
    HANDLE events[]{ack_.Get(), child_.Get()};
    const auto waited = WaitForMultipleObjects(2, events, FALSE, timeout);
    if (waited != WAIT_OBJECT_0)
      return failure_ = waited == WAIT_TIMEOUT ? HRESULT_FROM_WIN32(WAIT_TIMEOUT) : HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
    Reply reply{};
    DWORD size = 0, available = 0;
    if (!PeekNamedPipe(read_.Get(), nullptr, 0, nullptr, &available, nullptr) || available < sizeof(reply)
        || !ReadFile(read_.Get(), &reply, sizeof(reply), &size, nullptr) || size != sizeof(reply)
        || reply.magic != MAGIC || reply.version != VERSION || reply.sequence != request.sequence) {
      return failure_ = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    return static_cast<HRESULT>(reply.status);
  }

  HRESULT Export(ID3D12Device* device, ID3D12DeviceChild* object, uint64_t* target) const noexcept {
    Handle portable;
    const auto created = device->CreateSharedHandle(object, nullptr, GENERIC_ALL, nullptr, portable.Put());
    if (FAILED(created)) return created;
    HANDLE remote = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), portable.Get(), child_.Get(), &remote, 0, FALSE, DUPLICATE_SAME_ACCESS))
      return LastErrorResult();
    *target = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(remote));
    return S_OK;
  }

  HANDLE Process() const noexcept { return child_.Get(); }
  void Close() noexcept {
    if (!child_.Get()) return;
    if (SUCCEEDED(failure_) && WaitForSingleObject(child_.Get(), 0) == WAIT_TIMEOUT)
      (void)Send({.op = Op::CLOSE}, 1500);
    write_.Reset();
    if (WaitForSingleObject(child_.Get(), 1000) == WAIT_TIMEOUT) {
      // This handle is exclusively the process just created by Open().
      TerminateProcess(child_.Get(), ERROR_OPERATION_ABORTED);
      (void)WaitForSingleObject(child_.Get(), 1000);
    }
    child_.Reset();
  }

 private:
  Handle child_, read_, write_, ack_;
  uint32_t sequence_ = 0;
  HRESULT failure_ = S_OK;
};

// A timed-out fence registration can signal this shared event long after the
// next phase registered it. Only the requested fence value proves completion.
template <typename ReadCompleted>
inline DWORD WaitForPublishedValue(HANDLE ready, HANDLE process, uint64_t target, uint64_t& completed,
                                   ReadCompleted read_completed, DWORD timeout) noexcept {
  const auto start = GetTickCount64();
  HANDLE handles[]{ready, process};
  while (completed < target) {
    const auto elapsed = GetTickCount64() - start;
    if (elapsed >= timeout) return WAIT_TIMEOUT;
    const auto waited = WaitForMultipleObjects(2, handles, FALSE, timeout - static_cast<DWORD>(elapsed));
    completed = read_completed();
    if (completed >= target) return WAIT_OBJECT_0;
    if (waited != WAIT_OBJECT_0) return waited;
  }
  return WAIT_OBJECT_0;
}

class Client {
 public:
  Error Initialize(const CreateInfo& create, const Paths& paths) {
    if (!create.device || !create.width || !create.height || create.model < 1 || create.model > 2)
      return {Status::INVALID_ARGUMENT, "DirectML VFG geometry/model", E_INVALIDARG};
    device_ = create.device;
    D3D12_RESOURCE_DESC texture{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = create.width,
        .Height = create.height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = create.format, .SampleDesc = {1, 0}};
    device_->GetCopyableFootprints(&texture, 0, 1, 0, &footprint_, nullptr, nullptr, &bytes_);
    if (!bytes_ || bytes_ == UINT64_MAX) return {Status::INVALID_ARGUMENT, "DirectML VFG footprint", E_INVALIDARG};
    auto hr = channel_.Open(paths);
    if (FAILED(hr)) return {Status::SDK_LOAD_FAILED, "Start DirectML VFG worker", hr};
    auto make_fence = [&](internal::ComPtr<ID3D12Fence>& fence, uint64_t* remote) {
      const auto created = device_->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence));
      return FAILED(created) ? created : channel_.Export(device_.Get(), fence.Get(), remote);
    };
    const auto luid = device_->GetAdapterLuid();
    Request request{.op = Op::INIT, .a = create.width, .b = create.height, .c = static_cast<uint32_t>(create.format),
                    .d = create.model, .e = luid.LowPart, .f = static_cast<uint32_t>(luid.HighPart),
                    .z = FlowTarget(create.model, create.flow_short_side)};
    if (FAILED(hr = make_fence(input_, &request.x)) || FAILED(hr = make_fence(output_, &request.y)))
      return {Status::D3D12_FAILED, "DirectML VFG shared fences", hr};
    if (FAILED(hr = channel_.Send(request, 60000))) return {Status::MODEL_LOAD_FAILED, "Initialize DirectML VFG worker", hr};
    for (uint32_t i = 0; i < inputs_.size(); ++i) {
      if (FAILED(hr = Allocate(inputs_[i], i, Op::INPUT))) return {Status::D3D12_FAILED, "DirectML VFG input slot", hr};
    }
    *ready_.Put() = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ready_.Get()) return {Status::D3D12_FAILED, "DirectML VFG export event", LastErrorResult()};
    return {};
  }

  SlotView InputSlot(uint32_t i) const noexcept { return {i < inputs_.size() ? inputs_[i].Get() : nullptr, footprint_}; }
  SlotView OutputSlot(uint32_t i) const noexcept { return {i < outputs_.size() ? outputs_[i].Get() : nullptr, footprint_}; }
  ID3D12Fence* InputFence() const noexcept { return input_.Get(); }
  ID3D12Fence* OutputFence() const noexcept { return output_.Get(); }
  Error PrepareOutputSlot(uint32_t i) noexcept {
    if (i >= outputs_.size()) return {Status::INVALID_ARGUMENT, "DirectML VFG output slot"};
    if (outputs_[i]) return {};
    const auto hr = Allocate(outputs_[i], i, Op::OUTPUT);
    return FAILED(hr) ? Error{Status::OUTPUT_ALLOCATION_FAILED, "DirectML VFG output slot", hr} : Error{};
  }
  Error BindPair(uint32_t prev, uint32_t current, uint64_t input, uint32_t multiplier, bool reuse) noexcept {
    if (bound_ || prev == current || prev >= INPUT_SLOT_COUNT || current >= INPUT_SLOT_COUNT || !input
        || multiplier < MIN_MULTIPLIER || multiplier > MAX_MULTIPLIER)
      return {Status::INVALID_ARGUMENT, "DirectML VFG pair", E_INVALIDARG};
    const auto hr = channel_.Send({.op = Op::PAIR, .a = prev, .b = current, .c = multiplier, .d = reuse ? 1u : 0u, .x = input});
    if (FAILED(hr)) return {Status::EVALUATION_FAILED, "DirectML VFG capture", hr};
    bound_ = multiplier;
    last_phase_ = 0;
    return {};
  }
  PhaseSubmission SubmitPhase(uint32_t phase, uint32_t slot) noexcept {
    if (!bound_ || phase <= last_phase_ || phase >= bound_)
      return {.error = {Status::INVALID_ARGUMENT, "DirectML VFG phase", E_INVALIDARG}};
    if (const auto err = PrepareOutputSlot(slot); !err.Ok()) return {.error = err};
    const auto value = ++next_output_;
    const auto hr = channel_.Send({.op = Op::PHASE, .a = phase, .b = slot, .x = value});
    if (FAILED(hr)) return {.error = {Status::EVALUATION_FAILED, "DirectML VFG inference", hr}};
    last_phase_ = phase;
    return {.phase = phase, .output_slot = slot, .submitted_value = value};
  }
  Error WaitForPhaseExport(const PhaseSubmission& phase, std::chrono::steady_clock::time_point* complete,
                           uint64_t* observed_qpc) noexcept {
    if (!phase) return {Status::INVALID_STATE, "DirectML VFG output"};
    auto done = output_->GetCompletedValue();
    if (done < phase.submitted_value) {
      if (const auto hr = output_->SetEventOnCompletion(phase.submitted_value, ready_.Get()); FAILED(hr))
        return {Status::D3D12_FAILED, "DirectML VFG export event", hr};
      const auto waited = WaitForPublishedValue(ready_.Get(), channel_.Process(), phase.submitted_value, done,
                                              [&] { return output_->GetCompletedValue(); }, 5000);
      if (waited != WAIT_OBJECT_0) return {Status::OUTPUT_NOT_READY, "DirectML VFG export", waited};
    }
    if (done == UINT64_MAX) return {Status::DEVICE_REMOVED, "DirectML VFG export", device_->GetDeviceRemovedReason()};
    if (done < phase.submitted_value) return {Status::OUTPUT_NOT_READY, "DirectML VFG short export"};
    if (complete) *complete = std::chrono::steady_clock::now();
    if (observed_qpc) { LARGE_INTEGER qpc{}; QueryPerformanceCounter(&qpc); *observed_qpc = qpc.QuadPart; }
    return {};
  }
  Error EndPair() noexcept {
    if (!bound_) return {Status::INVALID_STATE, "DirectML VFG pair"};
    const auto hr = channel_.Send({.op = Op::END_PAIR});
    bound_ = last_phase_ = 0;
    return FAILED(hr) ? Error{Status::EVALUATION_FAILED, "Retire DirectML VFG pair", hr} : Error{};
  }

 private:
  HRESULT Allocate(internal::ComPtr<ID3D12Resource>& slot, uint32_t i, Op op) noexcept {
    internal::ComPtr<ID3D12Resource> resource;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes_, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    auto hr = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON,
                                              nullptr, IID_PPV_ARGS(&resource));
    if (FAILED(hr)) return hr;
    Request request{.op = op, .a = i};
    if (FAILED(hr = channel_.Export(device_.Get(), resource.Get(), &request.x)) || FAILED(hr = channel_.Send(request)))
      return hr;
    slot = std::move(resource);
    return S_OK;
  }
  internal::ComPtr<ID3D12Device> device_;
  internal::ComPtr<ID3D12Fence> input_, output_;
  std::array<internal::ComPtr<ID3D12Resource>, INPUT_SLOT_COUNT> inputs_;
  std::array<internal::ComPtr<ID3D12Resource>, OUTPUT_SLOT_COUNT> outputs_;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_{};
  uint64_t bytes_ = 0, next_output_ = 0;
  uint32_t bound_ = 0, last_phase_ = 0;
  Handle ready_;
  Channel channel_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vfg::portable
