/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// WARP + actual frontend and actual HDR shaders, with a real composition DXGI
// receiver. The factory marker replaces only the commercial SL ownership
// discovery, not DXGI, GPU completion, or native-color processing.
struct NativeHdrDelivery final : backend::HdrOutputDx12 {
  ULONG references = 1;
  ComPtr<IDXGISwapChain4> physical;
  renodx::addons::dlss5::hdr::PassDx12 pass;
  backend::VideoFrameDx12 last;
  UINT records = 0, submitted = 0, flipped = 0, creates = 0, foreign_prepares = 0, foreign_presents = 0;
  float paper_white = 203.f;
  ULONG AddRef() noexcept override { return ++references; }
  ULONG Release() noexcept override { return --references; }
  backend::HdrTargetDx12 Target() const noexcept override { return {}; }
  HRESULT Record(const backend::VideoFrameDx12& frame, backend::HdrEdit* edit) noexcept override {
    namespace nh = renodx::addons::dlss5::hdr;
    const auto input = frame.input->GetDesc().Format;
    const auto target = frame.output->GetDesc().Format;
    constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    constexpr auto linear = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    constexpr auto sdr = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if (!edit || !frame.queue || (frame.color_space != sdr && frame.color_space != pq && frame.color_space != linear)) return E_INVALIDARG;
    const bool native = (input == DXGI_FORMAT_R10G10B10A2_UNORM && frame.color_space == pq)
                        || (input == DXGI_FORMAT_R16G16B16A16_FLOAT && frame.color_space == linear);
    if (!native && frame.color_space != sdr) return E_INVALIDARG;
    ComPtr<ID3D12Device> device;
    if (FAILED(frame.queue->GetDevice(IID_PPV_ARGS(&device)))) return E_FAIL;
    const auto prepared = pass.Prepare(device.Get(), target);
    if (FAILED(prepared)) return prepared;
    const nh::PassSettings settings{.mode = native ? 7u : 2u,
        .output = target == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2u : 1u,
        .peak_nits = 900.f, .paper_white_nits = paper_white};
    const auto result = pass.Record(frame, settings);
    if (SUCCEEDED(result)) {
      ++records;
      last = frame;
      *edit = {.peak_nits = 900.f};
    }
    return result;
  }
  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept override {
    if (fence && value && value != UINT64_MAX) ++submitted;
  }
  void Presented(HRESULT result) noexcept override { if (result == S_OK) ++flipped; }
  void RetireBuffers() noexcept override { pass.RetireBuffers(); last = {}; }
};
inline thread_local NativeHdrDelivery* native_hdr_case = nullptr;

