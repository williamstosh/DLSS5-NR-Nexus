/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d9.h>
#include <d3d9on12.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "depth_source_dx9.hpp"
#include "scene_legacy_dx9.hpp"
#include "scene_legacy_on12.hpp"

namespace renodx::addons::dlss5::bridge {

// One owner per swap chain. Reset on destroy_swapchain, including resize, before
// D3D9 Reset checks for outstanding default-pool resources. Never retain the BB.
class Dx9Source {
 public:
  enum class Path { NONE, ON12, SHARED, READBACK };

  struct Status {
    Path path = Path::NONE;
    LUID luid = {};
    HRESULT error = S_OK;
    HRESULT interop_error = S_OK;
    HRESULT lockable_error = S_OK;
    bool lockable = false;
    uint64_t no_free_slot = 0;
    uint64_t superseded = 0;
    uint64_t reused_signals = 0;
    uint64_t same_frame = 0;
    uint64_t delayed = 0;
    uint64_t early_attempts = 0;
    uint64_t early_submitted = 0;
    uint64_t finish_pending = 0;
    uint64_t next_ready = 0;
    uint64_t budget_misses = 0;
    uint64_t backoff_skips = 0;
    uint64_t recovery_eligible = 0;
    uint64_t recovery_flushes = 0;
    uint64_t recovery_ready = 0;
    uint64_t depth_captured = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t depth_pairs_forwarded = 0;
    uint64_t depth_pairs_color_accepted = 0;
#endif
    uint64_t readback_bytes = 0;
    int64_t readback_qpc = 0;
  };

  Dx9Source() = default;
  Dx9Source(const Dx9Source&) = delete;
  Dx9Source& operator=(const Dx9Source&) = delete;
  Dx9Source(Dx9Source&&) = default;
  Dx9Source& operator=(Dx9Source&&) = default;

  const Status& GetStatus() const { return status_; }
  depth9::Converter& Depth() noexcept { return depth_; }
  void Reset() { *this = Dx9Source{}; }

  template <class Sink>
  bool FinishPresent(Sink* sink) {
    if (before_present_) {
      LARGE_INTEGER now{};
      QueryPerformanceCounter(&now);
      // ReShade calls finish_present only after the real Present returns.
      // A limiter can hold that call for nearly a whole frame. Require two
      // slow intervals and forget them quickly once the game is uncapped.
      if (now.QuadPart - before_present_ >= frequency_ / 1000) {
        slow_presents_ = (std::min)(slow_presents_ + 1, 3u);
      } else if (slow_presents_) {
        --slow_presents_;
      }
      before_present_ = 0;
    }
    return Collect(sink, false);
  }

