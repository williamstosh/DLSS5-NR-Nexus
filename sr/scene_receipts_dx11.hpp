/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#if __has_include(<utils/directx.hpp>)
#include <utils/directx.hpp>
#else
#include "../../../utils/directx.hpp"
#endif

namespace renodx::addons::dlss5::sr::scene_dx11 {

struct Receipt {
  uint64_t sequence = 0, epoch = 0;
  uint32_t render_width = 0, render_height = 0, output_width = 0, output_height = 0;
  bool committed = false, valid = false;
  bool display_rejected = false;
};

// Owned and serialized by one immediate-context stream. Copy only the game's
// replacement decision from the private indirect arguments, never its CB.
// A late result belongs to the submission that produced it, not the poll frame.
class Receipts {
 public:
  Receipts() = default;
  Receipts(const Receipts&) = delete;
  Receipts& operator=(const Receipts&) = delete;

  // Reserve before dispatch. Repeated preparation after an aborted attempt
  // reuses the unsubmitted slot without advancing the queue.
  bool Prepare(ID3D11DeviceContext* context) noexcept {
    prepared_ = false;
    if (!context || (owner_ && owner_.Get() != context) || count_ == slots_.size()
        || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
    Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
    BOOL value = FALSE;
    context->GetPredication(&predicate, &value);
    if (predicate) return false;
    if (!owner_) {
      context->GetDevice(&device_);
      if (!device_) return false;
      owner_ = context;
    }
    auto& slot = slots_[(first_ + count_) % slots_.size()];
    if (!slot.staging) {
      const D3D11_BUFFER_DESC desc{.ByteWidth = sizeof(Arguments), .Usage = D3D11_USAGE_STAGING,
                                   .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &slot.staging))) return false;
    }
    if (!slot.finished) {
      const D3D11_QUERY_DESC query{.Query = D3D11_QUERY_EVENT};
      if (FAILED(device_->CreateQuery(&query, &slot.finished))) return false;
    }
    prepared_ = true;
    return true;
  }

  // The caller has already recorded both mutually exclusive DispatchIndirect
  // calls. No allocation, blocking wait or fallback draw is allowed here.
  void Submit(ID3D11DeviceContext* context, ID3D11Buffer* args, Receipt submission) noexcept {
    if (!prepared_) return;
    prepared_ = false;
    auto& slot = slots_[(first_ + count_) % slots_.size()];
    ++count_;
    submission.valid = submission.committed = submission.display_rejected = false;
    slot.receipt = submission;
    slot.recorded = false;
    if (context != owner_.Get() || !args || !submission.sequence || !submission.epoch
        || !submission.render_width || !submission.render_height || submission.render_width > submission.output_width
        || submission.render_height > submission.output_height || submission.output_width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || submission.output_height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) return;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    args->GetDevice(&device);
    D3D11_BUFFER_DESC desc{};
    args->GetDesc(&desc);
    // ReShade can return its device proxy from a buffer on this native context.
    if (!renodx::utils::directx::SameNativeObject(device.Get(), device_.Get()) || desc.ByteWidth != sizeof(Arguments)
        || !(desc.MiscFlags & D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS)) return;
    Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
    BOOL value = FALSE;
    context->GetPredication(&predicate, &value);
    if (predicate) return;
    context->CopyResource(slot.staging.Get(), args);
    context->End(slot.finished.Get());
    slot.recorded = true;
  }

  // Keep the actual GPU writer and retirement query even when a later pass
  // replaced the picture. A delayed receipt cannot claim that display.
  void RejectDisplay(uint64_t sequence, uint64_t epoch) noexcept {
    for (size_t i = 0; i < count_; ++i) {
      auto& receipt = slots_[(first_ + i) % slots_.size()].receipt;
      if (receipt.sequence == sequence && receipt.epoch == epoch) receipt.display_rejected = true;
    }
  }

  std::optional<Receipt> Poll(ID3D11DeviceContext* context, uint64_t deciding_sequence = 0,
                              uint64_t deciding_epoch = 0) noexcept {
    if (!count_ || !context || context != owner_.Get()) return std::nullopt;
    auto& slot = slots_[first_];
    auto receipt = slot.receipt;
    if (slot.recorded) {
      BOOL done = FALSE;
      const auto hr = context->GetData(slot.finished.Get(), &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH);
      // A competing Present SR needs the actual indirect decision for this output.
      // Do not wait for unrelated, displaced or merely proposed writes. The
      // existing 32-byte staging copy is ordered with the two alternative writers.
      bool decide = false;
      for (size_t i = 0; deciding_sequence && i < count_; ++i) {
        const auto& pending = slots_[(first_ + i) % slots_.size()];
        if (pending.recorded && !pending.receipt.display_rejected
            && pending.receipt.sequence == deciding_sequence && pending.receipt.epoch == deciding_epoch) {
          decide = true;
          break;
        }
      }
      if (!decide && (hr == S_FALSE || (hr == S_OK && !done))) return std::nullopt;
      if (SUCCEEDED(hr)) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const auto result = context->Map(slot.staging.Get(), 0, D3D11_MAP_READ,
                                         decide ? 0u : static_cast<UINT>(D3D11_MAP_FLAG_DO_NOT_WAIT), &mapped);
        if (result == DXGI_ERROR_WAS_STILL_DRAWING) return std::nullopt;
        if (SUCCEEDED(result)) {
          Arguments words{};
          if (mapped.pData) {
            std::memcpy(words.data(), mapped.pData, sizeof(words));
          }
          context->Unmap(slot.staging.Get(), 0);
          const auto active = [&](size_t start) {
            return words[7] == (receipt.render_width | (receipt.render_height << 16))
                   && words[start] == (receipt.output_width + 7) / 8 && words[start + 1] == (receipt.output_height + 7) / 8
                   && words[start + 2] == 1;
          };
          const auto disabled = [&](size_t start) {
            return (words[start] | words[start + 1] | words[start + 2]) == 0;
          };
          receipt.committed = active(0) && disabled(4);
          receipt.valid = receipt.committed || (disabled(0) && active(4));
        }
      }
      if (!receipt.valid) {
        // Failed completion offers no right to reuse that staging allocation.
        slot = {};
      }
    }
    first_ = (first_ + 1) % slots_.size();
    --count_;
    return receipt;
  }

 private:
  using Arguments = std::array<uint32_t, 8>;
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D11Buffer> staging;
    Microsoft::WRL::ComPtr<ID3D11Query> finished;
    Receipt receipt;
    bool recorded = false;
  };
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> owner_;
  std::array<Slot, 8> slots_;
  size_t first_ = 0, count_ = 0;
  bool prepared_ = false;
};

}  // namespace renodx::addons::dlss5::sr::scene_dx11
