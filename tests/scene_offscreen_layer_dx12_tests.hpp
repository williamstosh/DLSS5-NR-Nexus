/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included by scene_layers_dx12_tests.cpp in its test namespace.
void TestOffscreenLayers12(bool hardware) {
  constexpr auto format = DXGI_FORMAT_R8G8B8A8_UNORM;
  hud::Pictures pictures{.width = 1920, .height = 1080};
  pictures.Add({1, 1920, 1080, DXGI_FORMAT_R16G16B16A16_FLOAT});
  pictures.Add({1, 1920, 1080, DXGI_FORMAT_R16G16B16A16_FLOAT});
  pictures.Add({2, 1920, 1080, DXGI_FORMAT_R32_FLOAT});
  pictures.Add({3, 128, 128, format});
  pictures.Add({4, 960, 540, DXGI_FORMAT_R11G11B10_FLOAT});
  Check(pictures.count == 2 && pictures.Picture() == 0, "one scene plus bloom");
  pictures.Add({5, 1920, 1080, format});
  Check(pictures.Picture() == hud::layers::kSeveralPictures, "HUD is another picture");
  hud::InterfaceDraws clear, blended;
  clear.draws.cleared = true;
  clear.view = format;
  clear.clear = {1, 0, 0, 0};
  blended.draws.laid = 4;
  clear.Add(blended);
  uint32_t score = 0;
  for (uint32_t frame = 1; frame <= 3; ++frame) {
    score = hud::layers::Apartness(score, clear.draws);
    const auto layer = pictures.Joined([&](const auto& image) { return image.id == 5 ? score : 0u; });
    Check(layer == (frame == 3 ? 5 : 0), "three distinct frames of clear and blended draws");
  }
  Check(!pictures.Joined([&](const auto&) { return score; }), "ambiguous interface");
  Check(hud::layers::Apartness(score, {.solid = 3}) < hud::layers::kSureApart, "depth draw contradicts UI");

  hud::Drawing<int> scene, prefix, output;
  scene.Replace();
  prefix.Draw(Draw::Alpha, false, 6, 1);
  prefix.before = 17;
  prefix.origin = hud::Origin::OFFSCREEN;
  output.Replace();
  output.Draw(Draw::Alpha, false, 6, 1);
  output.before = 29;
  output.origin = hud::Origin::DIRECT;
  hud::Boundary<int> earlier, display;
  earlier.Add(scene);
  const auto at_copy = prefix;
  prefix.Lose();
  display.Display(output, earlier, at_copy);
  Check(display.frame.Kept() && display.before == 17 && display.origin == hud::Origin::OFFSCREEN,
        "prefix at copy wins over later reuse and direct HUD");
  display.Display(output, earlier, prefix);
  Check(display.frame.Kept() && display.before == 29 && display.origin == hud::Origin::DIRECT,
        "direct HUD survives lost offscreen source");
  output.Replace();
  display.Display(output, earlier, prefix);
  Check(!display.NothingOver() && !display.before, "lost input is not a quiet frame");
  display.Display(output, earlier, {});
  Check(display.NothingOver(), "known complete offscreen picture");
  output.Replace(true);
  display.Add(output);
  Check(!display.NothingOver(), "unresolved join is not a quiet frame");

  using Microsoft::WRL::ComPtr;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
  constexpr auto copy = D3D12_RESOURCE_STATE_COPY_SOURCE;
  d3d12_test::Gpu gpu(hardware);
  auto clean = gpu.Texture();
  auto background = gpu.Texture();
  gpu.Write(clean.Get(), 0xff);
  gpu.Write(background.Get(), 0x66);
  gpu.Transition(clean.Get(), D3D12_RESOURCE_STATE_COMMON, read);
  gpu.Transition(background.Get(), D3D12_RESOURCE_STATE_COMMON, pixel);
  auto shape = clean->GetDesc();
  shape.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
  const auto make = [&](D3D12_RESOURCE_STATES state) {
    ComPtr<ID3D12Resource> image;
    Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape, state,
                                                       nullptr, IID_PPV_ARGS(&image))), "replay texture");
    return image;
  };
  auto output_image = make(target), replay = make(read);
  ComPtr<ID3D12DescriptorHeap> rtvs, views;
  hud::ReplayViews rtv;
  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                             D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views))), "replay SRV heap");
  auto cpu = views->GetCPUDescriptorHandleForHeapStart();
  cpu.ptr += gpu.device->GetDescriptorHandleIncrementSize(heap_desc.Type);
  gpu.device->CreateShaderResourceView(background.Get(), nullptr, cpu);
  constexpr char shader[] = R"(
    Texture2D<float4> hud : register(t0);
    Texture2D<float4> scene : register(t1);
    float4 PS(float4 position : SV_Position) : SV_Target {
      const int3 p = int3(position.xy, 0);
      const float4 ui = hud.Load(p);
      // R11G11B10 supplies an implicit alpha of one. Its green channel carries coverage.
      return lerp(scene.Load(p), ui, ui.a * ui.g);
    })";
  ComPtr<ID3DBlob> code, blob;
  Check(SUCCEEDED(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0",
                             0, 0, &code, nullptr)), "interface compositor");
  namespace api = reshade::api;
  namespace metadata = renodx::addons::dlss5::scene_feed::shader_dx12;
  const api::shader_desc pixel_shader{.code = code->GetBufferPointer(), .code_size = code->GetBufferSize()};
  const D3D12_SHADER_BYTECODE screen = ::scene_feed::dxbc::ScreenVS;
  api::shader_desc vertex_shader{.code = screen.pShaderBytecode, .code_size = screen.BytecodeLength};
  const api::pipeline_subobject graphics[]{
      {.type = api::pipeline_subobject_type::vertex_shader, .count = 1, .data = &vertex_shader}};
  const auto ordinary = metadata::Read(pixel_shader, graphics);
  Check(ordinary.reflected && ordinary.count == 2 && !ordinary.graphics_writes, "read-only compositor");
  constexpr char writing_vertex[] = R"(
    RWByteAddressBuffer side_effect : register(u1);
    float4 VS(uint vertex : SV_VertexID) : SV_Position {
      side_effect.Store(vertex * 4, vertex);
      return float4(0, 0, 0, 1);
    })";
  ComPtr<ID3DBlob> writing;
  Check(SUCCEEDED(D3DCompile(writing_vertex, sizeof(writing_vertex) - 1, nullptr, nullptr, nullptr,
                            "VS", "vs_5_0", 0, 0, &writing, nullptr)), "vertex UAV shader");
  vertex_shader = {.code = writing->GetBufferPointer(), .code_size = writing->GetBufferSize()};
  const auto unsafe = metadata::Read(pixel_shader, graphics);
  Check(unsafe.graphics_writes && unsafe.count == ordinary.count, "vertex UAV blocks replay without changing pixel reads");
  const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2};
  D3D12_ROOT_PARAMETER table{};
  table.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  table.DescriptorTable = {1, &range};
  const D3D12_ROOT_SIGNATURE_DESC layout{1, &table};
  ComPtr<ID3D12RootSignature> signature;
  Check(SUCCEEDED(D3D12SerializeRootSignature(&layout, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
        && SUCCEEDED(gpu.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                     IID_PPV_ARGS(&signature))), "compositor layout");
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
  pso.pRootSignature = signature.Get();
  pso.VS = ::scene_feed::dxbc::ScreenVS;
  pso.PS = {code->GetBufferPointer(), code->GetBufferSize()};
  pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  pso.SampleMask = UINT_MAX;
  pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  pso.RasterizerState.DepthClipEnable = TRUE;
  pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  pso.NumRenderTargets = 1;
  pso.RTVFormats[0] = format;
  pso.SampleDesc.Count = 1;
  ComPtr<ID3D12PipelineState> pipeline;
  Check(SUCCEEDED(gpu.device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline))), "compositor pipeline");
  auto game_pixels = gpu.CreateTextureTransfer(output_image.Get());
  auto result_pixels = gpu.CreateTextureTransfer(replay.Get());
  enum class Mode { APART, SUBSTITUTE, APART_RGB };
  for (const auto mode : {Mode::APART, Mode::SUBSTITUTE, Mode::APART_RGB}) {
    const bool substituted = mode == Mode::SUBSTITUTE;
    const bool rgb = mode == Mode::APART_RGB;
    shape.Format = rgb ? DXGI_FORMAT_R11G11B10_FLOAT : format;
    clear.view = shape.Format;
    clear.clear[1] = rgb ? 0.f : 1.f;  // Test RGB coverage and RGBA alpha separately.
    Check(hud::Pictures::InputFormat(clear.view) == shape.Format, "offscreen clear RTV rejected");
    auto layer = make(target);
    auto held = gpu.Texture(8, 8, shape.Format, read);
    auto source_pixels = gpu.CreateTextureTransfer(layer.Get());
    Check(rtv.Prepare(gpu.device.Get(), rtvs, replay.Get(), output_image.Get(), format, layer.Get(), clear.view),
          "replay RTVs");
    gpu.device->CreateShaderResourceView(layer.Get(), nullptr, views->GetCPUDescriptorHandleForHeapStart());
    auto* list = gpu.list.Get();
    constexpr float green[4]{0, 1, 0, 1};
    list->ClearRenderTargetView(rtv.layer, green, 0, nullptr);
    gpu.Transition(layer.Get(), target, pixel);
    list->OMSetRenderTargets(1, &rtv.output, FALSE, nullptr);
    list->SetPipelineState(pipeline.Get());
    list->SetGraphicsRootSignature(signature.Get());
    list->SetDescriptorHeaps(1, views.GetAddressOf());
    list->SetGraphicsRootDescriptorTable(0, views->GetGPUDescriptorHandleForHeapStart());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VIEWPORT viewport{0, 0, 8, 8, 0, 1};
    const D3D12_RECT rect{0, 0, 8, 8};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &rect);
    const auto draw = [&] { list->DrawInstanced(3, 1, 0, 0); };
    rtv.Record(list, layer.Get(), pixel, held.Get(), replay.Get(), clear.clear.data(),
               substituted ? clean.Get() : nullptr, draw);
    draw();
    gpu.Transition(layer.Get(), pixel, copy);
    gpu.Transition(output_image.Get(), target, copy);
    gpu.Transition(replay.Get(), read, copy);
    gpu.RecordTextureReadback(layer.Get(), source_pixels);
    gpu.RecordTextureReadback(output_image.Get(), game_pixels);
    gpu.RecordTextureReadback(replay.Get(), result_pixels);
    gpu.Transition(layer.Get(), copy, target);
    gpu.Transition(output_image.Get(), copy, target);
    gpu.Transition(replay.Get(), copy, read);
    gpu.Submit();
    const auto source = gpu.ReadTexture(source_pixels);
    const auto game = gpu.ReadTexture(game_pixels);
    const auto result = gpu.ReadTexture(result_pixels);
    const std::vector<uint32_t> expected(64, 0xff00ff00u);
    // In R11G11B10 the exponent of 1.0 green starts at bit 11 + 6.
    const std::vector<uint32_t> original(64, rgb ? (15u << 17) : 0xff00ff00u);
    Check(!std::memcmp(source.data(), original.data(), source.size())
              && !std::memcmp(game.data(), expected.data(), game.size()),
          "original layer, application RTV and bindings restored");
    Check(result == std::vector<uint8_t>(256, substituted ? 0xff : 0x66), "private HUD-less composite");
  }

  // A game may bind a typed HDR view of a typeless texture, then copy it
  // straight to the swap chain. The saved image must have the display type.
  namespace observer = renodx::addons::dlss5::bridge::layers12;
  for (auto view : {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}) {
    const bool packed = view == DXGI_FORMAT_R10G10B10A2_UNORM;
    shape.Format = packed ? DXGI_FORMAT_R10G10B10A2_TYPELESS : DXGI_FORMAT_R16G16B16A16_TYPELESS;
    auto layer = make(target);
    const D3D12_RENDER_TARGET_VIEW_DESC typed{view, D3D12_RTV_DIMENSION_TEXTURE2D};
    gpu.device->CreateRenderTargetView(layer.Get(), &typed, rtv.layer);
    const auto snapshot = observer::PictureShape(layer->GetDesc(), typed.Format);
    auto display = shape;
    display.Format = view;
    Check(snapshot.Format == view && observer::SameImage(snapshot, display)
              && observer::PictureShape(shape, format).Format == shape.Format,
          "HDR snapshot must follow its actual view family");
    std::vector<observer::Snapshot> pool;
    auto saved = observer::AcquireFromPool(pool, gpu.device.Get(), snapshot, false);
    constexpr float green[]{0, 1, 0, 1}, red[]{1, 0, 0, 1};
    gpu.list->ClearRenderTargetView(rtv.layer, green, 0, nullptr);
    Check(saved && observer::RecordCopy(*saved, layer.Get(), target, gpu.list.Get(),
                                        d3d12_test::submission::ObserveRecording(gpu.list.Get())), "HDR layer snapshot");
    gpu.list->ClearRenderTargetView(rtv.layer, red, 0, nullptr);
    auto pixels = gpu.CreateTextureTransfer(saved->image.Get());
    gpu.Transition(saved->image.Get(), read, copy);
    gpu.RecordTextureReadback(saved->image.Get(), pixels);
    gpu.Submit();
    const auto result = gpu.ReadTexture(pixels);
    const uint64_t expected = packed ? 0xc00ffc00u : 0x3c0000003c000000ull;
    const size_t stride = packed ? 4 : 8;
    for (size_t i = 0; i < result.size(); i += stride) {
      Check(!std::memcmp(result.data() + i, &expected, stride), "typed HDR snapshot lost pre-overlay pixels");
    }
  }

  // The two images have identical format and size but differ everywhere.
  // Only retired comparisons count towards RedrawLastCopy.
  hud::layers::Detector detector;
  gpu.Transition(output_image.Get(), target, D3D12_RESOURCE_STATE_PRESENT);
  for (uint64_t frame = 1; frame <= 10; ++frame) {
    const auto slot = static_cast<uint32_t>((frame - 1) % hud::layers::Detector::kSlots);
    Check(!detector.Record(gpu.device.Get(), gpu.list.Get(), slot, frame, gpu.fence->GetCompletedValue(),
                           {.picture = output_image.Get(), .candidate = replay.Get()}), "different display curve accepted");
    if (frame == 3) {
      Check(!detector.Spread(), "one change triggered a display redraw");
    }
    gpu.Submit();
    detector.Submitted(slot, gpu.serial);
  }
  Check(detector.Spread(), "persistent whole-picture differences require a display redraw");

  // Closing the output can precede both the producer's last Reset and
  // the independent consumer's read fence. Another output may still hold
  // a reference, or append new scratch images while those two are busy.
  struct Copy {
    ComPtr<ID3D12Resource> image;
    ComPtr<ID3D12DescriptorHeap> views;
    ComPtr<ID3D12Fence> reader;
    bool Reusable() const {
      return (!reader || reader->GetCompletedValue() >= 1)
          && d3d12_test::submission::ResourceReleasable(image.Get());
    }
  };
  using Snapshot = std::shared_ptr<Copy>;
  hud::SnapshotRetirement<Snapshot, 4> retirement;
  std::mutex mutex;
  std::vector<Snapshot> copies{std::make_shared<Copy>(), std::make_shared<Copy>(), std::make_shared<Copy>()};
  std::vector<Snapshot> targets{std::make_shared<Copy>()};
  copies[0]->image = gpu.Texture();
  gpu.Write(copies[0]->image.Get(), 0x44);
  d3d12_test::submission::TrackUse(gpu.list.Get(), copies[0]->image.Get(),
                                  d3d12_test::submission::UseKind::kIndependentGuide);
  auto other_output = copies[1];
  targets[0]->image = replay;
  targets[0]->views = std::move(rtvs);
  ComPtr<ID3D12Fence> reader;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&reader))), "layer reader fence");
  targets[0]->reader = reader;
  std::weak_ptr<Copy> recording = copies[0], held_target = targets[0], idle = copies[2];
  retirement.Collect(mutex, copies, targets, true);
  Check(retirement.pending && idle.expired() && !recording.expired() && !held_target.expired(),
        "only the idle layer can retire at exit");
  copies.emplace_back(std::make_shared<Copy>());
  gpu.Submit();
  retirement.Collect(mutex, copies, targets);
  Check(retirement.pending && recording.expired() && !held_target.expired() && copies.front() == other_output,
        "recording retired before remaining readers");
  other_output.reset();
  Check(SUCCEEDED(reader->Signal(1)), "finish layer reader");
  retirement.Collect(mutex, copies, targets);
  Check(!retirement.pending && held_target.expired() && copies.size() == 1 && targets.empty(),
        "retire last layer and preserve a newer output's cache");
}
