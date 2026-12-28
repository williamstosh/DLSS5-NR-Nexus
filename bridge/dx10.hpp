/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d10_1.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "scene_legacy_dx10.hpp"

namespace renodx::addons::dlss5::bridge {

// One instance per swap chain. Serialize Present and Reset with the other
// source callbacks. Neither path takes ownership of a game back buffer.
class Dx10Source {
 public:
  enum class Policy { AUTOMATIC, RELAY };
  enum class Route { NONE, CONTEXT, KEYED_MUTEX, EVENT_QUERY };

  struct Diagnostics {
    Route route = Route::NONE;
    LUID adapter_luid{};
    HRESULT context_result = S_FALSE;
    HRESULT keyed_result = S_FALSE;
    HRESULT last_result = S_FALSE;
    uint64_t presents = 0;
    uint64_t submitted = 0;
    uint64_t busy = 0;
    uint64_t superseded = 0;
    uint64_t frames_late = 0;
    int64_t source_qpc = 0;
  };

 private:
  template <class T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  struct Slot {
    ComPtr<ID3D10Texture2D> color10;
    ComPtr<ID3D11Texture2D> color11;
    ComPtr<IDXGIKeyedMutex> writer;
    ComPtr<IDXGIKeyedMutex> reader;
    ComPtr<ID3D10Query> written;
    ComPtr<ID3D11Fence> consumed;
    uint64_t read_until = 0;
    uint64_t serial = 0;
    int64_t qpc = 0;
    legacy::SceneSlot10 scene;
  };

  Policy policy_ = Policy::AUTOMATIC;
  Diagnostics stats_{};
  D3D10_TEXTURE2D_DESC desc_{};
  ComPtr<ID3D10Device> device_;
  ComPtr<ID3D10Multithread> threading_;
  ComPtr<ID3D11DeviceContext4> context_;
  ComPtr<ID3DDeviceContextState> copy_state_;
  ComPtr<ID3D11Fence> fallback_;
  std::array<Slot, 2> slots_{};
  uint64_t retired_ = 0;

 public:
  Dx10Source() = default;
  explicit Dx10Source(Policy policy) : policy_(policy) {}
  Dx10Source(const Dx10Source&) = delete;
  Dx10Source& operator=(const Dx10Source&) = delete;
  Dx10Source(Dx10Source&&) = default;
  Dx10Source& operator=(Dx10Source&&) = default;

  Diagnostics Stats() const { return stats_; }

  void Reset() {
    // Release the borrowed context and the relay resources before the game
    // device. Dropping a proxy's final reference may itself fire callbacks.
    static_cast<void>(std::exchange(*this, Dx10Source(policy_)));
  }

  template <class Sink, class Begin = std::nullptr_t, class Current = std::nullptr_t>
  bool Present(ID3D10Texture2D* back_buffer, Sink* sink, Begin begin = nullptr, Current current = nullptr,
               const legacy::Frame& fields = {}) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (back_buffer == nullptr || sink == nullptr) {
      stats_.last_result = E_POINTER;
      return false;
    }

    D3D10_TEXTURE2D_DESC desc{};
    back_buffer->GetDesc(&desc);
    ComPtr<ID3D10Device> device;
    back_buffer->GetDevice(&device);
    if (!device || desc.MipLevels != 1 || desc.ArraySize != 1 || !desc.SampleDesc.Count || !desc.Width || !desc.Height) {
      stats_.last_result = E_INVALIDARG;
      return false;
    }

