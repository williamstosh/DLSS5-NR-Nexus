/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::temporal::vulkan {

class PresentWaitLedger {
 public:
  struct Receipt { uint64_t id; UINT present; };

  bool Record(uint64_t id, UINT present) {
    // The direct chain presents exactly one physical image per application B.
    if (last_present_ && uint32_t(present - *last_present_) != 1) return false;
    last_present_ = present;
    if (!id) return true;
    if (id <= last_id_ || pending_.size() >= 64) return false;
    pending_.push_back({id, present});
    last_id_ = id;
    return true;
  }

  void Observe(UINT presented) noexcept {
    // DXGI counts are 32-bit; physical progress may wrap. The maximum
    // pending queue is bounded well below half the count space.
    while (!pending_.empty() && uint32_t(presented - pending_.front().present) < 0x80000000u) {
      completed_ = {pending_.front().id, presented};
      pending_.pop_front();
    }
  }

  bool Complete(uint64_t id) const noexcept { return id != 0 && id <= completed_.id; }
  bool Pending() const noexcept { return !pending_.empty(); }
  bool HasRoom() const noexcept { return pending_.size() < 64; }
  uint64_t LastId() const noexcept { return last_id_; }
  Receipt Completed() const noexcept { return completed_; }

 private:
  std::deque<Receipt> pending_;
  std::optional<UINT> last_present_;
  uint64_t last_id_ = 0;
  Receipt completed_{};
};

// Retain only the actual direct physical chain. The Vulkan application waits
// on its own presentation ID; a successful submission alone is not a receipt.
class DirectPresentWait {
 public:
  DirectPresentWait(IDXGISwapChain* chain, std::shared_ptr<std::atomic_bool> unavailable)
      : chain_(chain), unavailable_(std::move(unavailable)) {}

  VkResult Record(uint64_t id) {
    std::scoped_lock lock(mutex_);
    if (!chain_) return VK_ERROR_OUT_OF_DATE_KHR;
    if (error_ != VK_SUCCESS) return error_;
    UINT present = 0;
    if (const auto result = chain_->GetLastPresentCount(&present); FAILED(result)) return Fail(result);
    // No completion waits are introduced into the conversion/present path.
    // Ordinary ID users consume receipts with Wait. If they never do, bound
    // the ledger by collecting the current physical statistics when full.
    if (!ledger_.HasRoom()) Poll();
    if (error_ != VK_SUCCESS) return error_;
    if (!ledger_.Record(id, present)) return Fail(DXGI_ERROR_INVALID_CALL);
    changed_.notify_all();
    return VK_SUCCESS;
  }

  VkResult Wait(uint64_t id, uint64_t timeout) noexcept {
    using namespace std::chrono;
    const auto started = steady_clock::now();
    std::unique_lock lock(mutex_);
    if (id == 0 || id > ledger_.LastId()) return VK_ERROR_OUT_OF_DATE_KHR;
    for (;;) {
      if (ledger_.Complete(id)) return VK_SUCCESS;
      if (!chain_) return VK_ERROR_OUT_OF_DATE_KHR;
      if (error_ != VK_SUCCESS) return error_;
      Poll();
      if (ledger_.Complete(id)) return VK_SUCCESS;
      if (error_ != VK_SUCCESS) return error_;
      const auto elapsed = static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now() - started).count());
      if (timeout != UINT64_MAX && elapsed >= timeout) return VK_TIMEOUT;
      if (timeout == UINT64_MAX) {
        // Actual VBlank is the wake source for an unbounded *application*
        // wait; no spinning on frame statistics or guessed scan time.
        Microsoft::WRL::ComPtr<IDXGIOutput> output;
        if (const auto result = chain_->GetContainingOutput(&output); FAILED(result)) return Fail(result);
        lock.unlock();
        const auto result = output->WaitForVBlank();
        lock.lock();
        if (!chain_) return VK_ERROR_OUT_OF_DATE_KHR;
        if (FAILED(result)) return Fail(result);
      } else {
        // A finite wait cannot safely block in WaitForVBlank past its
        // deadline. Use a bounded, interruptible interval and recheck the
        // real physical count; never turn the interval into a success.
        const auto remaining = (std::min)(timeout - elapsed, uint64_t(4'000'000));
        changed_.wait_for(lock, nanoseconds(remaining));
      }
    }
  }

  std::optional<PresentWaitLedger::Receipt> FirstWaitReceipt() noexcept {
    std::scoped_lock lock(mutex_);
    const auto receipt = ledger_.Completed();
    if (!receipt.id || logged_) return {};
    logged_ = true;
    return receipt;
  }

  void Retire() noexcept {
    std::scoped_lock lock(mutex_);
    chain_.Reset();
    changed_.notify_all();
  }

 private:
  VkResult Fail(HRESULT result) noexcept {
    error_ = (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET)
        ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_DATE_KHR;
    unavailable_->store(true, std::memory_order_release);
    return error_;
  }

  void Poll() noexcept {
    if (!ledger_.Pending()) return;
    DXGI_FRAME_STATISTICS stats{};
    const auto result = chain_->GetFrameStatistics(&stats);
    if (result == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
      if (disjoint_) Fail(result);
      disjoint_ = true;
      return;
    }
    disjoint_ = false;
    if (FAILED(result)) {
      Fail(result);
      return;
    }
    ledger_.Observe(stats.PresentCount);
  }

  std::mutex mutex_;
  std::condition_variable changed_;
  Microsoft::WRL::ComPtr<IDXGISwapChain> chain_;
  std::shared_ptr<std::atomic_bool> unavailable_;
  PresentWaitLedger ledger_;
  VkResult error_ = VK_SUCCESS;
  bool logged_ = false, disjoint_ = false;
};

