/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in standalone_camera_source_tests.cpp with the camera fixtures.
void TestD12DepthColorCopy() {
  // The fixed upstream token decoder reads the executed declaration, with
  // no RDEF part to substitute for it. Keep the ordinary MRT write guard wired.
  std::array<uint32_t, 18> code{};
  code[0] = camera::mrt::shader::FourCC('D', 'X', 'B', 'C');
  code[6] = static_cast<uint32_t>(sizeof(code));
  code[7] = 1;
  code[8] = 36;
  code[9] = camera::mrt::shader::FourCC('S', 'H', 'E', 'X');
  code[10] = 28;
  code[11] = 0x50;
  code[12] = 7;
  code[13] = 0x04001858u;  // dcl_resource, Texture2D
  code[14] = 0x00107e46u;
  code[16] = 0x5555u;
  code[17] = 0x0100003eu;  // ret
  Check(camera::mrt::NoStorageWrites({code.data(), sizeof(code)}), "ordinary MRT recognises an executable SRV declaration");
  code[13] = 0x0400189cu;  // dcl_uav_typed
  code[14] = 0x0011ee46u;
  Check(!camera::mrt::NoStorageWrites({code.data(), sizeof(code)}), "ordinary MRT rejects an executable UAV declaration");
  Check(!camera::mrt::NoStorageWrites({code.data(), sizeof(code) - 4}), "ordinary MRT rejects truncated bytecode");

  using camera::internal::BaseColorRegion;
  using camera::internal::WholeColorCopy;
  const D3D12_RESOURCE_DESC color{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = 1280, .Height = 720,
                                  .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                  .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
  D3D12_TEXTURE_COPY_LOCATION from{}, to{};
  from.Type = to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  D3D12_BOX full{0, 0, 0, 1280, 720, 1};
  Check(BaseColorRegion(&from, &to, 0, 0, 0) && WholeColorCopy(color, color, 1280, 720, nullptr)
            && WholeColorCopy(color, color, 1280, 720, &full),
        "D12 whole base subresource, implicit or explicit full source box");
  full.right = 1279;
  Check(!WholeColorCopy(color, color, 1280, 720, &full) && !BaseColorRegion(&from, &to, 1, 0, 0),
        "D12 a missing column or nonzero destination offset breaks coverage");
  from.SubresourceIndex = 1;
  Check(!BaseColorRegion(&from, &to, 0, 0, 0), "D12 non-base source is not a whole frame");
  from.SubresourceIndex = 0;
  to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  Check(!BaseColorRegion(&from, &to, 0, 0, 0), "D12 placed footprints cannot link to a displayed texture");
  auto other = color;
  ++other.Width;
  Check(!WholeColorCopy(color, other, 1280, 720, nullptr), "D12 whole source is not necessarily a whole destination");
  other = color;
  other.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
  Check(!WholeColorCopy(color, other, 1280, 720, nullptr), "D12 copy does not infer color reinterpretation");
  other = color;
  other.SampleDesc.Count = 4;
  Check(!WholeColorCopy(other, color, 1280, 720, nullptr), "D12 MSAA resolve needs independent depth proof");
  other = color;
  other.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  Check(!WholeColorCopy(color, other, 1280, 720, nullptr), "D12 unobserved UAV writes exclude the destination");

  constexpr uintptr_t native = 1000, origin = 2001, displayed = 2002, rotated = 2003;
  camera::internal::DepthColorPath path;
  path.origin_generation = 7;
  path.Geometry(MAIN_DEPTH, origin);
  path.Transfer(rotated, displayed, 8);
  Check(!path.Matches(MAIN_DEPTH, 12, 2), "D12 display trace must reach the actual geometry writer");
  path.trace.Reset();
  path.Geometry(MAIN_DEPTH, origin);
  path.Transfer(origin, displayed, 8);
  Check(path.Matches(MAIN_DEPTH, 12, 2), "D12 upstream trace reaches the eligible DSV through one color copy");
  path.trace.Invalidate();
  Check(!path.Matches(MAIN_DEPTH, 12, 2), "D12 incomplete display trace cannot supply depth");

  enum class Case { COPY, UNRELATED, PRE_EVENT, NO_GENERATION, STALE_SOURCE, SAME_ALLOCATION, STALE_OUTPUT,
                    OTHER_LIST, RERECORD, OTHER_DESTINATION, REPEATED, OVERWRITE, TARGET_DRAW, EXTRA_DEPTH_DRAW,
                    SOURCE_RETIRED, OUTPUT_RETIRED, REPLAY, OTHER_DISPLAY,
                    MRT, MRT_NO_PSO, MRT_DISABLED, MRT_UNKNOWN_LATE };
  const auto accepted = [=](Case test) {
    constexpr camera::Viewport full_view{.width = 1280.f, .height = 720.f};
    const auto identify = +[](ID3D12Resource* value) -> uint64_t {
      return reinterpret_cast<uintptr_t>(value) == 2001 ? 7 : 8;
    };
    camera::Observer observe;
    auto token = observe.Activate(SOURCE, false);
    observe.AddList(LIST, native, SOURCE.device, ListKind::D12_DIRECT);
    const auto owner = std::shared_ptr<void>(reinterpret_cast<void*>(MAIN_DEPTH), [](void*) {});
    const auto draw = [&] {
      observe.BindViewport(LIST, full_view);
      observe.BindDepth(LIST, MAIN_DSV, MAIN_DEPTH, owner);
      observe.DrawGeometry(LIST);
    };
    draw();
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, native);
    camera::FrameTarget target{.source = SOURCE, .frame = {.epoch = 1, .sequence = 1}, .viewport = full_view};
    const auto previous = observe.SealFrame(token, target);
    if (!previous) return false;
    token = observe.Activate(SOURCE, false);
    const std::array<uintptr_t, 2> buffers{displayed, rotated};
    // CanReadDepth checks only the weak owner. No real reader is submitted here.
    const std::shared_ptr<renodx::addons::dlss5::scene_feed::dx12::DepthRequest> request(owner, nullptr);
    const bool mrt = test == Case::MRT || test == Case::MRT_NO_PSO || test == Case::MRT_DISABLED || test == Case::MRT_UNKNOWN_LATE;
    if (!observe.ArmDepth(token, *previous, 12, buffers, request, identify, mrt && test != Case::MRT_DISABLED)) return false;
    observe.ResetList(LIST);
    if (observe.OffscreenAllocation(LIST, displayed) || observe.OffscreenAllocation(LIST, origin) != identify) return false;
    observe.DepthClearView(LIST, MAIN_DEPTH, MAIN_DSV);
    observe.DepthClear(native, MAIN_DSV, true);
    constexpr auto color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr auto auxiliary_format = DXGI_FORMAT_R16G16_FLOAT;
    observe.DepthPipeline(LIST, true);
    if (mrt && test != Case::MRT_NO_PSO) observe.DepthMrtPipeline(native, true, color_format, auxiliary_format, false);
    observe.DepthScissor(LIST, 1280, 720);
    const auto attachments = mrt ? camera::internal::DepthRecording::Attachments{2400, color_format, auxiliary_format}
                                 : camera::internal::DepthRecording::Attachments{};
    observe.DepthTargets(LIST, MAIN_DEPTH, MAIN_DSV, origin, 1280, 720, test == Case::NO_GENERATION ? 0 : 7, attachments);
    draw();
    observe.DepthDraw(native, true);
    observe.DepthOverwrite(LIST, displayed);
    if (test != Case::PRE_EVENT) {
      auto query = observe.BeginDepthCopy(test == Case::OTHER_LIST ? native + 1 : native, origin,
                                          test == Case::OTHER_DESTINATION ? displayed + 9 : displayed);
      if (test == Case::RERECORD) observe.ResetList(LIST);
      if (query) observe.FinishDepthCopy(*query, test == Case::STALE_SOURCE ? 9 : 7,
                                         test == Case::SAME_ALLOCATION ? 7 : test == Case::STALE_OUTPUT ? 12 : 8);
    }
    if (test == Case::REPEATED) static_cast<void>(observe.BeginDepthCopy(native, origin, rotated));
    if (test == Case::OVERWRITE) observe.NativeDepthOverwrite(native, displayed);
    if (test == Case::UNRELATED) observe.NativeDepthOverwrite(native, rotated);
    if (test == Case::TARGET_DRAW) {
      observe.BindDepth(LIST, 0, 0);
      observe.DepthTargets(LIST, 0, 0, displayed, 0, 0);
      observe.DepthDraw(native, true);
    }
    if (test == Case::EXTRA_DEPTH_DRAW) observe.DepthDraw(native, true);
    if (test == Case::MRT_UNKNOWN_LATE) {
      observe.BindDepth(LIST, 0, 0);
      observe.DepthTargets(LIST, 0, 0, 0, 0, 0, 0, {.unresolved = true});
      observe.DepthDraw(native, true);
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {reinterpret_cast<ID3D12Resource*>(MAIN_DEPTH), 0, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                          D3D12_RESOURCE_STATE_DEPTH_READ};
    observe.DepthBarriers(native, {&barrier, 1});
    const auto proof = observe.CloseDepth(native);
    if (!proof) return false;
    observe.CloseList(LIST);
    if (test == Case::SOURCE_RETIRED) observe.RemoveResource(SOURCE.device, origin);
    if (test == Case::OUTPUT_RETIRED) observe.RemoveResource(SOURCE.device, displayed);
    const std::array batch{reinterpret_cast<ID3D12CommandList*>(native)};
    if (!observe.CanReadDepth(SOURCE.queue, token, MAIN_DEPTH, batch)) return false;
    NativeBatch(&observe, SOURCE, true, native);
    if (test == Case::REPLAY) NativeBatch(&observe, SOURCE, true, native);
    target.frame.sequence = 2;
    const auto current = observe.SealFrame(token, target);
    const auto presented = test == Case::OTHER_DISPLAY ? rotated : displayed;
    return current && proof->copied_generation && observe.ConfirmDepth(*proof, *current, 12, presented)
           && proof->MatchesColor(reinterpret_cast<ID3D12Resource*>(presented));
  };
  Check(accepted(Case::COPY), "D12 actual copy after ReShade pre-event binds current depth to the displayed buffer");
  Check(accepted(Case::MRT), "ordinary D12 whole color copy may follow a typed two-target geometry draw");
  Check(!accepted(Case::MRT_NO_PSO) && !accepted(Case::MRT_DISABLED) && !accepted(Case::MRT_UNKNOWN_LATE),
        "ordinary D12 second target requires recorded formats, opt-in and coverage of later draw destinations");
  Check(accepted(Case::UNRELATED), "D12 writes to another buffer preserve a certified copy");
  Check(!accepted(Case::PRE_EVENT), "D12 a cancelled ReShade copy does not establish a transfer");
  Check(!accepted(Case::STALE_SOURCE) && !accepted(Case::NO_GENERATION), "D12 offscreen allocation must survive to copy");
  Check(!accepted(Case::SAME_ALLOCATION) && !accepted(Case::STALE_OUTPUT), "D12 allocations must be distinct and current");
  Check(!accepted(Case::OTHER_LIST) && !accepted(Case::RERECORD), "D12 copy cannot bridge two recordings");
  Check(!accepted(Case::OTHER_DESTINATION) && !accepted(Case::OTHER_DISPLAY), "D12 actual backbuffer must be the copy target");
  Check(!accepted(Case::REPEATED) && !accepted(Case::OVERWRITE), "D12 another transfer or overwrite revokes the selected copy");
  Check(!accepted(Case::TARGET_DRAW) && !accepted(Case::EXTRA_DEPTH_DRAW), "D12 subsequent draws break color or depth pairing");
  Check(!accepted(Case::SOURCE_RETIRED) && !accepted(Case::OUTPUT_RETIRED), "D12 retired color identities block submit");
  Check(!accepted(Case::REPLAY), "D12 submission replay cannot reuse a copied color proof");
}
