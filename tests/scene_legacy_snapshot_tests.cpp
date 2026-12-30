/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>

#include "../bridge/scene_legacy_snapshot.hpp"

namespace {
namespace legacy = renodx::addons::dlss5::bridge::legacy;
namespace api = reshade::api;

void Check(bool value, const char* message) {
  if (value) return;
  std::fprintf(stderr, "FAIL %s\n", message);
  std::exit(1);
}

struct Store {
  static inline uint32_t held = 0, copies = 0;
  static inline uint64_t failed = 0;
  bool holding = false;
  ~Store() { Release(); }
  void Borrow(api::command_list*, const legacy::Surface&) noexcept {
    if (!std::exchange(holding, true)) ++held;
  }
  void Release() noexcept {
    if (std::exchange(holding, false)) --held;
  }
  legacy::Surface Save(api::command_list*, legacy::Surface surface, bool deleting) noexcept {
    surface.resource = {(deleting ? 2000ull : 1000ull) + ++copies};
    if (surface.id == failed) return {};
    return surface;
  }
};

void CheckVersions() {
  int immediate;
  auto* list = reinterpret_cast<api::command_list*>(&immediate);
  legacy::snapshot::Collection<Store> saves;
  const legacy::Surface motion{.resource = {44}, .view = {55}, .id = 71, .format = api::format::r16g16_float,
                               .width = 640, .height = 360, .subresource = 2, .x = 3, .y = 4};
  const legacy::Surface depth{.resource = {45}, .view = {56}, .id = 72, .format = api::format::d32_float,
                              .width = 960, .height = 540, .depth = true};
  const auto original = legacy::Pass{.depth = depth, .motion = motion, .order = 2,
                                     .motion_stable = true, .depth_stable = true, .reversed = false};
  const legacy::Draw draw{.list = list, .order = original.order};

  saves.Open(list, {.motion = true, .depth = true});
  auto pass = original;
  saves.Temporal(draw, pass);
  saves.Close(pass);
  Check(!Store::copies && Store::held == 2 && pass.motion.resource == motion.resource
            && pass.depth.resource == depth.resource, "borrow live game fields without a copy");

  saves.Open(list, {.motion = true, .depth = true});
  Check(!Store::held, "next interval retires the previous borrows");
  saves.Temporal(draw, pass);
  auto other = motion;
  other.id = 73;
  ++other.subresource;
  saves.Transfer(other);
  saves.Draw({.list = list, .color_mask = 0, .colors = std::span(&motion, 1), .depth = depth, .mask_known = true});
  Check(!Store::copies, "unrelated subresource and read-only bindings do not start a copy");
  auto second = motion;
  second.slot = 1;
  saves.Draw({.list = list, .color_mask = 0, .colors = std::span(&second, 1), .mask_known = true});
  Check(Store::copies == 1, "a disabled RT0 does not mask an overwritten RT1");
  saves.Clear(motion);
  auto later = original;
  later.order = 7;
  saves.Temporal({.list = list, .order = later.order}, later);
  saves.Transfer(motion);
  saves.Destroy(depth.resource);
  Check(Store::copies == 3, "one copy per changed version with a single shared depth");
  for (auto* candidate : {&pass, &later}) {
    // The graph invalidated the game views at the corresponding writes.
    candidate->motion.resource = candidate->depth.resource = {};
    candidate->temporal = true;
    saves.Close(*candidate);
    Check(candidate->motion.resource.handle == (candidate == &pass ? 1001 : 1002)
              && candidate->depth.resource.handle == 2003 && candidate->motion.id == motion.id
              && !candidate->motion.view.handle && !candidate->motion.subresource
              && candidate->motion.x == 3 && candidate->motion.y == 4
              && candidate->depth.width == depth.width && candidate->reversed == false,
          "pass order selects the right version without mixing the active rectangles");
  }

  auto independent = original;
  independent.order = independent.depth_order = 7;
  independent.motion_order = 2;
  independent.motion.resource = independent.depth.resource = {};
  saves.Close(independent);
  Check(independent.motion.resource.handle == 1001 && independent.depth.resource.handle == 2003,
        "motion and depth retain the reads from different passes");

  auto picked = original;
  picked.order = 0;
  picked.depth.resource = picked.motion.resource = {};
  picked.reversed = true;
  saves.Close(picked);
  Check(picked.motion.resource.handle == 1002 && picked.depth.resource.handle == 2003 && picked.reversed == false,
        "independent picks recover the latest version and the direction before its clear");

  saves.Open(list, {.motion = true, .depth = true});
  Store::failed = depth.id;
  auto only_motion = original;
  only_motion.depth = {};
  saves.Temporal(draw, only_motion);
  auto only_depth = original;
  only_depth.motion = {};
  saves.Temporal(draw, only_depth);
  saves.Clear(depth);
  saves.Transfer(motion);
  auto selected = original;
  selected.depth.resource = selected.motion.resource = {};
  saves.Close(selected);
  Check(!selected.depth && selected.motion.resource.handle == 1005, "depth failure preserves independent motion");
  saves.Open(list, {.depth = true});
  Store::failed = 0;
  saves.Temporal(draw, original);
  saves.Transfer(motion);
  saves.Draw({.list = list, .depth_write = true, .depth = depth});
  selected = original;
  selected.depth.resource = selected.motion.resource = {};
  saves.Close(selected);
  Check(!selected.motion && selected.depth.resource.handle == 1006, "depth survives with no requested motion");

  saves.Open(list, {.layers = true});
  saves.Temporal(draw, original);
  saves.Clear(depth);
  selected = original;
  selected.depth.resource = selected.motion.resource = {};
  saves.Close(selected);
  Check(!selected.motion && !selected.depth && Store::copies == 6 && !Store::held, "no readback of retired guides");
  saves.Open(list, {.depth = true});
  saves.Temporal({.list = list, .direct = false}, only_depth);
  saves.Clear(depth);
  selected.order = 0;
  selected.depth.width = 64;
  saves.Close(selected);
  Check(selected.depth.width == depth.width, "the recovered segment retains its own viewport");
  selected.depth.resource = {};
  Store::failed = depth.id;
  only_depth.order = 9;
  saves.Temporal({.list = list, .order = 9, .direct = false}, only_depth);
  saves.Clear(depth);
  selected.order = 0;
  saves.Close(selected);
  Check(!selected.depth && Store::copies == 8 && Store::held == 1,
        "write-only segments reuse the scratch plane without reviving a previous success");
  saves.Reset();
}

void CheckProbes() {
  int immediate;
  auto* list = reinterpret_cast<api::command_list*>(&immediate);
  legacy::snapshot::Collection<Store> saves;
  const legacy::Surface motion{.resource = {50}, .id = 1, .width = 640, .height = 360};
  const legacy::Surface depth{.resource = {51}, .id = 2, .width = 640, .height = 360, .depth = true};
  const legacy::Surface alternate_m{.resource = {52}, .id = 3, .width = 320, .height = 180, .x = 4};
  const legacy::Surface alternate_d{.resource = {53}, .id = 4, .width = 960, .height = 540, .depth = true};
  const legacy::Pass picture{.depth = depth, .motion = motion, .order = 20, .motion_stable = true,
                              .depth_stable = true, .reversed = true, .linked_motion = true, .linked_depth = true,
                              .alternate_motion = {alternate_m, 18}, .alternate_depth = {alternate_d, 19, false}};
  const auto copies = Store::copies;
  Store::failed = 0;
  saves.Open(list, {.motion = true, .depth = true});
  saves.Temporal({.list = list, .order = 20}, picture);
  saves.Clear(alternate_d);
  saves.Transfer(alternate_m);
  auto fields = picture;
  fields.alternate_motion.image.resource = fields.alternate_depth.image.resource = {};
  fields.alternate_motion.image.width = 111;
  fields.alternate_depth.reversed = true;
  saves.Close(fields);
  Check(Store::held == 4 && Store::copies == copies + 2 && fields.motion.resource == motion.resource
            && fields.depth.resource == depth.resource && fields.alternate_depth.image && fields.alternate_motion.image
            && fields.alternate_motion.image.width == alternate_m.width && fields.alternate_motion.image.x == 4
            && fields.alternate_depth.reversed == false && fields.reversed == true,
        "a probe retains its own read, viewport and depth direction without copying the primaries");
  saves.Open(list, {.motion = true, .depth = true});
  Store::failed = depth.id;
  saves.Temporal({.list = list, .order = 20}, picture);
  saves.Clear(depth);
  fields = picture;
  fields.depth.resource = {};
  saves.Close(fields);
  Check(fields.depth.id == alternate_d.id && fields.depth_order == 19 && !fields.alternate_depth.image
            && fields.reversed == false && !fields.linked_depth && fields.motion.id == motion.id
            && fields.alternate_motion.image.id == alternate_m.id,
        "a failed primary depth save promotes only the surviving depth probe");
  saves.Open(list, {.motion = true});
  Store::failed = alternate_m.id;
  saves.Temporal({.list = list, .order = 20}, picture);
  saves.Clear(alternate_m);
  fields = picture;
  saves.Close(fields);
  Check(Store::held == 2 && fields.motion.resource == motion.resource && !fields.alternate_motion.image,
        "a failed probe cannot leak an overwritten image or suppress the original field");
  Store::failed = 0;
}

// Exercise the actual copy against destructive writes on WARP. The mock
// above covers selection and lifetime, not the bytes supplied by a device.
void CheckDepthMotion10() {
  using Microsoft::WRL::ComPtr;
  ComPtr<ID3D10Device> device;
  Check(SUCCEEDED(D3D10CreateDevice(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_SDK_VERSION, &device)),
        "create D3D10 WARP device");
  constexpr UINT WIDTH = 64, HEIGHT = 32;
  const auto read = [&](ID3D10Texture2D* image) {
    D3D10_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    Check(desc.Width == WIDTH && desc.Height == HEIGHT && desc.ArraySize == 1 && desc.MipLevels == 1,
          "only the requested slice and mip are saved");
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ComPtr<ID3D10Texture2D> staging;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "create readback");
    device->CopyResource(staging.Get(), image);
    D3D10_MAPPED_TEXTURE2D mapped{};
    Check(SUCCEEDED(staging->Map(0, D3D10_MAP_READ, 0, &mapped)), "map saved plane");
    const auto value = *static_cast<const uint32_t*>(mapped.pData);
    staging->Unmap(0);
    return value;
  };

