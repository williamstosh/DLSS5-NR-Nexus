// SPDX-License-Identifier: MIT
#include "d3d12_test_gpu.hpp"
#include "../temporal/frayxel_stream.hpp"
#include "../temporal/vfg_generator_dx12.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>

using namespace d3d12_test;
namespace backend = renodx::addons::dlss5::temporal_backend;
namespace fs = std::filesystem;
using clock_type = std::chrono::steady_clock;

static double Ms(clock_type::time_point start) {
  return std::chrono::duration<double, std::milli>(clock_type::now() - start).count();
}

static void VfgCheck(const backend::vfg::Error& error) {
  if (!error.Ok()) {
    std::cerr << "VFG error: " << error.operation << " status=" << int(error.status) << " code=" << error.native_code << '\n';
    throw std::runtime_error("VFG generation failed");
  }
}

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 10, "quality_gpu <input> <out> <width> <height> <RGBA8|RGB10A2|RGBA8_TYPELESS|RGB10A2_TYPELESS> <factor> <fx0|fx1|fx2|vfg> <Frayxel DLL> <VFG root>");
    const fs::path input_path(argv[1]), output_path(argv[2]);
    unsigned width = std::stoul(argv[3]), height = std::stoul(argv[4]), factor = std::stoul(argv[6]);
    std::wstring encoding(argv[5]), mode(argv[7]);
    Check(width && height && width <= 8192 && height <= 8192 && factor >= 2 && factor <= 6, "shape or factor");
    const bool sdr = encoding == L"RGBA8" || encoding == L"RGBA8_TYPELESS";
    const bool typeless = encoding == L"RGBA8_TYPELESS" || encoding == L"RGB10A2_TYPELESS";
    Check(sdr || encoding == L"RGB10A2" || encoding == L"RGB10A2_TYPELESS", "common format");
    Check(mode == L"vfg" || mode == L"fx0" || mode == L"fx1" || mode == L"fx2", "algorithm");
    Check(!typeless || mode != L"vfg", "typeless transport comparison applies to Frayxel");
    const auto format = sdr ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R10G10B10A2_UNORM;
    const auto source_format = !typeless ? format : (sdr ? DXGI_FORMAT_R8G8B8A8_TYPELESS : DXGI_FORMAT_R10G10B10A2_TYPELESS);
    const auto space = sdr ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    const size_t bytes = size_t(width) * height * 4;
    const auto length = fs::file_size(input_path);
    Check(length % bytes == 0 && length / bytes > factor, "input frame count");
    const auto frames = length / bytes;
    // Optional real capture clock, normalized to a positive monotonic
    // nanosecond timeline. The same held-out indices remain j/N for each
    // algorithm; per-target time error is evaluated against this capture clock.
    std::vector<uint64_t> capture_ns;
    auto timestamp_path = input_path;
    timestamp_path += L".timestamps-ns.txt";
    if (fs::exists(timestamp_path)) {
      std::ifstream timestamps(timestamp_path);
      uint64_t ns = 0;
      while (timestamps >> ns) {
        Check(capture_ns.empty() || capture_ns.back() < ns, "capture timestamps strictly increasing");
        capture_ns.push_back(ns);
      }
      Check(timestamps.eof() && capture_ns.size() == frames, "one capture timestamp per real frame");
      std::cout << "timestamp_source=capture_ns\n";
    } else {
      std::cout << "timestamp_source=nominal_60hz_source\n";
    }
    std::ifstream input(input_path, std::ios::binary);
    std::ofstream raw(output_path / "predictions.raw", std::ios::binary);
    std::ofstream csv(output_path / "predictions.csv");
    Check(input && raw && csv, "open dataset and outputs");
    csv << "left,right,target,phase,full_ms,producer_ms,local_vram_bytes\n" << std::fixed << std::setprecision(6);
    Gpu gpu(true);
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter3> memory;
    Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)))
          && SUCCEEDED(adapter.As(&memory)), "memory adapter");
    const auto vram = [&] {
      DXGI_QUERY_VIDEO_MEMORY_INFO info{};
      Check(SUCCEEDED(memory->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)), "video memory");
      return info.CurrentUsage;
    };
    std::cout << "baseline_local_vram_bytes=" << vram() << '\n';
    const bool is_vfg = mode == L"vfg";
    backend::frayxel::Stream fx;
    std::unique_ptr<backend::vfg::Generator> vfg;
    if (is_vfg) {
      backend::vfg::Error error;
      bool cig = false;
      vfg = backend::vfg::Generator::Create({.device=gpu.device.Get(), .width=width, .height=height,
        .format=format, .model=1, .sdk_root=fs::path(argv[9]), .graphics_context_device=gpu.device.Get()}, &error, &cig);
      VfgCheck(error);
      Check(vfg != nullptr, "VFG instance");
      std::cout << "vfg_model=1 cig=" << cig << '\n';
    } else {
      Check(fx.Initialize(gpu.queue.Get(), fs::path(argv[8]), mode[2]-L'0'), "Frayxel instance");
      std::cout << "fx_sdk_version=" << fx.SdkVersion() << " fx_caps=" << fx.SdkCaps() << '\n';
    }
    std::cout << "source_resource_format=" << int(source_format) << " output_format=" << int(format) << '\n';
    auto source = gpu.Texture(width,height,source_format,D3D12_RESOURCE_STATE_COPY_DEST);
    auto upload = gpu.CreateTextureTransfer(source.Get());
    std::vector<uint8_t> frame(bytes);
    std::vector<ComPtr<ID3D12Resource>> targets;
    std::vector<TextureTransfer> transfers;
    for (unsigned j=1;j<factor;++j) {
      targets.push_back(gpu.Texture(width,height,format,D3D12_RESOURCE_STATE_COPY_DEST));
      transfers.push_back(gpu.CreateTextureTransfer(targets.back().Get()));
    }
    const auto slot_copy = [&](backend::vfg::SlotView slot, ID3D12Resource* texture, bool onto_slot) {
      Check(slot.resource != nullptr, "VFG slot");
      D3D12_TEXTURE_COPY_LOCATION tex{.pResource=texture,.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      D3D12_TEXTURE_COPY_LOCATION buf{.pResource=slot.resource,.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
      buf.PlacedFootprint=slot.footprint;
      gpu.list->CopyTextureRegion(onto_slot?&buf:&tex,0,0,0,onto_slot?&tex:&buf,nullptr);
    };
    uint64_t serial = 0;
    for (uint64_t right=0; right<frames; right+=factor,++serial) {
      input.seekg(static_cast<std::streamoff>(right*bytes));
      input.read(reinterpret_cast<char*>(frame.data()), static_cast<std::streamsize>(bytes));
      Check(bool(input), "input frame read");
      gpu.UploadTexture(source.Get(), upload, frame.data(), bytes, width*4ull);
      gpu.Transition(source.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      gpu.Submit();
      const auto start=clock_type::now();
      double producer_ms=0;
      if (is_vfg) {
        const auto current=unsigned(serial%2);
        gpu.Transition(source.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_SOURCE);
        slot_copy(vfg->InputSlot(current),source.Get(),true);
        gpu.Transition(source.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
        gpu.Submit();
        Check(SUCCEEDED(gpu.queue->Signal(vfg->InputFence(),serial+1)), "VFG input completion");
        if (!serial) continue;
        const auto producer_start=clock_type::now();
        VfgCheck(vfg->BindPair(1-current,current,serial+1,factor,factor-2));
        std::vector<backend::vfg::PhaseSubmission> submitted;
        for(unsigned j=1;j<factor;++j) {
          const auto phase=vfg->SubmitPhase(j);
          VfgCheck(phase.error);
          Check(bool(phase),"VFG phase submission");
          submitted.push_back(phase);
        }
        for(const auto& phase:submitted) VfgCheck(vfg->WaitForPhaseExport(phase));
        VfgCheck(vfg->EndPair());
        producer_ms=Ms(producer_start);
        for(unsigned j=1;j<factor;++j) {
          slot_copy(vfg->OutputSlot(j-1),targets[j-1].Get(),false);
        }
      } else {
        const auto time_ns = capture_ns.empty() ? (serial+1)*16666667ull : capture_ns[right]-capture_ns.front()+1;
        // Historical same-input benchmark explicitly measures the enhanced SDK arm.
        Check(fx.Begin(1,serial+1,time_ns,space,false,false,0,true),"Frayxel group");
        const auto producer_start=clock_type::now();
        for(unsigned j=1;j<factor;++j) {
          const auto phase=fx.Acquire({gpu.list.Get(),source.Get(),targets[j-1].Get(),factor-1,j,false});
          if (!serial) {
            Check(!phase.image,"unexpected Frayxel warmup output");
            continue;
          }
          Check(phase.image && !phase.footprint,"Frayxel actual phase");
          gpu.Transition(phase.image,phase.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
          gpu.list->CopyResource(targets[j-1].Get(),phase.image);
          gpu.Transition(phase.image,D3D12_RESOURCE_STATE_COPY_SOURCE,phase.state);
        }
        Check(fx.Recorded() && fx.ValidGroup()==bool(serial),"Frayxel recorded group mask");
        using InputPath = backend::frayxel::Stream::InputPath;
        const InputPath expected_path = typeless ? (fx.SupportsTypedViews() ? InputPath::TYPED_VIEW : InputPath::COPY)
                                                  : InputPath::DIRECT;
        Check(fx.LastInputPath() == expected_path, "actual Frayxel source path");
        std::cout << "input_path=" << static_cast<uint32_t>(fx.LastInputPath()) << " source_index=" << right << '\n';
        gpu.Transition(source.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
        gpu.Submit();
        Check(fx.End(gpu.fence.Get(),gpu.serial,true),"Frayxel GPU retirement");
        producer_ms=Ms(producer_start);
        if(!serial) continue;
      }
      for(unsigned j=1;j<factor;++j) {
        gpu.Transition(targets[j-1].Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(targets[j-1].Get(),transfers[j-1]);
        gpu.Transition(targets[j-1].Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
      }
      gpu.Submit();
      const auto full_ms=Ms(start);
      const auto usage=vram();
      for(unsigned j=1;j<factor;++j) {
        auto pixels=gpu.ReadTexture(transfers[j-1]);
        raw.write(reinterpret_cast<const char*>(pixels.data()),static_cast<std::streamsize>(pixels.size()));
        csv << right-factor << ',' << right << ',' << right-factor+j << ',' << double(j)/factor << ',' << full_ms << ',' << producer_ms << ',' << usage << '\n';
      }
      Check(raw && csv, "output write");
      std::cout << "right=" << right << " full_ms=" << full_ms << " producer_ms=" << producer_ms << " local_bytes=" << usage << '\n';
    }
    if (!is_vfg) Check(fx.Drain(),"Frayxel drain");
    std::cout << "quality_complete frames=" << frames << " factor=" << factor << '\n';
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