inline bool ApplicationControlsFullscreen(const void* next) noexcept {
  for (auto* node = static_cast<const VkBaseInStructure*>(next); node; node = node->pNext) {
    if (node->sType == VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT
        && reinterpret_cast<const VkSurfaceFullScreenExclusiveInfoEXT*>(node)->fullScreenExclusive
            == VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT) return true;
  }
  return false;
}

// Report only the negotiated virtual surface's optional limitations. A real
// native surface or a direct HDR chain retains its original advertised values.
// The application decides whether to use a regular swapchain without IDs.
inline uint32_t NegotiateMfgPresentCapabilities(bool bridge_selected, const VkPhysicalDeviceSurfaceInfo2KHR& info,
                                                VkSurfaceCapabilities2KHR* caps) noexcept {
  if (!bridge_selected || !caps || ApplicationControlsFullscreen(info.pNext)) return 0;
  uint32_t original = 0;
  for (auto* node = static_cast<VkBaseOutStructure*>(caps->pNext); node; node = node->pNext) {
    if (node->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR) {
      auto* id = reinterpret_cast<VkSurfaceCapabilitiesPresentId2KHR*>(node);
      if (id->presentId2Supported) {
        original |= 1u;
      }
      id->presentId2Supported = VK_FALSE;
    } else if (node->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR) {
      auto* wait = reinterpret_cast<VkSurfaceCapabilitiesPresentWait2KHR*>(node);
      if (wait->presentWait2Supported) {
        original |= 2u;
      }
      wait->presentWait2Supported = VK_FALSE;
    }
  }
  return original;
}

inline bool DirectHdrWindowFlags(const VkSwapchainCreateInfoKHR& info) noexcept {
  constexpr VkSwapchainCreateFlagsKHR supported = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR
      | VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR | VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR;
  if (info.flags & ~supported) return false;
  if ((info.flags & VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR)
      && !(info.flags & VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR)) return false;
  return !ApplicationControlsFullscreen(info.pNext);
}

inline uint64_t DirectPresentId(const VkPresentInfoKHR& info) noexcept {
  if (info.swapchainCount != 1) return 0;
  for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node; node = node->pNext) {
    if (node->sType != VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR) continue;
    const auto& ids = *reinterpret_cast<const VkPresentId2KHR*>(node);
    return ids.swapchainCount == 1 && ids.pPresentIds ? ids.pPresentIds[0] : 0;
  }
  return 0;
}

}  // namespace renodx::addons::dlss5::temporal::vulkan