struct NativeHdrPresentObservation {
  using Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, UINT, UINT);
  using Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
  inline static Present original = nullptr;
  inline static Present1 original1 = nullptr;
  inline static renodx::addons::dlss5::detour_guard::Record record, record1;
  inline static NativeHdrPresentObservation* current = nullptr;
  IDXGISwapChain4* chain = nullptr;
  UINT calls = 0, sync = 0, flags = 0, dirties = 0, depth = 0;
  bool method1 = false, scroll = false;
  static HRESULT STDMETHODCALLTYPE Observe(IDXGISwapChain4* chain, UINT sync, UINT flags) {
    auto* s = current;
    if (!s || s->chain != chain) return original(chain, sync, flags);
    if (s->depth++ == 0) {
      ++s->calls; s->sync = sync; s->flags = flags; s->method1 = false;
    }
    const auto result = original(chain, sync, flags);
    --s->depth;
    return result;
  }
  static HRESULT STDMETHODCALLTYPE Observe1(IDXGISwapChain4* chain, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    auto* s = current;
    if (!s || s->chain != chain) return original1(chain, sync, flags, params);
    if (s->depth++ == 0) {
      ++s->calls; s->sync = sync; s->flags = flags; s->method1 = true;
      s->dirties = params ? params->DirtyRectsCount : UINT_MAX;
      s->scroll = params && params->pScrollRect;
    }
    const auto result = original1(chain, sync, flags, params);
    --s->depth;
    return result;
  }
  bool Attach(IDXGISwapChain4* physical) {
    namespace guard = renodx::addons::dlss5::detour_guard;
    chain = physical;
    const auto table = *reinterpret_cast<void***>(chain);
    original = reinterpret_cast<Present>(table[8]);
    original1 = reinterpret_cast<Present1>(table[22]);
    current = this;
    const std::array hooks{
        guard::Hook{"native HDR WARP physical Present", reinterpret_cast<void**>(&original), reinterpret_cast<void*>(&Observe), &record},
        guard::Hook{"native HDR WARP physical Present1", reinterpret_cast<void**>(&original1), reinterpret_cast<void*>(&Observe1), &record1}};
    size_t failed = 0;
    return guard::AttachAll(hooks, &failed) == hooks.size();
  }
  ~NativeHdrPresentObservation() {
    namespace guard = renodx::addons::dlss5::detour_guard;
    guard::Detach({"native HDR WARP physical Present1", reinterpret_cast<void**>(&original1), reinterpret_cast<void*>(&Observe1), &record1});
    guard::Detach({"native HDR WARP physical Present", reinterpret_cast<void**>(&original), reinterpret_cast<void*>(&Observe), &record});
    current = nullptr;
  }
};
void CheckNativeSlHdrFrontend(d3d12_test::Gpu& gpu) {
  using d3d12_test::Check;
  constexpr auto R8 = DXGI_FORMAT_R8G8B8A8_UNORM;
  constexpr auto R10 = DXGI_FORMAT_R10G10B10A2_UNORM;
  constexpr auto FP16 = DXGI_FORMAT_R16G16B16A16_FLOAT;
  constexpr auto SDR = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  constexpr auto PQ = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  constexpr auto LINEAR = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  NativeHdrDelivery state;
  native_hdr_case = &state;
  const DXGI_SWAP_CHAIN_DESC1 desc{.Width = 8, .Height = 8, .Format = R8, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
  const dxgi::CreateFrontendDx12 create{
      .abi_version = backend::HDR_FRONTEND_ABI_VERSION,
      .window = {.queue = gpu.queue.Get(), .factory = gpu.factory.Get(), .description = &desc},
      .functions = {
          .create = +[](const backend::CreateWindowDx12* args, void** owner, IDXGISwapChain4** output) noexcept {
            auto& state = *native_hdr_case;
            ++state.creates;
            ComPtr<IDXGIFactory2> factory;
            ComPtr<IDXGISwapChain1> chain;
            if (FAILED(args->factory->QueryInterface(IID_PPV_ARGS(&factory)))
                || FAILED(factory->CreateSwapChainForComposition(args->queue, args->description, nullptr, &chain))
                || FAILED(chain.As(&state.physical))
                || FAILED(state.physical->SetPrivateData(dxgi::NATIVE_SL_HDR_TRANSPORT,
                    sizeof(dxgi::NATIVE_SL_HDR_TRANSPORT_VERSION), &dxgi::NATIVE_SL_HDR_TRANSPORT_VERSION))) return backend::WindowResult::FAILED;
            *owner = &state;
            return SUCCEEDED(state.physical.CopyTo(output)) ? backend::WindowResult::READY : backend::WindowResult::FAILED;
          },
          .prepare = +[](void* owner, const backend::WindowFrameDx12*, backend::WindowReceiptDx12*) noexcept {
            ++static_cast<NativeHdrDelivery*>(owner)->foreign_prepares;
            return backend::WindowResult::FAILED;
          },
          .disable = +[](void*) noexcept {},
          .observe_present = +[](void*, HRESULT) noexcept {},
          .begin_resize = +[](void*) noexcept {},
          .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return backend::WindowResult::READY; },
          .query = +[](void*, backend::WindowStatusDx12*) noexcept {},
          .destroy = +[](void*) noexcept {},
          .present = +[](void* owner, UINT, UINT, backend::WindowReceiptDx12*) noexcept {
            ++static_cast<NativeHdrDelivery*>(owner)->foreign_presents;
            return E_UNEXPECTED;
          }},
      .hdr = &state};
  void* owner = nullptr;
  ComPtr<IDXGISwapChain4> front;
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &front) == backend::WindowResult::READY
            && state.creates == 1 && state.references == 2 && front.Get() != state.physical.Get(),
        "native HDR single real owner");
  NativeHdrPresentObservation observed;
  Check(observed.Attach(state.physical.Get()), "real DXGI method observation");
  const auto formats = [&](DXGI_FORMAT source, DXGI_FORMAT target, DXGI_COLOR_SPACE_TYPE space) {
    DXGI_SWAP_CHAIN_DESC1 logical{}, physical{};
    backend::HdrTargetDx12 signal;
    UINT bytes = sizeof(signal);
    ComPtr<ID3D12Resource> input, output;
    Check(front->GetDesc1(&logical) == S_OK && logical.Format == source
              && state.physical->GetDesc1(&physical) == S_OK && physical.Format == target
              && front->GetPrivateData(backend::HDR_OUTPUT_DXGI, &bytes, &signal) == S_OK
              && signal.format == target && signal.color_space == space
              && front->GetBuffer(0, IID_PPV_ARGS(&input)) == S_OK && input->GetDesc().Format == source
              && state.physical->GetBuffer(0, IID_PPV_ARGS(&output)) == S_OK && output->GetDesc().Format == target
              && input != output, "native virtual/physical storage and actual target");
  };
  const auto write = [&]<class Pixel>(const std::array<Pixel, 64>& pixels) {
    ComPtr<ID3D12Resource> app;
    Check(front->GetBuffer(front->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&app)) == S_OK, "native application image");
    auto transfer = gpu.CreateTextureTransfer(app.Get());
    gpu.Transition(app.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(app.Get(), transfer, reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels), 8 * sizeof(Pixel));
    gpu.Transition(app.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    gpu.Submit();
  };
  const auto read = [&](ID3D12Resource* image) {
    auto transfer = gpu.CreateTextureTransfer(image);
    gpu.Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(image, transfer);
    gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    return gpu.ReadTexture(transfer);
  };
  const auto equal = [&]<class Pixel>(ID3D12Resource* image, const std::array<Pixel, 64>& expected) {
    const auto actual = read(image);
    return actual.size() == sizeof(expected) && std::memcmp(actual.data(), expected.data(), actual.size()) == 0;
  };
  const auto present_count = [&] {
    UINT count = 0;
    Check(state.physical->GetLastPresentCount(&count) == S_OK, "actual native present count");
    return count;
  };
  formats(R8, R10, PQ);
  UINT flags = 0, native_flags = 0;
  Check(front->CheckColorSpaceSupport(PQ, &flags) == S_OK
            && state.physical->CheckColorSpaceSupport(PQ, &native_flags) == S_OK && flags == native_flags
            && (flags & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT), "real PQ probe before logical ten-bit resize");
  Check(front->CheckColorSpaceSupport(LINEAR, &flags) == S_OK && !flags
            && FAILED(front->SetColorSpace1(LINEAR)), "not a hypothetical FP16 carrier");
  std::array<uint32_t, 64> original{}, update{};
  for (UINT i = 0; i < original.size(); ++i) {
    original[i] = 0xff000000u | ((32u + (i % 8) * 18u) * 0x010101u);
    update[i] = 0xff606060u;
  }
  write(original);
  const UINT before = present_count();
  const DXGI_PRESENT_PARAMETERS whole{};
  Check(front->Present1(0, DXGI_PRESENT_TEST, &whole) == S_OK
            && state.records == 0 && present_count() == before && observed.calls == 1 && observed.method1
            && observed.flags == DXGI_PRESENT_TEST && observed.dirties == 0, "TEST does not record or advance native chain");
  HRESULT result = front->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
  Check(!observed.method1 && observed.sync == 0 && observed.flags == DXGI_PRESENT_DO_NOT_WAIT, "native DO_NOT_WAIT forwarded");
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
    const UINT records = state.records;
    Check(present_count() == before, "busy native call never advances");
    result = front->Present(0, 0);
    Check(state.records == (records ? records : 1u), "retry uses one recorded HDR frame");
  }
  Check(result == S_OK && state.records == 1 && state.submitted == 1
            && state.flipped == 1 && present_count() == before + 1, "one true native physical Present");
  Check(equal(state.last.input, original), "original SDR source bits retained");
  const auto first_hdr = read(state.last.output);
  state.paper_white = 300.f;
  write(update);
  RECT dirty{0, 0, 1, 8}, scroll{1, 0, 8, 8};
  POINT offset{1, 0};
  const DXGI_PRESENT_PARAMETERS partial{1, &dirty, &scroll, &offset};
  const auto calls = observed.calls;
  Check(front->Present1(0, 0, &partial) == S_OK && present_count() == before + 2
            && observed.calls == calls + 1 && observed.method1 && observed.sync == 0 && observed.flags == 0
            && observed.dirties == 0 && !observed.scroll
            && state.records == 2 && state.submitted == 2, "native Present1 one physical flip");
  auto expected = original;
  for (UINT y = 0; y < 8; ++y) {
    expected[y * 8] = update[y * 8];
    for (UINT x = 1; x < 8; ++x) expected[y * 8 + x] = original[y * 8 + x - 1];
  }
  Check(equal(state.last.input, expected), "native dirty and scroll restore complete original content");
  const auto partial_hdr = read(state.last.output);
  write(expected);
  Check(front->Present(0, 0) == S_OK && read(state.last.output) == partial_hdr
            && partial_hdr != first_hdr, "real HAnS whole-frame reference matches partial converted output");
  // Test genuine PQ pre-resize and actual matching native color payload.
  Check(front->SetColorSpace1(PQ) == S_OK, "PQ signal to physical carrier first");
  const UINT nodes[]{0, 0};
  IUnknown* queues[]{gpu.queue.Get(), gpu.queue.Get()};
  ComPtr<ID3D12CommandQueue> different;
  const D3D12_COMMAND_QUEUE_DESC direct{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  Check(gpu.device->CreateCommandQueue(&direct, IID_PPV_ARGS(&different)) == S_OK, "second actual queue");
  IUnknown* mixed[]{gpu.queue.Get(), different.Get()};
  Check(FAILED(front->ResizeBuffers1(2, 8, 8, R10, 0, nodes, mixed)), "different native queue cannot mutate original buffers");
  formats(R8, R10, PQ);
  Check(front->ResizeBuffers1(2, 8, 8, R10, 0, nodes, queues) == S_OK, "native R10 resize on original direct queue");
  formats(R10, R10, PQ);
  std::array<uint32_t, 64> pq_values{};
  for (UINT i = 0; i < pq_values.size(); ++i) pq_values[i] = (i % 4u) << 30 | (300u + i) << 20 | (480u + i) << 10 | (650u + i);
  write(pq_values);
  Check(front->Present(0, 0) == S_OK && state.last.color_space == PQ
            && equal(state.last.output, pq_values), "exact native PQ RGB and alpha without HAnS");
  DXGI_HDR_METADATA_HDR10 metadata{};
  metadata.MaxMasteringLuminance = 1000;
  const auto native_meta = state.physical->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata);
  Check(front->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata) == native_meta, "real native HDR metadata result");
  // Same real R10 resource, now explicitly SDR G22. It must be transformed.
  Check(front->SetColorSpace1(SDR) == S_OK, "native ten-bit SDR declaration");
  write(pq_values);
  Check(front->Present(0, 0) == S_OK && state.last.color_space == SDR
            && !equal(state.last.output, pq_values), "real SDR10 HAnS transforms rather than assumes PQ");
  Check(front->ResizeBuffers(2, 8, 8, FP16, 0) == S_OK && front->SetColorSpace1(LINEAR) == S_OK,
        "actual FP16 physical color transition");
  formats(FP16, FP16, LINEAR);
  std::array<uint64_t, 64> half_values{};
  for (UINT i = 0; i < half_values.size(); ++i) half_values[i] = 0x38004000bc003c00ull + i;
  write(half_values);
  Check(front->Present1(0, 0, &whole) == S_OK && state.last.color_space == LINEAR
            && equal(state.last.output, half_values), "native signed scRGB and alpha raw bits");
  Check(front->ResizeBuffers(2, 8, 8, R8, 0) == S_OK && front->SetColorSpace1(SDR) == S_OK,
        "return to SDR8 then HDR10 transport");
  formats(R8, R10, PQ);
  write(original);
  Check(front->Present(0, 0) == S_OK && state.last.color_space == SDR && state.creates == 1
            && state.foreign_prepares == 0 && state.foreign_presents == 0, "one native owner through resize and source switches");
  front.Reset();
  Check(state.references == 1, "native actual GPU retirement and owner release");
  native_hdr_case = nullptr;
  std::printf("native_sl_hdr_warp records=%u submitted=%u accepted=%u original_creates=%u\n",
      state.records, state.submitted, state.flipped, state.creates);
}