    ComPtr<ID3D11Texture2D> native_color;
    auto initialize = [&]() -> HRESULT {
      Reset();
      desc_ = desc;
      device_ = device;
      ComPtr<IDXGIDevice> dxgi;
      ComPtr<IDXGIAdapter> adapter;
      DXGI_ADAPTER_DESC adapter_desc{};
      auto hr = device.As(&dxgi);
      if (FAILED(hr) || FAILED(hr = dxgi->GetAdapter(&adapter)) || FAILED(hr = adapter->GetDesc(&adapter_desc))) return hr;
      stats_.adapter_luid = adapter_desc.AdapterLuid;
      if (desc.SampleDesc.Count > 1) {
        UINT support = 0;
        if (FAILED(hr = device->CheckFormatSupport(desc.Format, &support))) return hr;
        if ((support & D3D10_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE) == 0) return DXGI_ERROR_UNSUPPORTED;
      }

      const bool single_threaded = (device->GetCreationFlags() & D3D10_CREATE_DEVICE_SINGLETHREADED) != 0;
      if (!single_threaded && FAILED(hr = device.As(&threading_))) return hr;
      if (policy_ == Policy::AUTOMATIC) {
        // On the Direct3D 11.x runtime, the 10.x device can expose the same
        // queue and resource via QI. The 11 copy methods are disabled until
        // we explicitly change emulation state, even when QI succeeded.
        ComPtr<ID3D11Device5> native;
        if (SUCCEEDED(hr = device.As(&native))
            && SUCCEEDED(hr = back_buffer->QueryInterface(IID_PPV_ARGS(&native_color)))) {
          ComPtr<ID3D11DeviceContext3> immediate;
          native->GetImmediateContext3(&immediate);
          if (!immediate) {
            hr = E_NOINTERFACE;
          } else if (SUCCEEDED(hr = immediate.As(&context_))) {
            // Do not raise the feature level available to the original game.
            const auto level = native->GetFeatureLevel();
            hr = native->CreateDeviceContextState(
                single_threaded ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0,
                &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &copy_state_);
          }
        }
        stats_.context_result = hr;
        if (SUCCEEDED(hr)) {
          stats_.route = Route::CONTEXT;
          return S_OK;
        }
        context_.Reset();
      }

      ComPtr<ID3D11Device> relay;
      ComPtr<ID3D11DeviceContext> immediate;
      if (FAILED(hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                        &relay, nullptr, &immediate))) return hr;
      if (FAILED(hr = immediate.As(&context_)) || FAILED(hr = relay.As(&dxgi)) || FAILED(hr = dxgi->GetAdapter(&adapter))
          || FAILED(hr = adapter->GetDesc(&adapter_desc))) return hr;
      if (adapter_desc.AdapterLuid.HighPart != stats_.adapter_luid.HighPart
          || adapter_desc.AdapterLuid.LowPart != stats_.adapter_luid.LowPart) return DXGI_ERROR_UNSUPPORTED;

