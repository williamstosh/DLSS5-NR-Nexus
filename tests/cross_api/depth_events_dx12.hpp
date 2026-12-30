/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

namespace depth_events_dx12 {

namespace bridge = renodx::addons::dlss5::bridge::depth12;
namespace raw = bridge::detail;
namespace camera = raw::source;

template <typename Interface>
struct Child : Interface {
  ULONG references = 1;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
};

struct Texture final : Child<ID3D12Resource> {
  unsigned descriptions = 0;
  D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = 1280, .Height = 720, .DepthOrArraySize = 1, .MipLevels = 1,
      .Format = DXGI_FORMAT_R24G8_TYPELESS, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
  HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
  void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
  D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { ++descriptions; return desc; }
  D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0; }
  HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override { return E_NOTIMPL; }
};

struct Direct final : Child<ID3D12CommandQueue> {
  UINT executed = 0;
  void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
      const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*,
      const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
      ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const*) override { executed += count; }
  void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE EndEvent() override {}
  HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence*, UINT64) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence*, UINT64) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT}; }
};

struct Chain final : api::swapchain {
  explicit Chain(api::device* device) : parent(device) {
    color.desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    color.desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  }
  api::device* parent;
  Texture color;
  uint64_t get_native() const override { return 0; }
  void get_private_data(const uint8_t*, uint64_t* value) const override { *value = 0; }
  void set_private_data(const uint8_t*, uint64_t) override {}
  api::device* get_device() override { return parent; }
  void* get_hwnd() const override { return nullptr; }
  api::resource get_back_buffer(uint32_t) override { return {reinterpret_cast<uintptr_t>(&color)}; }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(api::color_space) const override { return false; }
  api::color_space get_color_space() const override { return {}; }
};

struct Commands final : nr::test::vk::CommandListApiStubs {
  explicit Commands(api::device* device) : parent(device) {}
  api::device* parent;
  Face face{slots.data()};
  static HRESULT STDMETHODCALLTYPE QueryList(Face*, REFIID, void** out) { *out = nullptr; return E_NOINTERFACE; }
  static D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE Kind(Face*) { return D3D12_COMMAND_LIST_TYPE_DIRECT; }
  static void STDMETHODCALLTYPE Draw(Face* list, UINT, UINT, UINT, UINT) { ++list->calls; }
  static void STDMETHODCALLTYPE Barrier(Face*, UINT, const D3D12_RESOURCE_BARRIER*) {}
  static void STDMETHODCALLTYPE Clear(Face*, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT, const D3D12_RECT*) {}
  static void STDMETHODCALLTYPE Unexpected() { Check(false, "unused D3D12 command"); }
  inline static std::array<void*, 56> slots = [] {
    std::array<void*, 56> result{};
    result[0] = std::bit_cast<void*>(&QueryList);
    result[8] = std::bit_cast<void*>(&Kind);
    result[12] = std::bit_cast<void*>(&Draw);
    result[26] = std::bit_cast<void*>(&Barrier);
    result[47] = std::bit_cast<void*>(&Clear);
    result[13] = result[51] = result[55] = std::bit_cast<void*>(&Unexpected);
    return result;
  }();
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(&face); }
  void get_private_data(const uint8_t* guid, uint64_t* value) const override {
    using Recording = renodx::addons::dlss5::bridge::layers12::Recording;
    Check(std::memcmp(guid, &__uuidof(Recording), sizeof(GUID)) == 0, "unexpected command list private data");
    *value = 0;  // No layer commands were recorded on this list.
  }
  api::device* get_device() override { return parent; }
  raw::List* Native() { return reinterpret_cast<raw::List*>(&face); }
};

