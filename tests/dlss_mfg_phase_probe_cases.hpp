/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>
#include <temporal/dlss_mfg_phase_probe.hpp>

#include "d3d12_test_gpu.hpp"

inline void RunDlssMfgPhaseProbeCases() {
  namespace probe = renodx::addons::dlss5::dlss_mfg_phase_probe;
  namespace submission = renodx::addons::dlss5::submission;
  using Json = nlohmann::json;
  const auto require = [](bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
  };
  const auto request = [](const char* action, uint32_t plane = 0, uint32_t offset = 0, bool tracked = true) {
    return probe::Execute({{"id", "probe"}, {"action", action}, {"capture_id", "test"},
                           {"frames", 2u}, {"plane", plane}, {"offset", offset}}, Json::object(), tracked);
  };
  require(!request("arm", 0, 0, false).at("ok").get<bool>(), "Reject untracked phase readback");
  d3d12_test::Gpu gpu;
  auto base = gpu.Texture(256, 128);
  auto desc = base->GetDesc();
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  Microsoft::WRL::ComPtr<ID3D12Resource> image;
  constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  require(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&image))),
          "Phase UAV creation");
  const auto phase = [&](uint64_t sequence, uint32_t count, uint32_t index, uint8_t b, uint8_t i) {
    gpu.Write(base.Get(), b);
    gpu.Write(image.Get(), i);
    gpu.Transition(base.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    probe::Record(1, sequence, count, index, gpu.list.Get(), base.Get(), image.Get());
    gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    gpu.Transition(base.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  };
  require(request("arm").at("ok").get<bool>() && probe::Capturing() && !request("arm").at("ok").get<bool>(),
          "Single active batch");
  phase(9, 2, 2, 0, 0);
  phase(10, 2, 1, 0x11, 0x22);
  phase(10, 2, 2, 0x11, 0x33);
  gpu.Submit();
  phase(11, 1, 1, 0x44, 0x55);
  const auto queued = request("status")["capture"];
  require(!probe::Capturing() && queued["phase"] == "draining" && !request("read").at("ok").get<bool>()
              && !queued["readback_retired"].get<bool>() && queued["records"][0]["recordings"][0]["submitted"].get<bool>()
              && !queued["records"][1]["recordings"][0]["submitted"].get<bool>(),
          "Never read the queued second group early; distinguish actual recording submit receipts");
  gpu.Submit();
  const auto status = request("status").at("capture");
  require(status["phase"] == "ready" && status["readback_retired"].get<bool>()
              && status["records"][1]["recordings"][0]["retired_recording"].get<bool>()
              && status["x"] == 32 && status["y"] == 16 && status["planes"] == 5
              && status["records"][0]["mask"] == 3 && status["records"][1]["mask"] == 1,
          "Capture the actual 3x-to-2x phase counts and center ROI");
  for (uint32_t plane = 0; plane < 5; ++plane) {
    for (uint32_t offset = 0; offset < 192 * 96 * 4; offset += 24576) {
      const auto response = request("read", plane, offset);
      require(response.dump().size() <= 65536
                  && response["capture"]["hex"] == std::string(49152, static_cast<char>('1' + plane)),
              "Each chunk returns the exact original or generated plane");
    }
  }
  require(!request("read", 5).at("ok").get<bool>() && !request("read", 0, 1).at("ok").get<bool>(),
          "Reject invalid plane or unaligned offset");
  require(request("cancel")["capture"]["pending"] == false, "Return the completed readback");
  require(request("arm").at("ok").get<bool>(), "Rearm");
  phase(12, 1, 1, 1, 2);
  phase(13, 1, 1, 3, 4);
  require(SUCCEEDED(gpu.list->Close()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
          "Discard the unsubmitted list");
  submission::OnCommandListReset(gpu.list.Get());
  submission::PruneCompletedGenerations();
  require(request("status")["capture"]["phase"] == "failed" && !request("read").at("ok").get<bool>(),
          "Discarded recordings do not prove pixel contents");
  require(request("arm").at("ok").get<bool>(), "Rearm after discarded recording");
  phase(14, 1, 1, 1, 2);
  probe::Record(2, 15, 1, 1, gpu.list.Get(), base.Get(), image.Get());
  require(request("status")["capture"]["reason"] == "source_discontinuity"
              && request("cancel")["capture"]["pending"] == true && !request("arm").at("ok").get<bool>(),
          "Keep unretired copies isolated across epochs and cancellation");
  gpu.Submit();
  require(request("arm").at("ok").get<bool>(), "Rearm only after the cancelled batch retires");
  probe::Shutdown();
  std::cout << "PASS dlss-mfg-phase-probe evidence=WARP variable groups, exact bytes, missing submit\n";
}
#endif
