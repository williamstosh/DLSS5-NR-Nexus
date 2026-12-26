/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <cstdio>
#include <cstdlib>
#include <limits>

#include "../../bridge/color.hpp"
#include "../../bridge/vulkan.hpp"
#include "parity_receipt.hpp"

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
namespace backend = renodx::addons::dlss5::temporal_backend;
using Api = bridge::Api;
using Color = reshade::api::color_space;

constexpr auto SDR = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
constexpr auto LINEAR = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
constexpr auto PQ = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
constexpr auto UNSUPPORTED = DXGI_COLOR_SPACE_CUSTOM;
constexpr auto R10 = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr auto FP16 = DXGI_FORMAT_R16G16B16A16_FLOAT;

void Check(bool valid, const char* reason) {
  if (!valid) {
    std::fprintf(stderr, "Color verification failed: %s\n", reason);
    std::exit(1);
  }
}

struct Swapchain {
  HRESULT result = DXGI_ERROR_NOT_FOUND;
  DXGI_COLOR_SPACE_TYPE tag = SDR;
  UINT bytes = sizeof(tag);

  HRESULT GetPrivateData(REFGUID guid, UINT* size, void* data) const {
    constexpr GUID expected{0x018b57e4, 0x1493, 0x4953, {0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x05, 0xe5}};
    Check(guid == expected && *size == sizeof(tag), "ReShade color tag and size");
    if (result == S_OK) {
      *size = bytes;
      *static_cast<DXGI_COLOR_SPACE_TYPE*>(data) = tag;
    }
    return result;
  }
};

struct MetadataChain {
  bool patched = true, temporal = false, forward = true, receipt = true, unwrapped = false;
  UINT role = 0, calls = 0;
  HRESULT result = S_OK;
  bridge::HdrMetadata snapshot;
  backend::HdrMetadataOutputDxgi output{.generation = 1, .format = R10, .color_space = PQ};

  HRESULT GetPrivateData(REFGUID key, UINT* size, void* data) const {
    if (key == bridge::HDR_SNAPSHOT) return backend::ReadVideoProperty(size, data, snapshot);
    if (key == bridge::HDR_ROLE && receipt) return backend::ReadVideoProperty(size, data, role);
    if (key == bridge::kReShadeSwapchainColorSpace) return backend::ReadVideoProperty(size, data, output.color_space);
    if (temporal && key == backend::APPLICATION_FRAME_IDENTITY_DXGI) {
      return backend::ReadVideoProperty(size, data, backend::ApplicationFrameIdentityDxgi{.buffer_generation = output.generation});
    }
    if (temporal && key == backend::HDR_METADATA_OUTPUT_DXGI) return backend::ReadVideoProperty(size, data, output);
    return DXGI_ERROR_NOT_FOUND;
  }

  HRESULT SetPrivateData(REFGUID key, UINT size, const void* data) {
    Check(key == bridge::HDR_ROLE && ((data && size == sizeof(role)) || (!data && !size)), "private delivery request");
    role = data ? *static_cast<const UINT*>(data) : 0;
    return S_OK;
  }

  HRESULT GetDesc1(DXGI_SWAP_CHAIN_DESC1* desc) const {
    desc->Format = output.format;
    return S_OK;
  }

  HRESULT SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* payload) {
    Check(role == (unwrapped ? 0u : bridge::HDR_FORWARD), "role is only used on the legacy host");
    ++calls;
    if (!patched) return S_OK;
    if (result != S_OK) return result;
    if (!unwrapped) role = bridge::HDR_ACCEPTED;
    if (!forward) return S_OK;
    if (type == DXGI_HDR_METADATA_TYPE_HDR10) {
      Check(size == sizeof(snapshot.value) && payload, "HDR10 struct");
      snapshot = {.kind = bridge::HdrMetadataKind::HDR10, .value = *static_cast<DXGI_HDR_METADATA_HDR10*>(payload)};
    } else {
      Check(type == DXGI_HDR_METADATA_TYPE_NONE && !size && !payload, "explicit clear");
      snapshot = {.kind = bridge::HdrMetadataKind::CLEAR};
    }
    ++output.accepted;
    return S_OK;
  }
};