  D3D10_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                            .Format = DXGI_FORMAT_D32_FLOAT, .SampleDesc = {1, 0}, .BindFlags = D3D10_BIND_DEPTH_STENCIL};
  ComPtr<ID3D10Texture2D> z;
  ComPtr<ID3D10DepthStencilView> dsv;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &z))
            && SUCCEEDED(device->CreateDepthStencilView(z.Get(), nullptr, &dsv)), "create scene depth");
  const legacy::Surface depth{.resource = {reinterpret_cast<uintptr_t>(z.Get())},
                               .format = api::format::d32_float, .width = WIDTH, .height = HEIGHT, .depth = true};
  device->ClearDepthStencilView(dsv.Get(), D3D10_CLEAR_DEPTH, .25f, 0);
  ComPtr<ID3D10Predicate> predicate, restored;
  const D3D10_QUERY_DESC query{D3D10_QUERY_OCCLUSION_PREDICATE};
  Check(SUCCEEDED(device->CreatePredicate(&query, &predicate)), "create scene predicate");
  predicate->Begin();
  predicate->End();
  device->SetPredication(predicate.Get(), TRUE);
  legacy::Snapshot10 saved;
  Check(saved.Save(device.Get(), depth) && saved.Format() == DXGI_FORMAT_R32_TYPELESS, "save typed DSV as readable plane");
  BOOL value = FALSE;
  device->GetPredication(&restored, &value);
  device->SetPredication(nullptr, FALSE);
  Check(restored == predicate && value, "restore application predicate");
  device->ClearDepthStencilView(dsv.Get(), D3D10_CLEAR_DEPTH, 1, 0);
  Check(read(saved.Get()) == std::bit_cast<uint32_t>(.25f), "read the depth before clear");

  desc = {.Width = 2 * WIDTH, .Height = 2 * HEIGHT, .MipLevels = 2, .ArraySize = 2,
          .Format = DXGI_FORMAT_R16G16_FLOAT, .SampleDesc = {1, 0}, .BindFlags = D3D10_BIND_RENDER_TARGET};
  ComPtr<ID3D10Texture2D> vectors;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &vectors)), "create layered game motion");
  const legacy::Surface motion{.resource = {reinterpret_cast<uintptr_t>(vectors.Get())},
                               .format = api::format::r16g16_float, .width = WIDTH, .height = HEIGHT,
                               .subresource = D3D10CalcSubresource(1, 1, 2)};
  std::array<uint32_t, WIDTH * HEIGHT> field;
  constexpr uint32_t VECTOR = 0x3c00bc00u;  // (-1, +1) as FP16
  field.fill(VECTOR);
  device->UpdateSubresource(vectors.Get(), motion.subresource, nullptr, field.data(), WIDTH * 4, 0);
  Check(saved.Save(device.Get(), motion), "select game motion slice");
  field.fill(0);
  device->UpdateSubresource(vectors.Get(), motion.subresource, nullptr, field.data(), WIDTH * 4, 0);
  Check(read(saved.Get()) == VECTOR, "read the original vector components");
  auto* reused = saved.Get();
  Check(saved.Save(device.Get(), motion) && saved.Get() == reused && !read(saved.Get()),
        "reuse storage with current contents");
  saved.Reset();
  Check(!saved.Get(), "retire private image on reset");
}
}  // namespace

int main() {
  CheckVersions();
  CheckProbes();
  CheckDepthMotion10();
  std::puts("legacy snapshots: PASS");
}
