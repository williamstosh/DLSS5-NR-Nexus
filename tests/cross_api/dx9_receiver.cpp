/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Test-only replacement for the x64 carrier. Open the real producer's NT
// exports, verify pixels after GPU completion, and never create an output.
#include "../../bridge/protocol.hpp"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <memory>
#include <vector>

static_assert(sizeof(void*) == 8);

namespace {
using Microsoft::WRL::ComPtr;
using namespace renodx::addons::dlss5::bridge;

int Receive(SharedSession* shared, FILE* report) {
  auto* session = &shared->base;
  auto fail = [&](int line, HRESULT error) {
    std::fprintf(report, "receiver failed at line %d hr=%08lx\n", line, static_cast<unsigned long>(error));
    session->Report(Status::IMPORT_FAILED, error);
    return 1;
  };
#define CHECK(test) do { if (!(test)) return fail(__LINE__, E_FAIL); } while (false)
#define HR(call) do { if (const auto hr = (call); FAILED(hr)) return fail(__LINE__, hr); } while (false)

  session->Report(Status::OPENING);
  const auto route = session->route;
  const bool scene = SceneChannel(route);
  CHECK(!scene || shared->Extended());
  CHECK(ValidRoute(route) && route.api == Api::D3D9 && route.format == DXGI_FORMAT_B8G8R8A8_UNORM);
  CHECK(route.color == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  DWORD source = 0;
  GetWindowThreadProcessId(reinterpret_cast<HWND>(route.source_window), &source);
  CHECK(source == route.source_pid && GetProcessId(Inherited(route.source)) == route.source_pid);

  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter3> adapter;
  ComPtr<ID3D12Device> device;
  HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
  HR(factory->EnumAdapterByLuid(route.luid, IID_PPV_ARGS(&adapter)));
  HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> finished;
  const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
  HR(device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)));
  HR(device->CreateCommandList(0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
  HR(list->Close());
  HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&finished)));
  std::array<ComPtr<ID3D12Resource>, SLOT_COUNT> textures;
  std::array<ComPtr<ID3D12Fence>, SLOT_COUNT> ready;
  for (size_t i = 0; i < SLOT_COUNT; ++i) {
    HR(device->OpenSharedHandle(Inherited(route.textures[i]), IID_PPV_ARGS(&textures[i])));
    HR(device->OpenSharedHandle(Inherited(route.fences[i]), IID_PPV_ARGS(&ready[i])));
    const auto desc = textures[i]->GetDesc();
    CHECK(desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1);
    CHECK(desc.Format == route.format && desc.Width == route.width && desc.Height == route.height);
  }

  // Two individually aligned pixels exercise opposite edges without including
  // a full-frame readback in the source's timing and memory measurements.
  constexpr UINT STRIDE = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  ComPtr<ID3D12Resource> readback;
  // Each source slot exports two motion fields, two depth planes and the
  // pre-UI layer. Read these at the same fence value as the base color.
  struct Plane {
    OwnedHandle handle;
    ComPtr<ID3D12Resource> texture;
  };
  std::array<std::array<Plane, 5>, SLOT_COUNT> images{};
  UINT received = 0;
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC buffer{
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = STRIDE * (scene ? 7u : 2u), .Height = 1, .DepthOrArraySize = 1,
      .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };
  HR(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                     nullptr, IID_PPV_ARGS(&readback)));
  OwnedHandle wait(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  CHECK(wait);
  const HANDLE events[] = {Inherited(route.source), Inherited(route.stop), Inherited(route.wake)};
  uint64_t done = 0;
  std::vector<double> receive;
  std::vector<double> source_delay;
  std::vector<uint64_t> sequences;
  if (scene) {
    InterlockedExchange(&session->depth_requested, static_cast<LONG>(DepthDemand::FLOAT32));
    InterlockedExchange(&session->motion_requested, 1);
    InterlockedExchange(&session->camera_requested, 1);
    InterlockedExchange(&session->discover_requested, 1 | Session::HUDLESS);
  }
  session->Report(Status::RUNNING);
  for (;;) {
    InterlockedIncrement(&session->heartbeat);
    const auto result = WaitForMultipleObjects(3, events, FALSE, 1000);
    if (result == WAIT_OBJECT_0 + 1) break;
    if (result == WAIT_TIMEOUT) continue;
    CHECK(result == WAIT_OBJECT_0 + 2);
    for (size_t i = 0; i < SLOT_COUNT; ++i) {
      auto& box = session->slots[i];
      if (!box.Claim(Owner::POSTED, Owner::RECEIVER)) continue;
      const auto frame = box.frame;
      CHECK(frame.sequence && frame.sequence <= UINT16_MAX && frame.ready_value);
      CHECK(frame.source_qpc > 0 && frame.source_qpc <= frame.submitted_qpc);
      HR(ready[i]->SetEventOnCompletion(frame.ready_value, wait.get()));
      CHECK(WaitForSingleObject(wait.get(), 3000) == WAIT_OBJECT_0);
      const auto completed = ready[i]->GetCompletedValue();
      CHECK(completed != UINT64_MAX && completed >= frame.ready_value);

      HR(allocator->Reset());
      HR(list->Reset(allocator.Get(), nullptr));
      D3D12_RESOURCE_BARRIER barrier{};
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Transition = {textures[i].Get(), 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
      list->ResourceBarrier(1, &barrier);
      const D3D12_TEXTURE_COPY_LOCATION from{
          .pResource = textures[i].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      for (unsigned point = 0; point < 2; ++point) {
        const D3D12_TEXTURE_COPY_LOCATION to{
            .pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {STRIDE * point, {route.format, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
        const UINT x = (point ? route.width - 1 : 0);
        const UINT y = (point ? route.height - 1 : 0);
        const D3D12_BOX area{x, y, 0, x + 1, y + 1, 1};
        list->CopyTextureRegion(&to, 0, 0, 0, &from, &area);
      }
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
      list->ResourceBarrier(1, &barrier);
      if (scene && frame.sequence > 1) {
        const auto& next = shared->extra[i].other;
        CHECK(frame.depth.camera.world_to_clip[15] == frame.sequence && frame.scene.jitter_known == 1);
        CHECK(frame.scene.jitter_v == (frame.sequence % 2 ? .25f / route.height : 0.f));
        CHECK(frame.scene.has_depth && frame.scene.width == route.width - 2 && frame.scene.height == route.height - 1);
        CHECK(ValidCandidate(route, frame.candidate) && ValidCandidate(route, next.motion));
        CHECK(frame.candidate.key == 101 && frame.candidate.width == route.width - 4
              && frame.candidate.height == route.height - 3 && frame.candidate.reference == frame.sequence - 1);
        CHECK(next.motion.key == 201 && next.motion.reference == frame.sequence - 1);
        CHECK(ValidDepth(route, frame.depth) && !frame.depth.reversed && frame.depth.resource_generation == 102);
        CHECK(ValidDepth(route, next.depth) && next.depth.reversed && next.depth.resource_generation == 202);
        CHECK(next.facts.reversed_known && next.facts.other_reversed_known && next.facts.jitter_known);
        CHECK(box.layer == Mailbox::HUDLESS);
        const uint64_t handles[]{frame.candidate.texture, next.motion.texture, frame.depth.texture,
                                 next.depth.texture, session->hudless[i]};
        const DXGI_FORMAT formats[]{DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32_FLOAT,
                                    DXGI_FORMAT_R32_FLOAT, route.format};
        for (UINT n = 0; n < std::size(handles); ++n) {
          auto& plane = images[i][n];
          auto* handle = Inherited(handles[n]);
          if (!plane.handle) {
            plane.handle.reset(handle);
            HR(device->OpenSharedHandle(handle, IID_PPV_ARGS(&plane.texture)));
          }
          CHECK(plane.handle.get() == handle && plane.texture->GetDesc().Format == formats[n]);
          barrier.Transition = {plane.texture.Get(), 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
          list->ResourceBarrier(1, &barrier);
          const D3D12_TEXTURE_COPY_LOCATION src{
              .pResource = plane.texture.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
          const D3D12_TEXTURE_COPY_LOCATION dst{
              .pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
              .PlacedFootprint = {STRIDE * (n + 2), {formats[n], 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
          const D3D12_BOX pixel{0, 0, 0, 1, 1, 1};
          list->CopyTextureRegion(&dst, 0, 0, 0, &src, &pixel);
          std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
          list->ResourceBarrier(1, &barrier);
        }
      }
      HR(list->Close());
      ID3D12CommandList* submitted = list.Get();
      queue->ExecuteCommandLists(1, &submitted);
      HR(queue->Signal(finished.Get(), ++done));
      HR(finished->SetEventOnCompletion(done, wait.get()));
      CHECK(WaitForSingleObject(wait.get(), 3000) == WAIT_OBJECT_0 && finished->GetCompletedValue() == done);
      void* data = nullptr;
      HR(readback->Map(0, nullptr, &data));
      const auto first = static_cast<const uint32_t*>(data)[0];
      const auto last = static_cast<const uint32_t*>(data)[STRIDE / sizeof(uint32_t)];
      if (scene && frame.sequence > 1) {
        const auto* row = static_cast<const uint32_t*>(data);
        constexpr auto step = STRIDE / sizeof(uint32_t);
        const bool odd = frame.sequence % 2 != 0;
        CHECK(row[2 * step] == (odd ? 0x00003c00u : 0x3c000000u));
        const auto* values = static_cast<const float*>(data);
        CHECK(values[3 * step] == (odd ? 0.f : 1.f) && values[3 * step + 1] == (odd ? 1.f : 0.f));
        CHECK(std::abs(values[4 * step] - (odd ? .75f : .5f)) < 1e-6f);
        CHECK(values[5 * step] == (odd ? 1.f : 0.f));
        CHECK(row[6 * step] == (0xff920000u | frame.sequence));
        ++received;
      }
      readback->Unmap(0, nullptr);
      const auto expected = 0xff400000u | static_cast<unsigned>(frame.sequence);
      if (first != expected || last != (expected ^ 0x00ffffffu)) {
        std::fprintf(report, "sequence=%llu got=%08x/%08x expected=%08x/%08x\n",
                     frame.sequence, first, last, expected, expected ^ 0x00ffffffu);
        return fail(__LINE__, E_INVALIDARG);
      }
      // Exclude the 25 producer warmup frames by original sequence, even on
      // delayed 9Ex captures and when the source replaces a pending frame.
      if (frame.sequence > 25) {
        receive.push_back((Counter() - frame.submitted_qpc) * 1e3 / route.frequency);
        source_delay.push_back((frame.submitted_qpc - frame.source_qpc) * 1e3 / route.frequency);
      }
      sequences.push_back(frame.sequence);
      box.Publish(Owner::FREE);
    }
  }
  CHECK(!receive.empty() && session->submitted > session->replaced);
  CHECK(sequences.size() == static_cast<size_t>(session->submitted - session->replaced));
  std::sort(sequences.begin(), sequences.end());
  CHECK(std::adjacent_find(sequences.begin(), sequences.end()) == sequences.end());
  std::sort(receive.begin(), receive.end());
  std::sort(source_delay.begin(), source_delay.end());
  const auto memory = SampleProcessMemory(GetCurrentProcess(), CurrentAddressSpace());
  const auto gpu = SampleGpuMemory(adapter.Get());
  CHECK((memory.valid & ProcessMemory::COUNTERS) && (gpu.valid & GpuMemory::LOCAL));
  const auto n = receive.size();
  std::fprintf(report, "verified=%zu samples=%zu first=%llu last=%llu app=%lu helper=%lu "
                       "source_p50=%.4f source_p95=%.4f receive_p50=%.4f receive_p95=%.4f "
                       "helper_commit=%llu helper_vram=%llu scene_pixels=%u\n",
               sequences.size(), n, sequences.front(), sequences.back(), source, GetCurrentProcessId(),
               source_delay[n / 2], source_delay[n * 95 / 100], receive[n / 2], receive[n * 95 / 100],
               memory.private_commit_bytes, gpu.local_usage, received);
  CHECK(std::fflush(report) == 0);
  session->Report(Status::STOPPED);
  return 0;
}
}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command, int) {
  using namespace renodx::addons::dlss5::bridge;
  constexpr wchar_t prefix[] = L"--session ";
  if (!command || std::wcsncmp(command, prefix, std::size(prefix) - 1) != 0) return ERROR_BAD_ARGUMENTS;
  wchar_t* end = nullptr;
  const auto value = std::wcstoull(command + std::size(prefix) - 1, &end, 10);
  if (!value || value > UINT32_MAX || !end || *end) return ERROR_BAD_ARGUMENTS;
  OwnedHandle mapping(Inherited(value));
  MappedSession session(static_cast<Session*>(MapViewOfFile(mapping.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
                                                            sizeof(SharedSession))));
  if (!session) return ERROR_INVALID_HANDLE;
  // The launcher sets the working directory to the isolated test carrier.
  char name[64]{};
  sprintf_s(name, "receiver-%lu.log", GetCurrentProcessId());
  FILE* file = nullptr;
  if (fopen_s(&file, name, "wx") != 0) return ERROR_OPEN_FAILED;
  std::unique_ptr<FILE, decltype(&std::fclose)> report(file, std::fclose);
  return Receive(reinterpret_cast<SharedSession*>(session.get()), file);
}