 private:
  template <class Sink>
  bool Collect(Sink* sink, bool early) {
    if (status_.path != Path::SHARED || FAILED(status_.error) || sink == nullptr) return false;
    HRESULT hr = S_OK;
    // These legacy KMT textures have no keyed mutex. Poll both sides of the
    // handoff, keeping at most the newest completed capture. Normally the
    // game's own Present flushes the event. For a throttled Present, flush
    // only the current copy once, then poll without forcing more submissions.
    Slot* latest = nullptr;
    for (auto& slot : slots_) {
      if (slot.owner == Slot::READING) {
        if (!slot.consumed) return Fail(E_ABORT);
        const auto completed = slot.consumed->GetCompletedValue();
        if (completed == UINT64_MAX) return Fail(DXGI_ERROR_DEVICE_REMOVED);
        if (completed >= slot.consumed_value) {
          slot.consumed.Reset();
          slot.owner = Slot::FREE;
        }
      } else if (slot.owner == Slot::WRITING) {
        const bool flush = early && slot.capture_qpc == current_qpc_;
        hr = slot.ready->GetData(nullptr, 0, flush ? D3DGETDATA_FLUSH : 0);
        if (poll_until_ && slot.capture_qpc == current_qpc_) {
          // One shared time budget for both callbacks. Never wait for the
          // D3D11 consumer or retry a timed-out poll in finish_present.
          while (hr == S_FALSE) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= poll_until_) break;
            for (unsigned i = 0; i < 32; ++i) {
              YieldProcessor();
            }
            hr = slot.ready->GetData(nullptr, 0, 0);
          }
          if (hr == S_OK) {
            misses_ = 0;
          } else {
            ++status_.budget_misses;
            if (++misses_ == 3) {
              // Back off for 50 ms under GPU load. A single slow burst should
              // not keep a recovered 60/120 Hz game a frame behind for long.
              resume_at_ = current_qpc_ + frequency_ / 20;
              misses_ = 0;
            }
          }
          poll_until_ = 0;
        }
        if (FAILED(hr)) return Fail(hr);
        if (slot.capture_qpc == current_qpc_) {
          if (!early && hr == S_FALSE && pending_finish_qpc_ != current_qpc_) {
            pending_finish_qpc_ = current_qpc_;
            ++status_.finish_pending;
          }
        } else if (hr == S_OK && slot.capture_qpc == pending_finish_qpc_) {
          ++status_.next_ready;
        }
        if (hr != S_OK) continue;
        slot.owner = Slot::FREE;
        if (slot.capture_qpc <= retired_qpc_) {
          ++status_.superseded;
          continue;
        }
        if (latest != nullptr) {
          ++status_.superseded;
        }
        latest = &slot;
        retired_qpc_ = slot.capture_qpc;
      }
    }
    if (latest == nullptr) return false;
    latest->owner = Slot::READING;
    // Only the EVENT's own color slot can supply a delayed plane.
    const bool paired = latest->depth.source_qpc == latest->capture_qpc && latest->plane.Owns(latest->depth);
    if (!paired) latest->depth = {};
    auto* context = context_.Get();
    auto* color = latest->color.Get();
    const auto stamp = latest->capture_qpc;
    constexpr bool has_fields = requires { sink->Submit9(context, color, stamp, latest->depth, latest->scene.ready); };
    constexpr bool has_depth = requires { sink->Submit9(context, color, stamp, latest->depth); };
    const auto submit = [&] {
      if constexpr (has_fields) {
        if (paired || latest->scene.ready.sequence) {
          return sink->Submit9(context, color, stamp, latest->depth, latest->scene.ready);
        }
      } else if constexpr (has_depth) {
        if (paired) return sink->Submit9(context, color, stamp, latest->depth);
      }
      return sink->Submit11(context, color, stamp);
    };
    const bool accepted = submit();
#if defined(NR_NEXUS_DEV_CONTROL)
    if constexpr (has_fields || has_depth) {
      status_.depth_pairs_forwarded += paired;
      status_.depth_pairs_color_accepted += paired && accepted;
    }
#endif
    if (accepted) {
      if (latest->capture_qpc == current_qpc_) {
        ++status_.same_frame;
        if (early) ++status_.early_submitted;
      } else {
        ++status_.delayed;
      }
    }
    if constexpr (requires { sink->LastSignal11(latest->consumed.GetAddressOf(), &latest->consumed_value); }) {
      latest->consumed_value = 0;
      if (accepted && sink->LastSignal11(latest->consumed.GetAddressOf(), &latest->consumed_value)
          && latest->consumed && latest->consumed_value != 0 && latest->consumed_value != UINT64_MAX) {
        Ptr<ID3D11Device> owner;
        latest->consumed->GetDevice(&owner);
        if (owner.Get() == relay_.Get()) {
          ++status_.reused_signals;
          return true;
        }
      }
    }
    // A rejected submission can also have queued work before its failure.
    // Without a matching receipt, append our own local completion signal.
    latest->consumed = consumed_;
    latest->consumed_value = ++value_;
    hr = context_->Signal(latest->consumed.Get(), latest->consumed_value);
    if (FAILED(hr)) return Fail(hr);
    context_->Flush();
    return accepted;
  }

 public:
  template <class Sink, bool FLUSH_AFTER_DELAY = true, class Begin = std::nullptr_t, class Capture = std::nullptr_t>
  bool Present(IDirect3DSurface9* back_buffer, Sink* sink, Begin begin_frame = nullptr, Capture capture_depth = nullptr,
               const legacy::Frame& fields = {}) {
    if (back_buffer == nullptr || sink == nullptr) {
      status_.error = E_POINTER;
      return false;
    }
    LARGE_INTEGER capture{};
    QueryPerformanceCounter(&capture);
    Ptr<IDirect3DDevice9> device;
    D3DSURFACE_DESC desc{};
    HRESULT hr = back_buffer->GetDevice(&device);
    if (FAILED(hr) || FAILED(hr = back_buffer->GetDesc(&desc))) {
      status_.error = hr;
      return false;
    }
    const auto identity = reinterpret_cast<uintptr_t>(device.Get());
    const bool changed = identity != identity_ || desc.Width != desc_.Width || desc.Height != desc_.Height
                         || desc.Format != desc_.Format || desc.MultiSampleType != desc_.MultiSampleType
                         || desc.MultiSampleQuality != desc_.MultiSampleQuality;
    if (!changed && retry_at_ != 0 && GetTickCount64() < retry_at_) return false;
    if (changed || retry_at_ != 0) {
      Reset();
      identity_ = identity;
      desc_ = desc;
      switch (desc.Format) {
        case D3DFMT_X8R8G8B8:
        case D3DFMT_A8R8G8B8:
        case D3DFMT_X8B8G8R8:
        case D3DFMT_A8B8G8R8:
        case D3DFMT_R5G6B5:
        case D3DFMT_X1R5G5B5:
        case D3DFMT_A1R5G5B5:
          format9_ = D3DFMT_A8R8G8B8;
          format11_ = DXGI_FORMAT_B8G8R8A8_UNORM;
          break;
        case D3DFMT_A2B10G10R10:
        case D3DFMT_A2R10G10B10:
          format9_ = D3DFMT_A2B10G10R10;
          format11_ = DXGI_FORMAT_R10G10B10A2_UNORM;
          break;
        case D3DFMT_A16B16G16R16F:
          format9_ = D3DFMT_A16B16G16R16F;
          format11_ = DXGI_FORMAT_R16G16B16A16_FLOAT;
          break;
        default:
          return Fail(D3DERR_NOTAVAILABLE);
      }

      // Use 9On12 only when the game already owns such a device.
      if (SUCCEEDED(device.As(&on12_))) {
        Ptr<ID3D12Device> underlying;
        hr = on12_->GetD3D12Device(IID_PPV_ARGS(&underlying));
        const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
        if (SUCCEEDED(hr) && SUCCEEDED(hr = underlying->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)))
            && SUCCEEDED(hr = underlying->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&returned_)))) {
          status_.path = Path::ON12;
          depth_ = depth9::Converter(desc.Width, desc.Height);
          status_.luid = underlying->GetAdapterLuid();
        } else {
          status_.interop_error = hr;
        }
      }
      if (status_.path != Path::ON12) {
        hr = OpenRelay(device.Get());
        if (FAILED(hr)) return Fail(hr);
      }
    }

    status_.error = S_OK;
    if constexpr (!std::is_same_v<Begin, std::nullptr_t>) {
      begin_frame(status_.path, capture.QuadPart);
    }
    if (status_.path == Path::SHARED) {
      poll_until_ = 0;
      before_present_ = 0;
      const auto previous_qpc = current_qpc_;
      current_qpc_ = capture.QuadPart;
      bool submitted = Collect(sink, false);
      pending_finish_qpc_ = 0;
      if (retry_at_ != 0) return false;
      Slot* next = nullptr;
      for (auto& slot : slots_) {
        if (slot.owner == Slot::FREE) {
          slot.depth = {};
          slot.plane.ReleaseIfIdle();
          slot.scene.Retire();
          if (!next) {
            next = &slot;
          }
        }
      }
      if (next != nullptr) {
        hr = device->StretchRect(back_buffer, nullptr, next->surface.Get(), nullptr, D3DTEXF_NONE);
        if (SUCCEEDED(hr)) {
          if constexpr (!std::is_same_v<Capture, std::nullptr_t>) {
            auto depth = [&] {
              if constexpr (requires { capture_depth(device.Get(), relay_.Get(), next->plane, next->scene.spare); }) {
                return capture_depth(device.Get(), relay_.Get(), next->plane, next->scene.spare);
              } else {
                return capture_depth(device.Get(), relay_.Get(), next->plane);
              }
            }();
            if (next->plane.Owns(depth)) {
              depth.source_qpc = capture.QuadPart;
              next->depth = depth;
            }
          }
          if constexpr (requires { sink->GetSceneTicket(capture.QuadPart); }) {
            if (const auto ticket = sink->GetSceneTicket(capture.QuadPart); ticket.sequence) {
              next->scene.Capture(device.Get(), relay_.Get(), fields, ticket.generation, ticket.sequence,
                                  format9_, format11_, next->depth);
            }
          }
          hr = next->ready->Issue(D3DISSUE_END);
        }
        if (hr == D3DERR_INVALIDCALL || hr == D3DERR_NOTAVAILABLE) {
          status_.interop_error = hr;
          hr = OpenReadback(device.Get(), true);
          if (FAILED(hr)) return Fail(hr);
          return submitted;
        }
        if (FAILED(hr)) return Fail(hr);
        if (next->depth.texture) {
          ++status_.depth_captured;
        }
        next->capture_qpc = capture.QuadPart;
        next->owner = Slot::WRITING;
        if (previous_qpc != 0 && current_qpc_ >= resume_at_) {
          // At 60/120 Hz this avoids a full frame of source latency on fast
          // copies. Cap at 600 us from capture or 1/12 of a frame, whichever
          // is smaller. An overrun simply leaves the slot for a later callback.
          poll_until_ = current_qpc_ + (std::min)(frequency_ * 600 / 1000000, (current_qpc_ - previous_qpc) / 12);
        } else if (current_qpc_ < resume_at_) {
          ++status_.backoff_skips;
        }
        if (submitted && poll_until_) {
          // Posting an older capture consumed part of this frame's budget.
          // Kick the new copy once, leaving ownership and polling to FinishPresent.
          LARGE_INTEGER now{};
          QueryPerformanceCounter(&now);
          if (now.QuadPart < poll_until_) {
            ++status_.recovery_eligible;
            if constexpr (FLUSH_AFTER_DELAY) {
              ++status_.recovery_flushes;
              hr = next->ready->GetData(nullptr, 0, D3DGETDATA_FLUSH);
              if (FAILED(hr)) return Fail(hr);
              if (hr == S_OK) {
                ++status_.recovery_ready;
              }
            }
          }
        } else if (slow_presents_ >= 2 && poll_until_) {
          ++status_.early_attempts;
          submitted = Collect(sink, true);
          if (retry_at_ != 0) return false;
        }
        LARGE_INTEGER before{};
        QueryPerformanceCounter(&before);
        before_present_ = before.QuadPart;
      } else {
        ++status_.no_free_slot;
      }
      return submitted;
    }

    // Resolve MSAA and convert legacy X/16-bit layouts on the GPU. An X byte
    // must not become transparent alpha in the physical output.
    auto* source = back_buffer;
    if (!status_.lockable && (desc.Format != format9_ || desc.MultiSampleType != D3DMULTISAMPLE_NONE)) {
      if (!converted_) {
        hr = device->CreateRenderTarget(desc.Width, desc.Height, format9_, D3DMULTISAMPLE_NONE, 0, FALSE,
                                        &converted_, nullptr);
        if (FAILED(hr)) return Fail(hr);
      }
      hr = device->StretchRect(back_buffer, nullptr, converted_.Get(), nullptr, D3DTEXF_NONE);
      if (FAILED(hr)) return Fail(hr);
      source = converted_.Get();
    }
    if (status_.path == Path::ON12) {
      auto frame = resolve_.PrepareFrame(*sink, device.Get(), format9_, desc.Width, desc.Height, fields);
      bool accepted = false;
      {
        legacy::Checkout9On12 checkout(on12_.Get(), queue_.Get(), returned_.Get(), value_, status_.error);
        hr = checkout.Open(source);
        if (SUCCEEDED(hr)) accepted = checkout.Submit(*sink, capture.QuadPart, frame, depth_);
      }
      if (SUCCEEDED(hr)) {
        if (FAILED(status_.error)) return Fail(status_.error);
        return accepted;
      }
      resolve_ = {};
      status_.interop_error = hr;
      hr = OpenRelay(device.Get());
      if (FAILED(hr)) return Fail(hr);
      return false;
    }

    // The lockable target combines format conversion, resolve and readback.
    // Drivers that cannot lock it use a matching system-memory surface.
    LARGE_INTEGER begin{};
    QueryPerformanceCounter(&begin);
    if (status_.lockable) {
      hr = device->StretchRect(source, nullptr, readback_.Get(), nullptr, D3DTEXF_NONE);
    } else {
      hr = device->GetRenderTargetData(source, readback_.Get());
    }
    D3DLOCKED_RECT data{};
    if (SUCCEEDED(hr)) {
      hr = readback_->LockRect(&data, nullptr, D3DLOCK_READONLY);
    }
    if (status_.lockable && (hr == D3DERR_INVALIDCALL || hr == D3DERR_NOTAVAILABLE)) {
      status_.lockable_error = hr;
      hr = OpenReadback(device.Get(), false);
      if (FAILED(hr)) return Fail(hr);
      return false;
    }
    if (FAILED(hr)) return Fail(hr);
    const uint32_t row_bytes = desc.Width * (format9_ == D3DFMT_A16B16G16R16F ? 8u : 4u);
    D3D11_MAPPED_SUBRESOURCE dest{};
    // This private context has only the previous local GPU copy to retire.
    // DO_NOT_WAIT can reject every first map after that copy, even at 60 Hz.
    hr = context_->Map(upload_.Get(), 0, D3D11_MAP_WRITE, 0, &dest);
    if (SUCCEEDED(hr)) {
      if (!data.pBits || !dest.pData || data.Pitch <= 0 || static_cast<UINT>(data.Pitch) < row_bytes
          || dest.RowPitch < row_bytes) {
        hr = E_INVALIDARG;
      } else if (static_cast<UINT>(data.Pitch) == row_bytes && dest.RowPitch == row_bytes) {
        std::memcpy(dest.pData, data.pBits, static_cast<size_t>(row_bytes) * desc.Height);
      } else {
        for (UINT row = 0; row < desc.Height; ++row) {
          std::memcpy(static_cast<uint8_t*>(dest.pData) + static_cast<size_t>(row) * dest.RowPitch,
                      static_cast<const uint8_t*>(data.pBits) + static_cast<size_t>(row) * data.Pitch, row_bytes);
        }
      }
      context_->Unmap(upload_.Get(), 0);
    }
    if (const auto unlocked = readback_->UnlockRect(); FAILED(unlocked)) return Fail(unlocked);
    if (FAILED(hr)) return Fail(hr);
    LARGE_INTEGER end{};
    QueryPerformanceCounter(&end);
    status_.readback_qpc += end.QuadPart - begin.QuadPart;
    status_.readback_bytes += static_cast<uint64_t>(row_bytes) * desc.Height;
    // A plain D3D9 readback already synchronized the base color. Preserve
    // its observed camera and raster facts without reading back more planes.
    if constexpr (requires(legacy::Relay11 relay) {
      sink->GetSceneTicket(capture.QuadPart);
      sink->SubmitLegacy11(context_.Get(), upload_.Get(), capture.QuadPart, relay);
    }) {
      const auto ticket = sink->GetSceneTicket(capture.QuadPart);
      if (ticket.sequence) {
        const legacy::Relay11 relay{.fields = fields, .generation = ticket.generation, .sequence = ticket.sequence};
        return sink->SubmitLegacy11(context_.Get(), upload_.Get(), capture.QuadPart, relay);
      }
    }
    return sink->Submit11(context_.Get(), upload_.Get(), capture.QuadPart);
  }

 private:
  template <class T>
  using Ptr = Microsoft::WRL::ComPtr<T>;

  struct Slot {
    enum { FREE, WRITING, READING } owner = FREE;
    int64_t capture_qpc = 0;
    Ptr<IDirect3DSurface9> surface;
    Ptr<IDirect3DQuery9> ready;
    Ptr<ID3D11Texture2D> color;
    depth9::Plane plane;
    depth9::Ready depth;
    legacy::Slot9 scene;
    Ptr<ID3D11Fence> consumed;
    uint64_t consumed_value = 0;
  };

  bool Fail(HRESULT error) {
    status_.error = error;
    // Don't recreate an unavailable relay on every game Present.
    retry_at_ = GetTickCount64() + 1000;
    return false;
  }

  HRESULT OpenRelay(IDirect3DDevice9* device) {
    on12_.Reset();
    queue_.Reset();
    returned_.Reset();
    status_.path = Path::NONE;
    D3DDEVICE_CREATION_PARAMETERS creation{};
    Ptr<IDirect3D9> api;
    HRESULT hr = device->GetCreationParameters(&creation);
    if (FAILED(hr) || FAILED(hr = device->GetDirect3D(&api))) return hr;

    Ptr<IDirect3D9Ex> extended;
    UINT ordinal = creation.AdapterOrdinal;
    if (FAILED(api.As(&extended))) {
      // Classic D3D9 has no LUID API. Re-enumerate without upgrading the
      // game's device, and match its display AND hardware identity. D3D9
      // ordinals are not DXGI indices, especially on hybrid systems.
      D3DADAPTER_IDENTIFIER9 original{};
      hr = api->GetAdapterIdentifier(ordinal, 0, &original);
      if (FAILED(hr)) return hr;
      const auto module = GetModuleHandleW(L"d3d9.dll");
      if (module == nullptr) return E_NOINTERFACE;
      const auto create_ex = std::bit_cast<decltype(&Direct3DCreate9Ex)>(GetProcAddress(module, "Direct3DCreate9Ex"));
      if (create_ex == nullptr) return E_NOINTERFACE;
      hr = create_ex(D3D_SDK_VERSION, &extended);
      if (FAILED(hr)) return hr;
      const UINT count = extended->GetAdapterCount();
      for (ordinal = 0; ordinal < count; ++ordinal) {
        D3DADAPTER_IDENTIFIER9 candidate{};
        if (SUCCEEDED(extended->GetAdapterIdentifier(ordinal, 0, &candidate))
            && IsEqualGUID(candidate.DeviceIdentifier, original.DeviceIdentifier)
            && std::strncmp(candidate.DeviceName, original.DeviceName, sizeof(original.DeviceName)) == 0) break;
      }
      if (ordinal == count) return DXGI_ERROR_NOT_FOUND;
    }
    Ptr<IDXGIFactory4> factory;
    Ptr<IDXGIAdapter> adapter;
    hr = extended->GetAdapterLUID(ordinal, &status_.luid);
    if (FAILED(hr) || FAILED(hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory)))
        || FAILED(hr = factory->EnumAdapterByLuid(status_.luid, IID_PPV_ARGS(&adapter)))) return hr;
    Ptr<ID3D11DeviceContext> immediate;
    hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           nullptr, 0, D3D11_SDK_VERSION, &relay_, nullptr, &immediate);
    if (FAILED(hr) || FAILED(hr = immediate.As(&context_))) return hr;

    Ptr<IDirect3DDevice9Ex> producer;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&producer)))) {
      Ptr<ID3D11Device5> fence_device;
      hr = relay_.As(&fence_device);
      if (FAILED(hr) || FAILED(hr = fence_device->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&consumed_)))) return hr;
      for (auto& slot : slots_) {
        // A legacy KMT handle is borrowed from the texture. Its level-zero
        // surface retains the allocation. It must never go to CloseHandle.
        Ptr<IDirect3DTexture9> texture;
        HANDLE kmt = nullptr;
        hr = producer->CreateTexture(desc_.Width, desc_.Height, 1, D3DUSAGE_RENDERTARGET, format9_,
                                     D3DPOOL_DEFAULT, &texture, &kmt);
        if (FAILED(hr)) break;
        if (kmt == nullptr) {
          hr = E_HANDLE;
          break;
        }
        if (FAILED(hr = texture->GetSurfaceLevel(0, &slot.surface))
            || FAILED(hr = relay_->OpenSharedResource(kmt, IID_PPV_ARGS(&slot.color)))
            || FAILED(hr = producer->CreateQuery(D3DQUERYTYPE_EVENT, &slot.ready))) break;
        D3D11_TEXTURE2D_DESC actual{};
        slot.color->GetDesc(&actual);
        if (actual.Format != format11_ || actual.Width != desc_.Width || actual.Height != desc_.Height
            || actual.SampleDesc.Count != 1) {
          hr = DXGI_ERROR_UNSUPPORTED;
          break;
        }
      }
      if (SUCCEEDED(hr)) {
        status_.path = Path::SHARED;
        depth_ = depth9::Converter(desc_.Width, desc_.Height);
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        frequency_ = frequency.QuadPart;
        return S_OK;
      }
      status_.interop_error = hr;
    }
    return OpenReadback(device, true);
  }

  HRESULT OpenReadback(IDirect3DDevice9* device, bool try_lockable) {
    slots_ = {};
    depth_ = {};
    consumed_.Reset();
    converted_.Reset();
    readback_.Reset();
    status_.path = Path::NONE;
    status_.lockable = false;
    if (try_lockable) {
      status_.lockable_error = device->CreateRenderTarget(desc_.Width, desc_.Height, format9_, D3DMULTISAMPLE_NONE, 0,
                                                          TRUE, &readback_, nullptr);
      status_.lockable = SUCCEEDED(status_.lockable_error);
    }
    if (!status_.lockable) {
      const auto hr = device->CreateOffscreenPlainSurface(desc_.Width, desc_.Height, format9_, D3DPOOL_SYSTEMMEM,
                                                         &readback_, nullptr);
      if (FAILED(hr)) return hr;
    }
    // A staging texture can be copied straight to the NT export. Avoid the
    // additional default-pool texture and CPU staging used by UpdateSubresource.
    const D3D11_TEXTURE2D_DESC texture{
        .Width = desc_.Width,
        .Height = desc_.Height,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = format11_,
        .SampleDesc = {.Count = 1},
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (!upload_) {
      const auto hr = relay_->CreateTexture2D(&texture, nullptr, &upload_);
      if (FAILED(hr)) return hr;
    }
    status_.path = Path::READBACK;
    return S_OK;
  }

  Status status_;
  uintptr_t identity_ = 0;
  D3DSURFACE_DESC desc_ = {};
  D3DFORMAT format9_ = D3DFMT_UNKNOWN;
  DXGI_FORMAT format11_ = DXGI_FORMAT_UNKNOWN;
  uint64_t retry_at_ = 0;
  Ptr<IDirect3DSurface9> converted_;

  legacy::Resolve9On12 resolve_;
  Ptr<IDirect3DDevice9On12> on12_;
  Ptr<ID3D12CommandQueue> queue_;
  Ptr<ID3D12Fence> returned_;
  UINT64 value_ = 0;

  Ptr<ID3D11Device> relay_;
  Ptr<ID3D11DeviceContext4> context_;
  Ptr<ID3D11Fence> consumed_;
  std::array<Slot, 2> slots_;
  depth9::Converter depth_;
  int64_t retired_qpc_ = 0;
  int64_t frequency_ = 0;
  int64_t current_qpc_ = 0;
  int64_t pending_finish_qpc_ = 0;
  int64_t poll_until_ = 0;
  int64_t before_present_ = 0;
  unsigned slow_presents_ = 0;
  int64_t resume_at_ = 0;
  unsigned misses_ = 0;
  Ptr<IDirect3DSurface9> readback_;
  Ptr<ID3D11Texture2D> upload_;
};

}  // namespace renodx::addons::dlss5::bridge
