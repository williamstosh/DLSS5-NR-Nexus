/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// The application and recipient share a process in this fixture. The
// snapshot, application submission, mailbox, NT handle and GPU copy are real.
void TestBridgeLayers12(bool hardware) {
  namespace bridge = renodx::addons::dlss5::bridge;
  namespace observer = bridge::layers12;
  namespace submission = renodx::addons::dlss5::submission;
  using Microsoft::WRL::ComPtr;
  constexpr auto format = DXGI_FORMAT_R8G8B8A8_UNORM;
  constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
  d3d12_test::Gpu gpu(hardware);
  auto display = gpu.Texture();
  auto shape = display->GetDesc();
  shape.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  ComPtr<ID3D12Resource> source;
  Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
      common, nullptr, IID_PPV_ARGS(&source))), "Bridge application offscreen image");
  gpu.Write(source.Get(), 0x3c);
  gpu.Transition(source.Get(), common, target);
  gpu.Submit();

  auto& stream = observer::stream;
  stream.sources = std::make_shared<observer::Sources>();
  auto& screen = stream.buffers.emplace_back(std::make_shared<observer::Output>());
  screen->display = true;
  screen->shape = display->GetDesc();
  screen->buffer = reinterpret_cast<uintptr_t>(display.Get());
  screen->sources = stream.sources;
  const auto picture = observer::Learn(*screen, reinterpret_cast<uintptr_t>(source.Get()), false);
  Check(picture && observer::SameImage(picture->shape, screen->shape), "Bridge follows compatible offscreen copy");
  observer::Recording record;
  auto& scene = record.writes[picture];
  scene.Replace();
  Check(scene.Draw(Draw::Alpha, false, 6, 1), "Bridge first HUD boundary");
  scene.before = observer::AcquireFromPool(observer::snapshots, gpu.device.Get(), shape, false);
  scene.origin = hud::Origin::OFFSCREEN;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  constexpr auto direct = D3D12_COMMAND_LIST_TYPE_DIRECT;
  Check(SUCCEEDED(gpu.device->CreateCommandAllocator(direct, IID_PPV_ARGS(&allocator)))
        && SUCCEEDED(gpu.device->CreateCommandList(0, direct, allocator.Get(), nullptr, IID_PPV_ARGS(&list))),
        "Bridge application list");
  Check(scene.before && observer::RecordCopy(*scene.before, source.Get(), target, list.Get(),
      submission::ObserveRecording(list.Get())), "Bridge HUD-less snapshot");
  auto& final = record.writes[screen];
  final.Replace();
  observer::LastCopy(record, final, picture);
  final.sampled = true;
  scene.Lose();
  Check(SUCCEEDED(list->Close()), "Bridge application list close");
  ID3D12CommandList* lists[]{list.Get()};
  observer::Execute(gpu.queue.Get(), 1, lists, true, [](auto* queue, UINT count, ID3D12CommandList* const* batch) {
    queue->ExecuteCommandLists(count, batch);
  });
  observer::Merge(record, reinterpret_cast<uintptr_t>(gpu.queue.Get()));
  bool quiet = true;
  auto image = stream.Take(screen->buffer, quiet);
  Check(!quiet && image && stream.origin == hud::Origin::OFFSCREEN && !image->Reusable(),
        "Bridge submitted offscreen snapshot survives subsequent writes and replay");
  Check(!picture->redraw.load(), "Bridge same-size input initially needs no replay");
  stream.RedrawLast();
  Check(picture->redraw.load(), "Bridge display-wide difference targets only the submitted offscreen image");
  picture->redraw.store(false);
  Check(!stream.Take(screen->buffer, quiet) && !quiet, "Bridge does not reuse the previous frame");
  stream.RedrawLast();
  Check(!picture->redraw.load(), "Bridge ignores feedback after the previous picture expired");
  observer::Recording other_queue;
  other_queue.writes[picture].Replace();
  observer::Merge(other_queue, 2, false);
  observer::Merge(record, 1);
  Check(!stream.Take(screen->buffer, quiet) && !quiet, "Bridge cannot borrow another queue's input or declare it quiet");
  observer::Merge(record, 1);
  other_queue.writes[screen].Replace();
  observer::Merge(other_queue, 2, false);
  Check(!stream.Take(screen->buffer, quiet) && !quiet, "Bridge foreign display write expires the selected snapshot");
  record = {};
  submission::OnCommandListDestroyed(list.Get());
  list.Reset();

  bridge::Channel channel;
  auto* mapping = MapViewOfFile(channel.mapping.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(bridge::Session));
  Check(mapping != nullptr, "Bridge HUD-less mapping");
  channel.session.reset(::new (mapping) bridge::Session{});
  channel.depth_recipient.store(GetCurrentProcess());
  auto& session = *channel.session;
  session.route.api = bridge::Api::D3D12;
  session.route.scene_channel = bridge::Route::SCENE;
  session.route.format = format;
  session.route.width = 8;
  session.route.height = 8;
  session.discover_requested = bridge::Session::HUDLESS;
  session.source_sequence = 11;
  session.slots[0].frame.sequence = 11;
  bridge::ScenePlaneExports exports;
  bridge::DepthSend12 writer;
  bridge::SceneRequestWindow receiver;
  gpu.Transition(source.Get(), target, common);
  gpu.Write(source.Get(), 0xed);
  const auto sent = writer.RecordHudless(channel, exports, gpu.device.Get(), gpu.list.Get(), 0,
                                         image->image.Get(), read, {}, image);
  session.PublishHudless(0, sent);
  bridge::OwnedHandle recipient(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(receiver.Hudless(session, 0))));
  Check(bridge::SceneLayers(session.route) && sent && recipient && !receiver.NothingOver(session, 0),
        "Bridge exports HUD-less without motion or depth");
  gpu.Submit();
  image.reset();
  observer::Stop();
  Check(observer::retirement.pending && !observer::snapshots.empty(), "Bridge export retains its slot snapshot");
  writer.Release(0, true);
  observer::Collect();
  Check(!observer::retirement.pending && observer::snapshots.empty(), "Bridge completed snapshot retired");
  ComPtr<ID3D12Resource> received;
  Check(SUCCEEDED(gpu.device->OpenSharedHandle(recipient.get(), IID_PPV_ARGS(&received))), "Bridge HUD-less import");
  gpu.ExpectPixels(source.Get(), 0xed);
  gpu.ExpectPixels(received.Get(), 0x3c);
  Check(receiver.Withdraw(session), "Bridge HUD-less request withdrawn");
  session.discover_requested = bridge::Session::HUDLESS;
  Check(!receiver.Hudless(session, 0), "Bridge stale image filtered after reactivation");
  session.slots[0].frame.sequence = 12;
  session.PublishHudless(0, 0, true);
  Check(receiver.NothingOver(session, 0) && !receiver.Hudless(session, 0), "Bridge quiet frame uses source color");
}
