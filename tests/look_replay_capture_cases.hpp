#pragma once

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace look_replay_capture_cases {

inline int Run() {
  namespace sc = renodx::addons::dlss5::screenshot;
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    Check(renodx::utils::directx::Initialize(), "native DXGI/D3D12 entry points");
    Gpu gpu;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "queue completion hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "command-list lineage hooks");

    constexpr auto read_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr std::array formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_FLOAT};
    constexpr std::array words{uint16_t{0x3400}, uint16_t{0xB000}, uint16_t{0x3C00}};
    constexpr std::array names{'S', 'M', 'D'};
    std::array<ComPtr<ID3D12Resource>, formats.size()> textures;
    std::array<std::vector<uint16_t>, formats.size()> expected;
    std::array<sc::UpscaledReplayPlane, 5> planes{};
    for (size_t i = 0; i != textures.size(); ++i) {
      textures[i] = gpu.Texture(8, 8, formats[i], D3D12_RESOURCE_STATE_COPY_DEST);
      auto transfer = gpu.CreateTextureTransfer(textures[i].Get());
      auto& data = expected[i];
      data.assign(static_cast<size_t>(transfer.row_bytes) * transfer.rows / sizeof(data[0]), words[i]);
      gpu.UploadTexture(textures[i].Get(), transfer, reinterpret_cast<const uint8_t*>(data.data()),
                        data.size() * sizeof(data[0]), transfer.row_bytes);
      gpu.Transition(textures[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, read_state);
      planes[i] = {.resource = textures[i].Get(), .state = read_state};
    }
    gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);

    constexpr uint32_t requested = 36;
    const auto parent = std::filesystem::current_path();
    Check(sc::StartUpscaledReplay(parent, requested), "start bounded source");
    sc::UpscaledReplayContext c{
        .source = 1, .source_generation = 7, .sequence = 30, .output = 2, .output_epoch = 9, .source_ns = 7000000000ull,
        .color_rect = {0, 0, 8, 8}, .motion_rect = {0, 0, 8, 8}, .depth_rect = {0, 0, 8, 8},
        .application_color_rect = {0, 0, 8, 8}, .input_width = 8, .input_height = 8, .output_width = 8, .output_height = 8,
        .create_flags = 1, .encoding = 1, .motion_scale_x = 1.f, .motion_scale_y = 1.f,
        .jitter_x = -.125f, .jitter_y = .375f, .pre_exposure = 1.f, .exposure_scale = 1.f,
        .reference_white_nits = 203.f, .codec_divisor = 1.f, .has_jitter = true,
        .hdr = {.norm_attack_stops = 4.f, .norm_release_stops = .5f, .codec_mode = 3}};
    std::array<ComPtr<ID3D12CommandAllocator>, requested> allocators;
    std::array<ComPtr<ID3D12GraphicsCommandList>, requested> lists;
    for (uint32_t i = 0; i != requested; ++i) {
      Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[i]))),
            "held allocator");
      Check(SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[i].Get(), nullptr,
                                                  IID_PPV_ARGS(&lists[i]))), "held list");
      if (!sc::RecordUpscaledReplay(gpu.device.Get(), lists[i].Get(), c, planes)) {
        throw std::runtime_error("contiguous frame " + std::to_string(i) + " rejected: " + sc::ReadUpscaledReplay().reason);
      }
      Check(SUCCEEDED(lists[i]->Close()), "close held list");
      ID3D12CommandList* submitted[]{lists[i].Get()};
      gpu.queue->ExecuteCommandLists(1, submitted);
      sc::OnPresent(i + 1, true);
      Check(sc::ReadUpscaledReplay().saved == 0, "must not export a replayable recording");
      ++c.sequence;
      c.source_ns += 13'541'234;
    }
    gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);
    sc::OnPresent(requested + 1, true);
    Check(sc::ReadUpscaledReplay().saved == 0, "completed fence alone does not retire held lists");
    for (uint32_t i = 0; i != requested; ++i) {
      Check(SUCCEEDED(allocators[i]->Reset()) && SUCCEEDED(lists[i]->Reset(allocators[i].Get(), nullptr)),
            "retire actual recording");
    }
    submission::PruneCompletedGenerations();
    for (int i = 0; i != 500 && sc::ReadUpscaledReplay().saved < requested; ++i) {
      sc::OnPresent(requested + 2 + i, true);
      Sleep(2);
    }
    const auto captured = sc::ReadUpscaledReplay();
    Check(std::string_view(captured.phase) == "complete" && captured.recorded == requested && captured.saved == requested,
          "all contiguous real GPU copies should drain after retirement");
    for (uint32_t i = 0; i != requested; ++i) {
      const auto prefix = "frame-" + std::to_string(i);
      std::ifstream meta(captured.directory / (prefix + ".meta"), std::ios::binary);
      const std::string fields{std::istreambuf_iterator<char>(meta), {}};
      Check(fields.ends_with("complete=1\n") && fields.find("sequence=" + std::to_string(30 + i) + "\n") != std::string::npos
            && fields.find("source_ns=" + std::to_string(7000000000ull + 13'541'234ull * i) + "\n") != std::string::npos,
            "full contiguous source identity");
      for (size_t plane = 0; plane != names.size(); ++plane) {
        std::ifstream input(captured.directory / (prefix + "." + names[plane] + ".raw"), std::ios::binary);
        const std::vector<char> bytes{std::istreambuf_iterator<char>(input), {}};
        const auto& want = expected[plane];
        Check(bytes.size() == want.size() * sizeof(want[0]) && std::memcmp(bytes.data(), want.data(), bytes.size()) == 0,
              "replay plane payload changed");
      }
    }

    Check(sc::StartUpscaledReplay(parent, requested), "start true duplicate submission negative control");
    Check(sc::RecordUpscaledReplay(gpu.device.Get(), lists[0].Get(), c, planes), "record duplicate probe");
    Check(SUCCEEDED(lists[0]->Close()), "close duplicate probe");
    ID3D12CommandList* submitted[]{lists[0].Get()};
    gpu.queue->ExecuteCommandLists(1, submitted);
    gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);
    gpu.queue->ExecuteCommandLists(1, submitted);
    gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);
    Check(SUCCEEDED(allocators[0]->Reset()) && SUCCEEDED(lists[0]->Reset(allocators[0].Get(), nullptr)),
          "retire twice-executed recording");
    submission::PruneCompletedGenerations();
    sc::OnPresent(requested + 600, true);
    const auto replayed = sc::ReadUpscaledReplay();
    Check(replayed.saved == 0 && std::string_view(replayed.reason) == "recording_not_retired_once",
          "actually replayed copy must not be exported");
    std::cout << "PASS look-chain-replay-capture evidence=WARP 36 contiguous retained recordings 108 exact plane readbacks; "
                 "no early publication; true duplicate rejected\n";
    std::cout.flush();
    ExitProcess(0);
  } catch (const std::exception& error) {
    std::cerr << "FAIL look-chain-replay-capture: " << error.what() << '\n';
    std::cerr.flush();
    ExitProcess(1);
  }
}

}  // namespace look_replay_capture_cases