      for (const bool keyed : {true, false}) {
        // A device created from a DXGI 1.0 factory can reject keyed sharing
        // even if ID3D10Device1 is available. Fall back to an event on the
        // writer and a real 11 fence on the reader.
        slots_ = {};
        if (!keyed) {
          ComPtr<ID3D11Device5> device5;
          if (FAILED(hr = relay.As(&device5))
              || FAILED(hr = device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fallback_)))) return hr;
        }
        const D3D10_TEXTURE2D_DESC shared_desc{
            .Width = desc.Width, .Height = desc.Height, .MipLevels = 1, .ArraySize = 1,
            .Format = desc.Format, .SampleDesc = {1, 0}, .Usage = D3D10_USAGE_DEFAULT,
            .BindFlags = D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE,
            .MiscFlags = static_cast<UINT>(keyed ? D3D10_RESOURCE_MISC_SHARED_KEYEDMUTEX : D3D10_RESOURCE_MISC_SHARED)};
        for (auto& slot : slots_) {
          ComPtr<IDXGIResource> resource;
          HANDLE shared = nullptr;  // KMT identity owned by the texture, not an NT handle.
          if (FAILED(hr = device->CreateTexture2D(&shared_desc, nullptr, &slot.color10))
              || FAILED(hr = slot.color10.As(&resource))
              || FAILED(hr = resource->GetSharedHandle(&shared))
              || FAILED(hr = relay->OpenSharedResource(shared, IID_PPV_ARGS(&slot.color11)))) break;
          if (keyed) {
            hr = slot.color10.As(&slot.writer);
            if (SUCCEEDED(hr)) {
              hr = slot.color11.As(&slot.reader);
            }
            break;
          }
          constexpr D3D10_QUERY_DESC write_desc{.Query = D3D10_QUERY_EVENT};
          if (FAILED(hr = device->CreateQuery(&write_desc, &slot.written))) break;
        }
        if (keyed) {
          stats_.keyed_result = hr;
        }
        if (SUCCEEDED(hr)) {
          stats_.route = (keyed ? Route::KEYED_MUTEX : Route::EVENT_QUERY);
          return S_OK;
        }
      }
      slots_ = {};
      context_.Reset();
      fallback_.Reset();
      return hr;
    };

    if (device.Get() != device_.Get() || desc.Width != desc_.Width || desc.Height != desc_.Height
        || desc.Format != desc_.Format || desc.SampleDesc.Count != desc_.SampleDesc.Count
        || desc.SampleDesc.Quality != desc_.SampleDesc.Quality) {
      stats_.last_result = initialize();
    }
    // Cache unsupported generations instead of allocating a device on every Present.
    if (stats_.route == Route::NONE) return false;
    if constexpr (!std::is_same_v<Begin, std::nullptr_t>) begin(stats_.route, now.QuadPart);
    ++stats_.presents;
    constexpr bool legacy_submit = requires(Sink& output, ID3D11DeviceContext* ctx, ID3D11Texture2D* picture,
                                            const legacy::Relay11& sample) {
      output.SubmitLegacy11(ctx, picture, int64_t{}, sample);
    };
    const auto stage = [&](Slot& slot) {
      legacy::Relay11 sample;
      ComPtr<ID3D11Device> relay;
      if constexpr (requires(Sink& output) { output.GetSceneTicket(int64_t{}); }) {
        if (fields.motion || fields.alternate_motion || fields.depth || fields.alternate_depth || fields.before_ui
            || fields.camera || fields.jitter_known || fields.jitter_declared || fields.jitter_mixed
            || fields.raster_shifted || fields.reset) {
          const auto ticket = sink->GetSceneTicket(now.QuadPart);
          if (ticket.sequence && ticket.generation) {
            sample.fields = fields;
            sample.generation = ticket.generation;
            sample.sequence = ticket.sequence;
            if (stats_.route != Route::CONTEXT) context_->GetDevice(&relay);
          }
        }
      }
      slot.scene.Write(device.Get(), relay.Get(), stats_.route == Route::KEYED_MUTEX, sample);
    };
    auto submit = [&](ID3D11DeviceContext* immediate, ID3D11Texture2D* color, uint64_t serial, int64_t qpc,
                      [[maybe_unused]] const legacy::Relay11& planes) {
      const auto send = [&] {
        if constexpr (!std::is_same_v<Current, std::nullptr_t>) {
          if (stats_.route == Route::CONTEXT) {
            if constexpr (std::is_invocable_v<Current&, ID3D11DeviceContext*, ID3D11Texture2D*, const legacy::Relay11&>) {
              return current(immediate, color, planes);
            } else {
              return current(immediate, color);
            }
          }
        }
        if constexpr (legacy_submit) {
          if (planes.sequence) return sink->SubmitLegacy11(immediate, color, qpc, planes);
        }
        return sink->Submit11(immediate, color, qpc);
      };
      if (!send()) {
        stats_.last_result = S_FALSE;
        return false;
      }
      ++stats_.submitted;
      stats_.source_qpc = qpc;
      stats_.frames_late = stats_.presents - serial;
      stats_.last_result = S_OK;
      return true;
    };
    auto fail = [&](HRESULT result) {
      Reset();
      stats_.last_result = result;
      return false;
    };

    if (stats_.route == Route::CONTEXT) {
      if (!native_color) {
        if (const auto hr = back_buffer->QueryInterface(IID_PPV_ARGS(&native_color)); FAILED(hr)) return fail(hr);
      }
      struct Restore {
        ID3D10Multithread* threading;
        ID3D11DeviceContext4* context;
        ComPtr<ID3DDeviceContextState> previous;
        ~Restore() {
          if (previous) {
            context->SwapDeviceContextState(previous.Get(), nullptr);
          }
          if (threading) {
            threading->Leave();
          }
        }
      } restore{threading_.Get(), context_.Get(), {}};
      if (threading_) {
        threading_->Enter();
      }
      // Query D3D10 resources before entering 11 emulation state.
      stage(slots_[0]);
      legacy::SceneSlot10::Access access(slots_[0].scene);
      context_->SwapDeviceContextState(copy_state_.Get(), &restore.previous);
      if (!restore.previous) {
        stats_.last_result = E_FAIL;
        return false;
      }
      return submit(context_.Get(), native_color.Get(), stats_.presents, now.QuadPart, access.planes);
    }

    Slot* writable = nullptr;
    for (auto& slot : slots_) {
      if (!slot.color10 || slot.serial != 0) continue;
      if (slot.consumed) {
        const auto completed = slot.consumed->GetCompletedValue();
        if (completed == UINT64_MAX) return fail(DXGI_ERROR_DEVICE_REMOVED);
        if (completed < slot.read_until) continue;
        slot.consumed.Reset();
      }
      if (slot.writer) {
        const auto hr = slot.writer->AcquireSync(0, 0);
        if (hr == WAIT_TIMEOUT) continue;
        if (hr != S_OK) return fail(hr);  // WAIT_ABANDONED is positive.
      }
      writable = &slot;
      break;
    }
    const bool pending = slots_[0].serial != 0 || slots_[1].serial != 0;
    if (writable) {
      if (threading_) {
        threading_->Enter();
      }
      ComPtr<ID3D10Predicate> predicate;
      BOOL predicate_value = FALSE;
      device->GetPredication(&predicate, &predicate_value);
      if (predicate) {
        device->SetPredication(nullptr, FALSE);
      }
      if (desc.SampleDesc.Count > 1) {
        device->ResolveSubresource(writable->color10.Get(), 0, back_buffer, 0, desc.Format);
      } else {
        device->CopyResource(writable->color10.Get(), back_buffer);
      }
      stage(*writable);
      if (predicate) {
        device->SetPredication(predicate.Get(), predicate_value);
      }
      if (threading_) {
        threading_->Leave();
      }
      writable->serial = stats_.presents;
      writable->qpc = now.QuadPart;
      if (writable->writer) {
        if (const auto hr = writable->writer->ReleaseSync(1); hr != S_OK) return fail(hr);
      } else {
        writable->written->End();
        device->Flush();
      }
    } else {
      ++stats_.busy;
    }

    // Only publish the latest completed copy. An unfinished query never
    // licenses a read, and a rejected submission may still have queued work.
    Slot* latest = nullptr;
    for (auto& slot : slots_) {
      if (!slot.serial) continue;
      if (slot.reader) {
        const auto hr = slot.reader->AcquireSync(1, 0);
        if (hr == WAIT_TIMEOUT) continue;
        if (hr != S_OK) return fail(hr);
        // The keyed route has one slot. Never supersede a held mutex.
        latest = &slot;
        break;
      }
      const auto hr = slot.written->GetData(nullptr, 0, D3D10_ASYNC_GETDATA_DONOTFLUSH);
      if (hr == S_FALSE) continue;
      if (hr != S_OK) return fail(hr);
      // Poll this frame immediately to start result retrieval, but keep a
      // steady one-frame pipeline if an older capture was already pending.
      // Otherwise a sporadic same-frame completion creates an output hole.
      if (&slot == writable && pending) continue;
      if (slot.serial <= retired_) {
        slot.serial = 0;
        ++stats_.superseded;
        continue;
      }
      if (latest) {
        latest->serial = 0;
        ++stats_.superseded;
      }
      latest = &slot;
      retired_ = slot.serial;
    }
    if (!latest) {
      stats_.last_result = S_FALSE;
      return false;
    }
    bool sent = false;
    try {
      legacy::SceneSlot10::Access access(latest->scene);
      sent = submit(context_.Get(), latest->color11.Get(), latest->serial, latest->qpc, access.planes);
    } catch (...) {
      if (latest->reader) {
        latest->reader->ReleaseSync(0);
      }
      Reset();
      throw;
    }
    if (latest->reader) {
      if (const auto hr = latest->reader->ReleaseSync(0); hr != S_OK) return fail(hr);
    } else {
      if constexpr (requires { sink->LastSignal11(latest->consumed.GetAddressOf(), &latest->read_until); }) {
        if (sent) {
          ComPtr<ID3D11Device> origin;
          ComPtr<ID3D11Device> expected;
          if (sink->LastSignal11(latest->consumed.GetAddressOf(), &latest->read_until)
              && latest->consumed && latest->read_until != 0 && latest->read_until != UINT64_MAX) {
            latest->consumed->GetDevice(&origin);
            context_->GetDevice(&expected);
          }
          if (!origin || origin.Get() != expected.Get()) {
            latest->consumed.Reset();
          }
        }
      }
      if (!latest->consumed) {
        latest->read_until = latest->serial;
        latest->consumed = fallback_;
        if (const auto hr = context_->Signal(fallback_.Get(), latest->read_until); FAILED(hr)) return fail(hr);
        context_->Flush();
      }
    }
    latest->serial = 0;
    return sent;
  }
};

}  // namespace renodx::addons::dlss5::bridge