void CheckMetadata() {
  using Kind = bridge::HdrMetadataKind;
  bridge::Route route{.generation = 9, .api = Api::D3D10, .format = R10, .color = PQ};
  bridge::HdrDelivery delivery;
  bridge::Frame frame{};
  MetadataChain source, target;
  Check(delivery.Apply(nullptr, route, frame) == S_FALSE, "no data needs no DXGI call");
  source.snapshot.kind = Kind::HDR10;
  source.snapshot.value.MaxContentLightLevel = 800;
  frame.hdr = bridge::ReadSourceMetadata(source);
  bridge::Mailbox mailbox;
  Check(mailbox.Claim(bridge::Owner::FREE, bridge::Owner::SOURCE), "source slot");
  mailbox.frame = frame;
  mailbox.Publish(bridge::Owner::POSTED);
  source.snapshot.value.MaxContentLightLevel = 1200;
  Check(mailbox.Claim(bridge::Owner::POSTED, bridge::Owner::RECEIVER)
            && mailbox.frame.hdr.value.MaxContentLightLevel == 800, "immutable snapshot across source changes");
  target.patched = false;
  Check(delivery.ApplyTo(target, route, mailbox.frame) == E_NOTIMPL && !target.role, "stock ReShade swallowed the call");
  MetadataChain owner;
  owner.unwrapped = true;
  owner.receipt = false;
  bridge::HdrDelivery direct;
  Check(direct.ApplyTo(owner, route, mailbox.frame, true) == S_OK && !owner.role && owner.calls == 1
            && owner.snapshot.value.MaxContentLightLevel == 800, "direct output below the stock proxy");
  owner.temporal = true;
  owner.forward = false;
  ++route.generation;
  Check(direct.ApplyTo(owner, route, mailbox.frame, true) == E_UNEXPECTED, "unwrapped owner must still confirm delivery");
  owner.forward = true;
  Check(direct.ApplyTo(owner, route, mailbox.frame, true) == S_OK && direct.TemporalOwner()
            && direct.ApplyTo(owner, route, mailbox.frame, true) == S_FALSE, "unwrapped owner receipt and deduplication");
  target.patched = true;
  Check(delivery.ApplyTo(target, route, mailbox.frame) == S_OK && !delivery.TemporalOwner()
            && !target.role && target.snapshot.value.MaxContentLightLevel == 800, "direct owner accepted");
  Check(delivery.ApplyTo(target, route, mailbox.frame) == S_FALSE && target.calls == 2, "redraw skips repeated metadata");
  source.snapshot.kind = Kind::CLEAR;
  frame.hdr = bridge::ReadSourceMetadata(source);
  Check(delivery.ApplyTo(target, route, frame) == S_OK && target.snapshot.kind == Kind::CLEAR,
        "clear after skipped HDR frame");
  target.temporal = true;
  target.forward = false;
  frame = mailbox.frame;
  Check(delivery.ApplyTo(target, route, frame) == E_UNEXPECTED, "no false success on swallowed temporal request");
  target.forward = true;
  target.output.format = FP16;
  target.output.color_space = LINEAR;
  Check(delivery.ApplyTo(target, route, frame) == DXGI_ERROR_UNSUPPORTED, "physical target is scRGB");
  target.output.format = R10;
  target.output.color_space = PQ;
  target.result = DXGI_ERROR_DEVICE_REMOVED;
  Check(delivery.ApplyTo(target, route, frame) == DXGI_ERROR_DEVICE_REMOVED && !target.role, "propagate owner failure");
  target.result = S_OK;
  Check(delivery.ApplyTo(target, route, frame) == S_OK && delivery.TemporalOwner(), "temporal output confirmed");
  Check(delivery.ApplyTo(target, route, frame) == S_FALSE, "skip duplicate on same output generation");
  target.receipt = false;
  frame.hdr.value.MaxContentLightLevel = 900;
  Check(delivery.ApplyTo(target, route, frame) == E_NOTIMPL && target.snapshot.value.MaxContentLightLevel == 900,
        "lost receipt after output changed");
  target.receipt = true;
  frame = mailbox.frame;
  Check(delivery.ApplyTo(target, route, frame) == S_OK && target.snapshot.value.MaxContentLightLevel == 800,
        "restore previous value after lost receipt");
  ++target.output.generation;
  Check(delivery.ApplyTo(target, route, frame) == S_OK, "replay after output recreation");
  Check(delivery.ApplyTo(target, route, {}) == S_OK && target.snapshot.kind == Kind::CLEAR,
        "loss of prior HDR10 state retires stale metadata");
  route.api = Api::OPENGL;
  Check(!bridge::ValidFrameMetadata(route, frame), "no unverified metadata producer");
  route.api = Api::D3D12;
  route.color = SDR;
  Check(!bridge::ValidFrameMetadata(route, frame), "no metadata on SDR");
  route.color = PQ;
  frame.hdr.kind = Kind::CLEAR;
  Check(!bridge::ValidFrameMetadata(route, frame), "clear must not contain data");
  frame.hdr.kind = static_cast<Kind>(9);
  Check(!bridge::ValidFrameMetadata(route, frame), "unknown wire discriminant");
}

