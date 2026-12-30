/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <utility>

namespace renodx::addons::dlss5::ngx_serial {

// sl.common calls D3D12_Shutdown1(nullptr), which releases *all* D3D12
// instances. A device-specific Shutdown1 can in turn remove a running SL
// device. Keep one final shutdown owner without tying feature lifetimes to
// a swapchain or holding any lock through an SDK call.
class Dx12CoreLease {
 public:
  class Streamline {
   public:
    virtual HRESULT Close() noexcept = 0;
    void BindOwner(const std::shared_ptr<Streamline>& owner) noexcept { owner_ = owner; }

    // Reclaim the same detached host or let the final worker close it.
    // Both paths remove the one outstanding reference under the same lock.
    template <typename Owner, typename Matches>
    static std::shared_ptr<Owner> Reclaim(Matches matches) noexcept {
      std::lock_guard guard(mutex_);
      if (!pending_) return {};
      auto owner = std::dynamic_pointer_cast<Owner>(pending_->retained_);
      if (!owner || !matches(owner.get())) return {};
      std::exchange(pending_, nullptr)->retained_.reset();
      return owner;
    }

   protected:
    ~Streamline() = default;
    // The existing private Streamline host is exclusive. Retain its actual
    // owner only when shutdown overlaps a live SR, VSR or TrueHDR session.
    bool BeginShutdown() noexcept {
      std::lock_guard guard(mutex_);
      if (users_ && (retained_ = owner_.lock())) {
        pending_ = this;
        return false;
      }
      closing_ = true;
      return true;
    }

    static void EndShutdown() noexcept {
      std::lock_guard guard(mutex_);
      closing_ = false;
    }

   private:
    friend class Dx12CoreLease;
    std::weak_ptr<Streamline> owner_;
    std::shared_ptr<Streamline> retained_;
  };

  Dx12CoreLease() = default;
  Dx12CoreLease(const Dx12CoreLease&) = delete;
  Dx12CoreLease& operator=(const Dx12CoreLease&) = delete;
  ~Dx12CoreLease() { Release(); }

  bool Acquire() noexcept {
    std::lock_guard guard(mutex_);
    if (closing_) return false;
    if (!std::exchange(active_, true)) ++users_;
    return true;
  }

  void Release() noexcept {
    std::shared_ptr<Streamline> closing;
    {
      std::lock_guard guard(mutex_);
      if (!std::exchange(active_, false) || --users_ || !pending_) return;
      closing = std::move(std::exchange(pending_, nullptr)->retained_);
    }
    // Re-enter the session owner. Game DLSS and NR can have acquired
    // features since this output first asked to close.
    closing->Close();
  }

  static void BindStreamline(ID3D12Device* device) noexcept { device_.store(device, std::memory_order_release); }
  static bool UsesStreamline(ID3D12Device* device) noexcept {
    return device && device == device_.load(std::memory_order_acquire);
  }

 private:
  bool active_ = false;
  inline static std::mutex mutex_;
  inline static unsigned users_ = 0;
  inline static bool closing_ = false;
  inline static Streamline* pending_ = nullptr;
  inline static std::atomic<ID3D12Device*> device_{nullptr};
};

}  // namespace renodx::addons::dlss5::ngx_serial
