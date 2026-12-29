/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included by scene_layers_dx12_tests.cpp in its test namespace.
// Only the ReShade identity and descriptor lookup are synthetic. Run the
// observer on real draws, including the original draw after each callback.
void TestConvertedLayers12(d3d12_test::Gpu& gpu, D3D12_GRAPHICS_PIPELINE_STATE_DESC pso,
                           ID3D12DescriptorHeap* views, hud::ReplayViews rtv) {
  namespace api = reshade::api;
  namespace observer = renodx::addons::dlss5::bridge::layers12;
  namespace bindings = renodx::addons::dlss5::bridge::embedded12;
  using Microsoft::WRL::ComPtr;
  constexpr auto rgb = DXGI_FORMAT_R11G11B10_FLOAT;
  constexpr auto packed = DXGI_FORMAT_R10G10B10A2_UNORM;
  constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
  constexpr auto pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  constexpr auto from = D3D12_RESOURCE_STATE_COPY_SOURCE;
  constexpr auto to = D3D12_RESOURCE_STATE_COPY_DEST;
  struct Device final : nr::test::vk::DeviceApiStubs {
    api::device_api get_api() const override { return api::device_api::d3d12; }
    void get_descriptor_heap_offset(api::descriptor_table table, uint32_t, uint32_t,
                                    api::descriptor_heap* heap, uint32_t* offset) const override {
      heap->handle = 1;
      *offset = static_cast<uint32_t>(table.handle - 1);
    }
  } device;
  struct Commands final : nr::test::vk::CommandListApiStubs {
    Device* owner;
    ID3D12GraphicsCommandList* list;
    observer::Recording recording;
    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(list); }
    api::device* get_device() override { return owner; }
    void get_private_data(const uint8_t[16], uint64_t* data) const override {
      *data = reinterpret_cast<uintptr_t>(&recording);
    }
  } commands;
  auto* list = gpu.list.Get();
  commands.list = list;
  commands.owner = &device;
  const auto make = [&](DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = 8, .Height = 8,
        .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    ComPtr<ID3D12Resource> image;
    Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        target, nullptr, IID_PPV_ARGS(&image))), "converted layer image");
    const D3D12_RENDER_TARGET_VIEW_DESC view{format == rgb ? rgb : packed, D3D12_RTV_DIMENSION_TEXTURE2D};
    gpu.device->CreateRenderTargetView(image.Get(), &view, handle);
    return image;
  };
  const auto clean = make(rgb, rtv.layer);
  constexpr float red[]{1, 0, 0, 1};
  list->ClearRenderTargetView(rtv.layer, red, 0, nullptr);
  gpu.Transition(clean.Get(), target, from);
  const auto source = make(rgb, rtv.layer);
  const auto middle = make(DXGI_FORMAT_R10G10B10A2_TYPELESS, rtv.output);
  const auto display = make(packed, rtv.drawn);
  const auto id = [](const auto& image) { return reinterpret_cast<uintptr_t>(image.Get()); };
  auto& host = bindings::devices[&device];
  host.layouts[1] = {{{.count = 1, .type = api::descriptor_type::texture_shader_resource_view}}};
  const auto stride = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const auto bind = [&](uint32_t slot, ID3D12Resource* image, DXGI_FORMAT format) {
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{format, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
    srv.Texture2D.MipLevels = 1;
    gpu.device->CreateShaderResourceView(image, &srv, {views->GetCPUDescriptorHandleForHeapStart().ptr + slot * stride});
    host.allocations[image].generation = 1;
    host.descriptors[{1, slot}].view = {image, 1, static_cast<api::format>(format)};
  };
  bind(0, source.Get(), rgb);
  bind(1, middle.Get(), packed);
  constexpr char shader[] = R"(
    Texture2D<float4> input : register(t0);
    float4 PS(float4 position : SV_Position) : SV_Target {
      const float4 p = input.Load(int3(position.xy, 0));
      return float4(p.r, p.g, max(p.r, p.b), p.a);
    }
    float4 UI() : SV_Target { return float4(0, 1, 0, 1); })";
  const auto pipeline = [&](const char* entry, DXGI_FORMAT format) {
    ComPtr<ID3DBlob> code;
    Check(SUCCEEDED(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entry, "ps_5_0",
        0, 0, &code, nullptr)), "converted layer shader");
    pso.PS = {code->GetBufferPointer(), code->GetBufferSize()};
    pso.RTVFormats[0] = format;
    ComPtr<ID3D12PipelineState> state;
    Check(SUCCEEDED(gpu.device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&state))), "converted layer pipeline");
    api::shader_desc ps{.code = pso.PS.pShaderBytecode, .code_size = pso.PS.BytecodeLength};
    api::blend_desc blend{};
    auto topology = api::primitive_topology::triangle_list;
    const api::pipeline_subobject parts[]{{api::pipeline_subobject_type::pixel_shader, 1, &ps},
        {api::pipeline_subobject_type::blend_state, 1, &blend}, {api::pipeline_subobject_type::primitive_topology, 1, &topology}};
    observer::PipelineCreated(&device, {}, std::size(parts), parts, {id(state)});
    return state;
  };
  const auto ui = pipeline("UI", rgb);
  const auto convert = pipeline("PS", packed);
  auto& stream = observer::stream;
  stream.sources = std::make_shared<observer::Sources>();
  const auto screen = stream.buffers.emplace_back(std::make_shared<observer::Output>());
  screen->display = true;
  screen->buffer = id(display);
  screen->shape = display->GetDesc();
  screen->sources = stream.sources;
  observer::observing = true;
  auto& record = commands.recording;
  auto original = gpu.CreateTextureTransfer(source.Get());
  auto final = gpu.CreateTextureTransfer(display.Get());
  auto candidate = gpu.CreateTextureTransfer(display.Get());
  // Discover the two inputs, then exercise an overlay, its disappearance
  // and the same overlay without a known source state for replay.
  observer::Shader shader_info{};
  UINT bytes = sizeof(shader_info);
  Check(SUCCEEDED(convert->GetPrivateData(observer::PIXEL_SHADER, &bytes, &shader_info))
            && shader_info.program.digest, "PSO retained the shader digest");
  for (int frame = 0; frame < 11; ++frame) {
    const bool display_copy = frame == 5 || frame == 8;
    const bool transmittance = frame == 7;
    if (frame == 8 || frame == 10) {
      auto metadata = shader_info;
      if (frame == 8) {
        metadata.reflected = false;
        metadata.count = 0;
      }
      Check(SUCCEEDED(convert->SetPrivateData(observer::PIXEL_SHADER, bytes, &metadata)), "stripped shader metadata");
    }
    if (frame >= 5 && frame <= 9) {
      const bool panel_rule = transmittance || frame == 9;
      auto table = std::make_shared<db::program::Index>();
      auto& stage = table->Add(db::Api::DX12, false, db::program::Hash::DIGEST64, shader_info.program.digest);
      stage.layout = 912;
      stage.Get(panel_rule ? db::Field::UI : db::Field::HUDLESS) =
          {.state = db::State::CONFIRMED, .slot = 0, .format = frame == 6 ? 87u : static_cast<uint32_t>(packed),
           .method = "shader.srv", .value = panel_rule ? "srv.transmittance" : "srv.display", .count = 1};
      db::program::Publish(table);
    } else if (frame == 10) {
      db::program::Publish(nullptr);
    }
    const bool overlay = frame == 2 || frame == 4;
    const bool known_state = frame != 4;
    record = {};
    record.generation = observer::generation.load();
    record.layout = {1};
    unsigned redraws = 0;
    list->SetGraphicsRootSignature(pso.pRootSignature);
    list->SetDescriptorHeaps(1, &views);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_RECT rect{0, 0, 8, 8};
    list->RSSetScissorRects(1, &rect);
    const auto draw = [&](auto output, auto handle, const auto& state, uint32_t slot, bool panel = false) {
      record.target = output;
      record.view = panel ? rgb : packed;
      record.viewport = {0, 0, panel ? 4.f : 8.f, 8, 0, 1};
      record.pipeline = {id(state)};
      record.tables[0] = {slot + 1};
      list->RSSetViewports(1, &record.viewport);
      list->OMSetRenderTargets(1, &handle, FALSE, nullptr);
      list->SetPipelineState(state.Get());
      list->SetGraphicsRootDescriptorTable(0, {views->GetGPUDescriptorHandleForHeapStart().ptr + slot * stride});
      observer::Draw12(&commands, 3, 1, [&](auto* native) {
        ++redraws;
        native->DrawInstanced(3, 1, 0, 0);
      });
      list->DrawInstanced(3, 1, 0, 0);
    };
    gpu.Transition(source.Get(), target, to);
    observer::CopyRegion12(&commands, {id(clean)}, 0, nullptr, {id(source)}, 0, nullptr, {});
    list->CopyResource(source.Get(), clean.Get());
    gpu.Transition(source.Get(), to, target);
    const auto input = observer::Lookup(id(source));
    if (overlay) draw(input, rtv.layer, ui, 0, true);
    gpu.Transition(source.Get(), target, pixel);
    auto& operations = bindings::lists[list].operations;
    operations.clear();
    if (known_state) operations.push_back({.kind = bindings::Operation::TRANSITION, .resource = source.Get(), .state = pixel});
    draw(observer::Lookup(id(middle)), rtv.output, convert, 0);
    if (input) record.writes[input].Lose();  // The upstream texture is reused after conversion.
    gpu.Transition(middle.Get(), target, pixel);
    if (frame >= 5) {
      operations.push_back({.kind = bindings::Operation::TRANSITION, .resource = middle.Get(), .state = pixel});
    }
    draw(screen, rtv.drawn, convert, 1);
    observer::Merge(record, reinterpret_cast<uintptr_t>(gpu.queue.Get()));
    bool quiet = false;
    const auto image = stream.Take(id(display), quiet);
    if (display_copy || transmittance) {
      rules::Verification verify;
      const auto lookups = catalog.lookups;
      Check(image && !quiet && stream.rule.method == rules::Method::PROGRAM && redraws == unsigned(transmittance)
            && verify.Select(stream.rule, db::Route::BRIDGE, 1) && lookups == catalog.lookups,
            "confirmed layer should not enter discovery or need another comparison");
      Check(stream.origin == (display_copy ? hud::Origin::OFFSCREEN : hud::Origin::APART),
            "display-space copy or transmittance replay");
    } else {
      Check(bool(stream.rule.layout) == bool(image) && (!image || (stream.rule.picture.layout
          && stream.rule.method == rules::Method::SAME && stream.rule.format == static_cast<uint32_t>(packed))),
          "Bridge carries a binding only for the actual converted image");
      Check(quiet == !overlay && bool(image) == (overlay && known_state) && redraws == unsigned(bool(image)),
            "offscreen conversion replays only a locally saved overlay");
      if (image) {
        Check(stream.origin == hud::Origin::REDRAW, "display-space candidate");
      }
    }
    if (image) {
      Check(image->image->GetDesc().Format == packed, "display-space format");
      gpu.Transition(image->image.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, from);
      gpu.RecordTextureReadback(image->image.Get(), candidate);
      gpu.Transition(image->image.Get(), from, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    gpu.Transition(middle.Get(), pixel, target);
    gpu.Transition(source.Get(), pixel, from);
    gpu.Transition(display.Get(), target, from);
    gpu.RecordTextureReadback(source.Get(), original);
    gpu.RecordTextureReadback(display.Get(), final);
    gpu.Transition(source.Get(), from, target);
    gpu.Transition(display.Get(), from, target);
    gpu.Submit();
    const auto raw = gpu.ReadTexture(original);
    const auto game = gpu.ReadTexture(final);
    const auto result = image ? gpu.ReadTexture(candidate) : game;
    constexpr uint32_t magenta = 0xfff003ffu;
    for (size_t i = 0; i < 64; ++i) {
      const bool covered = overlay && i % 8 < 4;
      const uint32_t rgb_pixel = covered ? (15u << 17) : (15u << 6);
      const uint32_t screen_pixel = covered ? 0xc00ffc00u : magenta;
      const uint32_t clean_pixel = (transmittance ? 0xc0000000u : magenta);
      Check(!std::memcmp(&rgb_pixel, raw.data() + i * 4, 4) && !std::memcmp(&screen_pixel, game.data() + i * 4, 4)
                && (!image || !std::memcmp(&clean_pixel, result.data() + i * 4, 4)),
            "conversion pixels or application bindings changed");
    }
  }
  const auto shown = observer::Lookup(id(middle));
  const auto input = observer::Lookup(id(source));
  const auto alternate = make(packed, rtv.output);
  const auto rotating = make(packed, rtv.output);
  Check(shown && input && observer::Learn(*screen, id(alternate), false)
            && observer::Learn(*screen, id(rotating), false)
            && !observer::Learn(*input, id(clean), false)
            && observer::Learn(*screen, id(clean), false) && !observer::Lookup(id(source))
            && observer::Lookup(id(middle)) == shown,
        "deeper inputs must not displace directly displayed pictures");
  record = {};
  bindings::lists.erase(list);
  bindings::devices.erase(&device);
  observer::Stop();
}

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
  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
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

  TestConvertedLayers12(gpu, pso, views.Get(), rtv);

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