struct VulkanChain final : reshade::api::swapchain {
  Color color = Color::hdr10_pq;
  VkHdrMetadataEXT* slot = nullptr;
  uint64_t get_native() const override { return 0x123400005678ull; }
  void get_private_data(const uint8_t*, uint64_t* data) const override { *data = reinterpret_cast<uintptr_t>(slot); }
  void set_private_data(const uint8_t* key, uint64_t value) override {
    constexpr GUID expected{0x63c61e88, 0x418a, 0x4a5a, {0x8f, 0x0f, 0xff, 0x36, 0x7f, 0x77, 0x70, 0x5f}};
    Check(!std::memcmp(key, &expected, sizeof(expected)), "Vulkan layer registration");
    slot = reinterpret_cast<VkHdrMetadataEXT*>(static_cast<uintptr_t>(value));
  }
  reshade::api::device* get_device() override { return nullptr; }
  void* get_hwnd() const override { return nullptr; }
  reshade::api::resource get_back_buffer(uint32_t) override { return {}; }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(Color) const override { return true; }
  Color get_color_space() const override { return color; }
};

void CheckVulkanMetadata() {
  using Kind = bridge::HdrMetadataKind;
  VulkanChain chain, second;
  bridge::VulkanHdrMetadata metadata, other;
  second.color = Color::scrgb;
  metadata.Attach(&chain);
  other.Attach(&second);
  Check(chain.slot && !second.slot && metadata.Read(PQ).kind == Kind::UNKNOWN, "Vulkan only opts in PQ chains");
  second.color = Color::hdr10_pq;
  other.Attach(&second);
  Check(second.slot && second.slot != chain.slot, "distinct Vulkan registrations");
  *chain.slot = {.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
                 .displayPrimaryRed = {.680f, .320f}, .displayPrimaryGreen = {.265f, .690f},
                 .displayPrimaryBlue = {.150f, .060f}, .whitePoint = {.3127f, .329f},
                 .maxLuminance = 1000.f, .minLuminance = .001f,
                 .maxContentLightLevel = 2000.f, .maxFrameAverageLightLevel = 500.f};
  bridge::Route route{.generation = 1, .api = Api::VULKAN, .format = R10, .color = PQ};
  bridge::Frame frame{.hdr = metadata.Read(PQ)};
  Check(bridge::ValidFrameMetadata(route, frame) && frame.hdr.kind == Kind::HDR10
            && frame.hdr.value.RedPrimary[0] == 34000 && frame.hdr.value.WhitePoint[1] == 16450
            && frame.hdr.value.MaxMasteringLuminance == 1000 && frame.hdr.value.MinMasteringLuminance == 10
            && frame.hdr.value.MaxContentLightLevel == 2000 && frame.hdr.value.MaxFrameAverageLightLevel == 500,
        "Vulkan HDR10 wire units");
  Check(other.Read(PQ).kind == Kind::UNKNOWN && metadata.Read(LINEAR).kind == Kind::UNKNOWN,
        "no metadata leakage to other chains or encodings");
  MetadataChain target;
  target.temporal = true;
  bridge::HdrDelivery delivery;
  chain.slot->maxContentLightLevel = 450.f;
  Check(delivery.ApplyTo(target, route, frame) == S_OK && target.snapshot.value.MaxContentLightLevel == 2000,
        "pending Vulkan frame retains original snapshot");
  frame.hdr = metadata.Read(PQ);
  Check(delivery.ApplyTo(target, route, frame) == S_OK && target.snapshot.value.MaxContentLightLevel == 450
            && delivery.ApplyTo(target, route, frame) == S_FALSE, "Vulkan metadata updates persist");
  chain.slot->maxLuminance = std::numeric_limits<float>::quiet_NaN();
  Check(metadata.Read(PQ).kind == Kind::UNKNOWN, "non-finite metadata rejected");
  metadata.Detach(&chain);
  Check(!chain.slot && metadata.Read(PQ).kind == Kind::UNKNOWN, "Vulkan registration retired");
  metadata.Attach(&chain);
  Check(metadata.Read(PQ).kind == Kind::UNKNOWN, "recreated swapchain does not inherit stale metadata");
  metadata.Detach(&chain);
  other.Detach(&second);
  Check(!bridge::ValidFrameMetadata(route, {.hdr = {.kind = Kind::CLEAR}}), "Vulkan cannot synthesize a DXGI clear");
}
}  // namespace