inline void Exercise() {
  Direct direct;
  Queue queue;
  queue.device.type = api::device_api::d3d12;
  Commands list(&queue.device);
  Chain output(&queue.device);
  Texture depth, replacement;
  queue.direct = &direct;
  queue.list = &list;
  const auto start = Commands::slots;
  const auto execute = [&] {
    ID3D12CommandList* lists[]{list.Native()};
    auto* table = *reinterpret_cast<void***>(queue.direct);
    std::bit_cast<raw::Execute>(table[10])(queue.direct, 1, lists);
  };
  bool want_camera = false, want_depth = true, shader_camera = false;
  float phase = 0.f;
  uint32_t parameter = 3;
  api::viewport viewport{0, 0, 1280, 720, 0, 1};
  const auto frame = [&](Texture& target, D3D12_RESOURCE_STATES state, bool submit = true) {
    bridge::Finish(&queue, &output);
    Check(raw::watching && raw::Covered(list.Native()), "selected D3D12 queue and commands are observed");
    queue.device.depth = {reinterpret_cast<uintptr_t>(&target)};
    raw::ResetList(&list);
    raw::events::OnViewports(&list, 0, 1, &viewport);
    raw::events::OnRenderTargets(&list, 0, nullptr, {17});
    // Supply the same immutable reverse-depth writer that init_pipeline tags.
    camera::observer.DepthPipeline(raw::events::ListKey(&list), {}, true);
    const float clear = 0.f;
    raw::events::OnDepthClear(&list, {17}, &clear, nullptr, 0, nullptr);
    list.Native()->ClearDepthStencilView({17}, D3D12_CLEAR_FLAG_DEPTH, clear, 0, 0, nullptr);
    if (want_camera) {
      // A view and projection in one VS root range, as in the DX12 source.
      constexpr camera::Matrix view{1, 0, 0, .5f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      const camera::Matrix projection{.5625f, 0, 2.f * phase / viewport.width, 0,
          0, 1, -2.f * phase / viewport.height, 0, 0, 0, -.1f, .9f, 0, 0, 1, 0};
      constexpr api::shader_stage vs = api::shader_stage::vertex;
      raw::RootSignature(&list, vs, {91}, 0, 0, nullptr);
      raw::RootConstants(&list, vs, {91}, parameter, 0, 16, view.data());
      raw::RootConstants(&list, vs, {91}, parameter, 16, 16, projection.data());
    }
    for (UINT i = 0; i < ::scene_feed::live_policy::kMinSceneDraws; ++i) {
      raw::events::OnDraw(&list, 3, 1, 0, 0);
      list.Native()->DrawInstanced(3, 1, 0, 0);
      if (shader_camera && i == 0) {
        camera::observer.KnownCamera(reinterpret_cast<uintptr_t>(list.Native()), queue.device.depth.handle,
            [&](uint32_t width, uint32_t height, auto use) {
              Check(width == viewport.width && height == viewport.height, "VS jitter uses the current DSV viewport");
              use({.5625, 0, 0, .625, 0, 1, 0, 0, 0, 0, -.1, .9, 0, 0, 1, 0}, true, phase, -phase);
            });
      }
    }
    raw::events::OnRenderTargets(&list, 0, nullptr, {});
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {&target, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_DEPTH_WRITE, state};
    list.Native()->ResourceBarrier(1, &barrier);
    raw::events::OnCloseList(&list);
    raw::OnExecute(&queue, &list);
    if (submit) execute();
    return bridge::Present(&queue, &output, want_depth, 1, want_camera);
  };
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  Check(!bridge::Present(&queue, &output, false, 1) && !raw::watching, "idle source installs no native callbacks");
  Check(!bridge::Present(&queue, &output, true, 1), "request alone has no DSV");
  uint64_t generation = 0;
  {
    const auto first = frame(depth, read);
    Check(first && first.texture.Get() == &depth && first.direction_known && first.reversed
              && first.format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS && !first.camera && !first.jitter_known
              && first.width == 1280 && first.height == 720 && !first.other_depth.texture,
          "the first actual full workload can supply a readable DSV independently of a camera");
    generation = first.generation;
  }
  {
    const auto shared = read | D3D12_RESOURCE_STATE_COPY_SOURCE;
    const auto candidate = frame(depth, shared);
    Check(candidate && candidate.reversed && candidate.texture.Get() == &depth && candidate.state == shared,
          "submitted D24S8 plane is readable and carries its actual direction");
    Check(generation && candidate.generation == generation, "a subsequent camera watch keeps the same depth identity");
    execute();
    Check(direct.executed == 3 && list.face.calls == 2 * ::scene_feed::live_policy::kMinSceneDraws,
          "private submission during the lease and all draws forward exactly once");
  }
  Check(!frame(depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "pixel-only state cannot feed a compute read");
  Check(!frame(replacement, read, false), "an unsubmitted replacement cannot inherit old surface evidence");
  {
    const auto candidate = frame(replacement, read);
    Check(candidate && candidate.generation != generation, "replacement DSV has its own generation");
  }
  Check(!frame(replacement, read, false), "a public pre-execute event cannot certify submission");
  replacement.desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  replacement.desc.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
  camera::observer.RemoveResource(raw::owner.device, reinterpret_cast<uintptr_t>(&replacement));
  {
    const auto copied = frame(replacement, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Check(copied && copied.state == D3D12_RESOURCE_STATE_COPY_SOURCE && copied.texture.Get() == &replacement,
          "typed DSV can use the ordered snapshot when only a copy is legal");
  }
  want_camera = true;
  constexpr auto copy = D3D12_RESOURCE_STATE_COPY_SOURCE;
  Check(!frame(replacement, copy).camera, "turning on camera observation cannot claim earlier constants");
  for (float p : {.25f, .25f, .25f, 0.f, -.25f}) {
    phase = p;
    const auto candidate = frame(replacement, copy);
    Check(candidate && candidate.format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS && candidate.state == copy
              && candidate.camera && candidate.camera.world_to_clip[2] == 0. && candidate.camera.world_to_clip[3] == .28125,
          "submitted root camera and typed DSV copy are independent of direct SRV eligibility");
    Check(candidate.jitter_known == (p != .25f)
              && (!candidate.jitter_known || (std::abs(candidate.jitter[0] * viewport.width - p) < 1.e-5f
                  && std::abs(candidate.jitter[1] * viewport.height - p) < 1.e-5f))
              && !candidate.jitter_declared && !candidate.jitter_mixed && !candidate.reset && !candidate.reference,
          "a fixed centre stays unknown while measured moving offsets include exact zero and remain in UV units");
  }
  shader_camera = true;
  for (float p : {0.f, .375f}) {
    phase = p;
    const auto candidate = frame(replacement, copy);
    Check(candidate && candidate.camera.world_to_clip[3] == .625 && candidate.jitter_known
              && candidate.jitter_declared && candidate.jitter_width == 1280 && candidate.jitter_height == 720
              && candidate.jitter[0] == p / viewport.width && candidate.jitter[1] == -p / viewport.height,
          "VS camera and declared pixel phase follow this submitted DSV, including zero jitter");
  }
  Check(!frame(replacement, copy, false).camera, "unsubmitted VS camera is discarded");
  shader_camera = false;
  ++parameter;
  {
    const auto value = frame(replacement, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Check(!value && value.camera && !value.jitter_known,
          "a new root range starts its own phase evidence and no readable D is required for the submitted pose");
  }
  want_depth = false;
  Check(frame(replacement, copy).camera && !raw::capture_velocity.load(), "camera demand can drop D independently");
  {
    const auto pose = frame(replacement, copy);
    Check(!pose && !pose.motion && !pose.submission.owns_lock() && pose.camera,
          "a camera-only interval returns a value without a resource lease");
  }
  Check(!frame(replacement, copy, false).camera, "a recorded pose without a native submit cannot be published");
  want_depth = true;
  viewport = {32, 24, 960, 540, 0, 1};
  frame(replacement, copy);
  frame(replacement, copy);
  {
    const auto area = frame(replacement, copy);
    Check(area && area.camera && area.x == 32 && area.y == 24 && area.width == 960 && area.height == 540
              && area.format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS && area.state == copy && !area.jitter_known,
          "a padded scene keeps the selected region, state and its own submitted projection");
  }
  shader_camera = true;
  {
    const auto area = frame(replacement, copy);
    Check(area && area.camera.world_to_clip[3] == .625 && area.jitter_width == 960 && area.jitter_height == 540
              && area.jitter[0] == phase / 960 && area.jitter[1] == -phase / 540,
          "VS camera does not treat the full DSV allocation as the padded scene's render size");
  }
  bridge::Forget(&output);
  Check(!raw::watching && Commands::slots == start && depth.references == 1 && replacement.references == 1,
        "source retirement restores native slots and releases both DSVs");
  std::printf("MOCK arch=%zu D3D12 depth source ownership, current submission and state passed\n", sizeof(void*) * 8);
}

inline void EmbeddedHotToggle() {
  namespace embedded = renodx::addons::dlss5::bridge::embedded12;
  // No resource query method is implemented by this ReShade device. A
  // successful OFF creation/copy/hot-enable case therefore proves that
  // only the raw event payload survived, not a hidden resource scan.
  struct StaticDevice final : nr::test::vk::DeviceApiStubs {
    api::device_api get_api() const override { return api::device_api::d3d12; }
    void get_descriptor_heap_offset(api::descriptor_table table, uint32_t binding, uint32_t,
                                    api::descriptor_heap* heap, uint32_t* offset) const override {
      *heap = {table.handle >> 16};
      *offset = static_cast<uint32_t>(table.handle & 0xffff) + binding;
    }
  } device;
  Direct direct;
  Commands list(&device);
  std::array<Texture, 9> images;
  const auto resource = [&](unsigned i) { return api::resource{reinterpret_cast<uintptr_t>(&images[i])}; };
  constexpr unsigned color = 0, depth = 1, motion = 2, exposure = 3, dilated = 4, history = 5, accum = 6, output = 7, display = 8;
  for (auto& image : images) {
    image.desc.Width = 640;
    image.desc.Height = 360;
    image.desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    image.desc.Flags = D3D12_RESOURCE_FLAG_NONE;
  }
  images[depth].desc.Format = DXGI_FORMAT_R32_FLOAT;
  images[motion].desc.Format = images[dilated].desc.Format = DXGI_FORMAT_R16G16_FLOAT;
  images[exposure].desc.Width = images[exposure].desc.Height = 1;
  images[exposure].desc.Format = DXGI_FORMAT_R32G32_FLOAT;
  for (auto i : {history, accum, output, display}) {
    images[i].desc.Width = 960;
    images[i].desc.Height = 540;
  }
  embedded::Reset();
  for (unsigned i = 0; i < images.size(); ++i) embedded::InitResource(&device, {}, nullptr, {}, resource(i));
  constexpr api::pipeline_layout layout{12};
  constexpr api::pipeline pipeline{17};
  const api::descriptor_range ranges[] = {
      {.binding = 0, .dx_register_index = 0, .count = 4, .type = api::descriptor_type::shader_resource_view},
      {.binding = 4, .dx_register_index = 0, .count = 1, .type = api::descriptor_type::unordered_access_view}};
  const api::pipeline_layout_param params[]{api::pipeline_layout_param{2, ranges}, {}};
  embedded::InitLayout(&device, 2, params, layout);
  // An opaque compute shader with no reflected registers exercises the
  // upstream fallback table walk. The PSO is created only once, while OFF.
  const uint32_t shader_bytes[] = {0x12345678};
  api::shader_desc shader{.code = shader_bytes, .code_size = sizeof(shader_bytes)};
  const api::pipeline_subobject compute{api::pipeline_subobject_type::compute_shader, 1, &shader};
  embedded::InitPipeline(&device, layout, 1, &compute, pipeline);
  const auto descriptor = [&](unsigned table, unsigned slot, unsigned i, bool write) {
    const api::resource_view view{100 + table * 5 + slot};
    const auto type = write ? api::descriptor_type::texture_unordered_access_view : api::descriptor_type::texture_shader_resource_view;
    const auto usage = write ? api::resource_usage::unordered_access : api::resource_usage::shader_resource;
    const api::resource_view_desc view_desc{static_cast<api::format>(images[i].desc.Format)};
    embedded::InitView(&device, resource(i), usage, view_desc, view);
    const api::descriptor_table_update update{{0x10000 + table * 5}, slot, 0, 1, type, &view};
    embedded::Update(&device, 1, &update);
  };
  descriptor(0, 0, color, false);
  descriptor(0, 4, exposure, true);
  descriptor(1, 0, depth, false);
  descriptor(1, 1, motion, false);
  descriptor(1, 4, dilated, true);
  descriptor(2, 0, color, false);
  descriptor(2, 1, depth, false);
  descriptor(2, 2, dilated, false);
  descriptor(2, 3, history, false);
  descriptor(2, 4, accum, true);
  descriptor(3, 0, accum, false);
  descriptor(3, 4, output, true);
  const api::descriptor_table_copy copies{.source_table = {0x10000}, .dest_table = {0x20000}, .count = 20};
  embedded::CopyDescriptors(&device, 1, &copies);
  // Reusing the CPU staging descriptor must not alter the GPU-visible copy.
  descriptor(1, 1, color, false);
  const auto& raw_pipeline = embedded::devices.at(&device).shaders.at(pipeline.handle);
  Check(!raw_pipeline.shader && !raw_pipeline.code.empty(), "OFF stores raw PSO bytes without reflection");
  Check(embedded::lists.empty() && std::ranges::all_of(images, [](const Texture& image) { return !image.descriptions; }),
        "OFF creation and descriptor copy do not query or record scene images");
  const auto frame = [&](unsigned index) {
    embedded::Begin(reinterpret_cast<uintptr_t>(&direct));
    embedded::ResetList(&list);
    embedded::BindPipeline(&list, api::pipeline_stage::compute_shader, pipeline);
    const auto pass = [&](unsigned table, UINT x, UINT y) {
      const api::descriptor_table descriptors{0x20000 + table * 5};
      embedded::Tables(&list, api::shader_stage::all_compute, layout, 0, 1, &descriptors);
      embedded::Dispatch(list.Native(), x, y, 1);
    };
    std::array<float, 26> values{};
    values[0] = std::bit_cast<float>(640u);
    values[1] = std::bit_cast<float>(360u);
    values[2] = std::bit_cast<float>(960u);
    values[3] = std::bit_cast<float>(540u);
    values[7] = std::bit_cast<float>(index);
    values[10] = .25f;
    values[11] = .1f;
    values[12] = -1.0001f;
    values[13] = -1.f;
    values[14] = -.2f;
    values[22] = .5f;
    values[23] = -.5f;
    values[24] = 640.f / 960;
    values[25] = 360.f / 540;
    embedded::Constants(&list, api::shader_stage::all_compute, layout, 1, 0,
                        static_cast<uint32_t>(values.size()), values.data());
    pass(0, 1, 1);
    pass(1, 80, 45);
    pass(2, 120, 68);
    pass(3, 60, 34);
    embedded::Apply(list.Native(), {.kind = embedded::Operation::TRANSITION, .resource = &images[motion],
                                   .state = D3D12_RESOURCE_STATE_RENDER_TARGET});
    embedded::Apply(list.Native(), {.kind = embedded::Operation::TRANSITION, .resource = &images[depth],
                                   .state = D3D12_RESOURCE_STATE_DEPTH_WRITE});
    embedded::Apply(list.Native(), {.kind = embedded::Operation::COPY, .resource = &images[display], .source = &images[output]});
    ID3D12CommandList* submitted[]{list.Native()};
    embedded::Submit(&direct, 1, submitted);
    const auto selected = embedded::Seal(reinterpret_cast<uintptr_t>(&images[display]), index);
    Check(selected && selected->fields.motion.resource == &images[motion]
          && selected->fields.depth.resource == &images[depth]
          && selected->fields.numbers.frame_index == index && selected->fields.numbers.jitterX == .25f,
          "same pre-existing PSO and GPU-visible copied table recover actual embedded FSR2 inputs on hot enable");
  };
  frame(5);
  Check(raw_pipeline.shader.has_value() && raw_pipeline.code.empty(), "only active dispatch decodes the PSO");
  unsigned queries = 0;
  for (const auto& image : images) queries += image.descriptions;
  embedded::Reset();
  embedded::BindPipeline(&list, api::pipeline_stage::compute_shader, pipeline);
  embedded::Dispatch(list.Native(), 1, 1, 1);
  embedded::ResetList(&list);
  unsigned after = 0;
  for (const auto& image : images) after += image.descriptions;
  Check(queries && queries == after && embedded::lists.empty(), "OFF runs no active classification or recording");
  frame(6);
  embedded::Reset();
  {
    namespace db = renodx::addons::dlss5::scene_feed::database;
    namespace bind = ::scene_feed::d3d12_bindings;
    auto index = std::make_shared<db::program::Index>();
    auto& program = index->Add(db::Api::DX12, true, db::program::Hash::CRC32, 0x049eb5a2);
    program.pass = "scene-read";
    auto& plane = program.Get(db::Field::DEPTH);
    plane = {.state = db::State::CONFIRMED, .slot = 39, .method = "shader.srv.space",
             .value = "srv", .words = {39, 36}, .count = 2};
    db::program::Publish(index);
    embedded::Shader cs{.reflected = true,
                        .program = db::program::Identify(db::Api::DX12, true, nullptr, 0, 0x049eb5a2), .count = 3};
    cs.ranges[0] = {bind::Register::eRead, 0, 39, 39};
    cs.ranges[1] = {bind::Register::eRead, 36, 39, 39};
    cs.ranges[2] = {bind::Register::eWrite, 0, 0, 0};
    constexpr api::pipeline_layout wide{13};
    const api::descriptor_range inputs[]{
        {.binding = 0, .dx_register_index = 39, .count = 1, .type = api::descriptor_type::shader_resource_view},
        {.binding = 7, .dx_register_index = 4, .dx_register_space = 36, .count = 128,
         .type = api::descriptor_type::shader_resource_view},
        {.binding = 135, .count = 1, .type = api::descriptor_type::unordered_access_view}};
    const api::pipeline_layout_param parameters[]{api::pipeline_layout_param{3, inputs}};
    embedded::InitLayout(&device, 1, parameters, wide);
    descriptor(10, 0, color, false);
    descriptor(10, 7 + 39 - 4, depth, false);
    descriptor(10, 135, output, true);
    embedded::Stage stage{.layout = wide.handle};
    stage.arguments[0].table = {0x10000 + 10 * 5};
    const auto selected = [&]() -> ID3D12Resource* {
      embedded::Recording rec{.device = &device};
      embedded::Observe(&rec, &embedded::devices.at(&device), stage, cs, false, 80, 45, 1, list.Native());
      for (const auto& op : rec.operations) {
        if (op.match) return op.match->depth.resource;
      }
      return nullptr;
    };
    Check(!selected(), "a scene without a depth request captured an additional SRV");
    const camera::DeviceQueue owner{reinterpret_cast<uintptr_t>(&device), reinterpret_cast<uintptr_t>(&direct)};
    const auto token = camera::observer.Activate(owner, false);
    const std::array<uintptr_t, 1> buffers{reinterpret_cast<uintptr_t>(&images[display])};
    Check(camera::observer.WatchVelocity(token, owner, buffers, false, true, false), "Bridge depth request");
    Check(selected() == &images[depth], "t39 in space36 must reach a high relative offset in the real table");
    cs.ranges[1].space = 35;
    Check(!selected(), "space zero or a mismatched shader declaration supplied a depth");
    cs.ranges[1].space = 36;
    plane.state = db::State::LEARNING;
    Check(!selected(), "a learning shader registered a direct Bridge source");
    plane.state = db::State::CONFIRMED;
    embedded::InitResource(&device, {}, nullptr, {}, resource(depth));
    Check(!selected(), "space-qualified read reused a stale allocation");
    camera::observer.Clear();
    db::program::Publish({});
  }
  embedded::DestroyDevice(&device);
}
}  // namespace depth_events_dx12