int main() {
  Swapchain chain;
  const auto resolve = [&](DXGI_FORMAT format, Color reported = Color::unknown) {
    return bridge::Dx10Color(chain, format, reported);
  };
  Check(resolve(DXGI_FORMAT_B8G8R8A8_UNORM) == SDR && resolve(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) == SDR,
        "legacy SDR and sRGB view");
  Check(resolve(R10) == SDR && resolve(FP16) == LINEAR, "untagged DXGI defaults");
  Check(resolve(DXGI_FORMAT_UNKNOWN) == UNSUPPORTED && resolve(DXGI_FORMAT_R32_FLOAT) == UNSUPPORTED,
        "unshareable source");
  Check(resolve(R10, Color::hdr10_pq) == PQ && resolve(FP16, Color::scrgb) == LINEAR,
        "public DXGI signal without private tag");
  Check(resolve(R10, Color::hdr10_hlg) == UNSUPPORTED, "explicit unsupported signal");

  chain.result = S_OK;
  chain.tag = PQ;
  Check(resolve(R10) == PQ && resolve(R10, Color::srgb) == PQ, "explicit PQ takes precedence");
  Check(resolve(DXGI_FORMAT_B8G8R8A8_UNORM) == UNSUPPORTED && resolve(FP16) == UNSUPPORTED, "PQ format mismatch");
  chain.tag = LINEAR;
  Check(resolve(FP16) == LINEAR && resolve(R10) == UNSUPPORTED, "explicit scRGB format");
  chain.tag = SDR;
  Check(resolve(R10) == SDR && resolve(FP16) == UNSUPPORTED, "new SDR tag invalidates previous scRGB");
  chain.tag = DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
  Check(resolve(R10) == UNSUPPORTED, "studio range is not full range");
  chain.tag = PQ;
  chain.bytes = 2;
  Check(resolve(R10) == UNSUPPORTED, "malformed tag");
  chain.result = DXGI_ERROR_MORE_DATA;
  Check(resolve(R10) == UNSUPPORTED, "oversized tag");
  chain.result = E_FAIL;
  Check(resolve(R10) == UNSUPPORTED, "query failure is not absence");

  for (const auto api : {Api::D3D9, Api::D3D10, Api::D3D11, Api::D3D12, Api::OPENGL, Api::VULKAN}) {
    Check(bridge::SourceColor(api, Color::scrgb) == LINEAR && bridge::SourceColor(api, Color::hdr10_pq) == PQ,
          "preserve explicit HDR");
    Check(bridge::SourceColor(api, Color::hdr10_hlg) == UNSUPPORTED, "no implicit HLG conversion");
    const auto unknown = bridge::SourceColor(api, Color::unknown);
    Check(unknown == (api == Api::D3D9 || api == Api::OPENGL ? SDR : UNSUPPORTED)
              && !bridge::ValidColor(FP16, unknown), "legacy defaults are limited to eligible SDR formats");
  }
  CheckMetadata();
  CheckVulkanMetadata();
  std::puts("NR_RELEASE_PARITY cross-api-color source unknown-sdr=dx9,gl dx10=tag-or-dxgi pq=r10 linear=fp16 hlg=refused");
  std::puts("NR_RELEASE_PARITY cross-api-color snapshot posted=800 subsequent=1200 clear=explicit invalid-wire=refused");
  std::puts("NR_RELEASE_PARITY cross-api-color delivery direct=confirmed temporal=confirmed swallowed=refused "
            "scrgb=refused duplicate=skipped recreation=replayed");
  nr::test::cross_api::Receipt("cross-api-color");
  std::printf("PASS CPU mock source color and HDR metadata delivery, %zu-bit\n", sizeof(void*) * 8);
}
