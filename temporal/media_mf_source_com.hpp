/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include "media_mf_source.hpp"

namespace renodx::addons::dlss5::temporal_media::mf::source_authority {

using Microsoft::WRL::ComPtr;

struct DecodedTexture {
  Sample sample;
  ComPtr<ID3D11Texture2D> texture;
};

inline std::optional<DecodedTexture> ReadSampleTexture(IMFSample* sample) {
  LONGLONG pts = 0;
  DWORD count = 0;
  if (sample == nullptr || FAILED(sample->GetSampleTime(&pts))
      || FAILED(sample->GetBufferCount(&count)) || count != 1) return std::nullopt;
  ComPtr<IUnknown> identity;
  ComPtr<IMFMediaBuffer> buffer;
  ComPtr<IMFDXGIBuffer> dxgi;
  ComPtr<ID3D11Texture2D> texture;
  UINT subresource = 0;
  if (FAILED(sample->QueryInterface(IID_PPV_ARGS(&identity))) || FAILED(sample->GetBufferByIndex(0, &buffer))
      || FAILED(buffer.As(&dxgi)) || FAILED(dxgi->GetResource(IID_PPV_ARGS(&texture)))
      || FAILED(dxgi->GetSubresourceIndex(&subresource))) return std::nullopt;
  ComPtr<ID3D11Device> device;
  texture->GetDevice(&device);
  if (!device) return std::nullopt;
  return DecodedTexture{.sample = {.identity = reinterpret_cast<uintptr_t>(identity.Get()),
                                   .surface = {.texture = reinterpret_cast<uintptr_t>(texture.Get()),
                                               .device = reinterpret_cast<uintptr_t>(device.Get()),
                                               .subresource = subresource},
                                   .pts_100ns = pts},
                        .texture = std::move(texture)};
}

// DXGI storage determines actual plane layout; it supplies no media color tag.
inline std::optional<SourceInterpretation> ReadInterpretation(IMFMediaType* type, IMFSample* sample,
                                                               const D3D11_TEXTURE2D_DESC& storage,
                                                               uint32_t subresource) {
  if (type == nullptr || sample == nullptr || storage.MipLevels == 0 || storage.ArraySize == 0
      || subresource / storage.MipLevels >= storage.ArraySize || storage.SampleDesc.Count != 1) return std::nullopt;
  GUID subtype = {};
  if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype))
      || !((subtype == MFVideoFormat_NV12 && storage.Format == DXGI_FORMAT_NV12)
           || (subtype == MFVideoFormat_P010 && storage.Format == DXGI_FORMAT_P010))) return std::nullopt;
  const auto mip = subresource % storage.MipLevels;
  SourceInterpretation interpretation{
      .dxgi_format = static_cast<uint32_t>(storage.Format),
      .storage_width = (std::max)(storage.Width >> mip, 1u),
      .storage_height = (std::max)(storage.Height >> mip, 1u)};
  if (FAILED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &interpretation.coded_width, &interpretation.coded_height))
      || interpretation.coded_width == 0 || interpretation.coded_height == 0
      || interpretation.coded_width > interpretation.storage_width || interpretation.coded_height > interpretation.storage_height) {
    return std::nullopt;
  }
  const auto known = [type](REFGUID key, UINT32 first, UINT32 last) -> std::optional<uint32_t> {
    UINT32 value = 0;
    if (FAILED(type->GetUINT32(key, &value)) || value < first || value >= last) return std::nullopt;
    return value;
  };
  interpretation.primaries = known(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709, MFVideoPrimaries_Last);
  interpretation.matrix = known(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709, MFVideoTransferMatrix_Last);
  interpretation.transfer = known(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_10, MFVideoTransFunc_Last);
  interpretation.range = known(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_0_255, MFNominalRange_Last);
  interpretation.chroma_siting = known(MF_MT_VIDEO_CHROMA_SITING, 1, 0x10);
  PixelAspect aspect;
  if (SUCCEEDED(MFGetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, &aspect.numerator, &aspect.denominator))
      && aspect.numerator != 0 && aspect.denominator != 0) {
    interpretation.pixel_aspect = aspect;
  }
  const auto sample_flag = [sample](REFGUID key) -> std::optional<bool> {
    UINT32 value = 0;
    if (FAILED(sample->GetUINT32(key, &value))) return std::nullopt;
    return value != 0;
  };
  const auto scan = known(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive, MFVideoInterlace_Last);
  const auto interlaced = sample_flag(MFSampleExtension_Interlaced);
  interpretation.progressive = (scan == MFVideoInterlace_Progressive && !interlaced.value_or(false)
      || scan == MFVideoInterlace_MixedInterlaceOrProgressive && interlaced == false)
      && !sample_flag(MFSampleExtension_SingleField).value_or(false)
      && !sample_flag(MFSampleExtension_RepeatFirstField).value_or(false);
  UINT32 rotation = 0;
  if (SUCCEEDED(type->GetUINT32(MF_MT_VIDEO_ROTATION, &rotation))
      && (rotation == MFVideoRotationFormat_0 || rotation == MFVideoRotationFormat_90
          || rotation == MFVideoRotationFormat_180 || rotation == MFVideoRotationFormat_270)) {
    interpretation.rotation_degrees = rotation;
  }
  UINT32 pan_scan = FALSE;
  type->GetUINT32(MF_MT_PAN_SCAN_ENABLED, &pan_scan);
  const std::array<const GUID*, 2> apertures = (pan_scan
      ? std::array<const GUID*, 2>{&MF_MT_PAN_SCAN_APERTURE, nullptr}
      : std::array<const GUID*, 2>{&MF_MT_MINIMUM_DISPLAY_APERTURE, &MF_MT_GEOMETRIC_APERTURE});
  for (const auto* key : apertures) {
    if (key == nullptr) break;
    MFVideoArea area = {};
    UINT32 size = 0;
    const auto hr = type->GetBlob(*key, reinterpret_cast<UINT8*>(&area), sizeof(area), &size);
    if (hr == MF_E_ATTRIBUTENOTFOUND) continue;
    if (FAILED(hr) || size != sizeof(area) || area.Area.cx <= 0 || area.Area.cy <= 0) return std::nullopt;
    const auto x = static_cast<int32_t>(area.OffsetX.value) * 65536 + area.OffsetX.fract;
    const auto y = static_cast<int32_t>(area.OffsetY.value) * 65536 + area.OffsetY.fract;
    if (x < 0 || y < 0 || x + static_cast<int64_t>(area.Area.cx) * 65536 > static_cast<int64_t>(interpretation.coded_width) * 65536
        || y + static_cast<int64_t>(area.Area.cy) * 65536 > static_cast<int64_t>(interpretation.coded_height) * 65536) {
      return std::nullopt;
    }
    interpretation.aperture = SourceAperture{.x_16_16 = x, .y_16_16 = y,
        .width = static_cast<uint32_t>(area.Area.cx), .height = static_cast<uint32_t>(area.Area.cy)};
    break;
  }
  return interpretation;
}


struct DecoderGraph {
  DecoderBinding binding;
  ComPtr<IMFTransform> decoder;
  ComPtr<IMFStreamSink> sink;
};

inline std::optional<DecoderGraph> GetCurrentDecoder(IMFMediaSession* session, uint64_t factory_serial) {
  ComPtr<IMFTopology> topology;
  TOPOID topology_id = 0;
  WORD count = 0;
  if (!session || factory_serial == 0
      || FAILED(session->GetFullTopology(MFSESSION_GETFULLTOPOLOGY_CURRENT, 0, &topology))
      || FAILED(topology->GetTopologyID(&topology_id)) || FAILED(topology->GetNodeCount(&count))) return std::nullopt;
  std::optional<DecoderGraph> chosen;
  for (WORD index = 0; index < count; ++index) {
    ComPtr<IMFTopologyNode> node;
    MF_TOPOLOGY_TYPE kind = {};
    if (FAILED(topology->GetNode(index, &node)) || FAILED(node->GetNodeType(&kind))) return std::nullopt;
    UINT32 decryptor = 0, decoder = 0;
    if (SUCCEEDED(node->GetUINT32(MF_TOPONODE_DECRYPTOR, &decryptor)) && decryptor) return std::nullopt;
    if (kind != MF_TOPOLOGY_TRANSFORM_NODE || FAILED(node->GetUINT32(MF_TOPONODE_DECODER, &decoder)) || !decoder) continue;
    ComPtr<IUnknown> object;
    ComPtr<IMFTransform> transform;
    ComPtr<IMFMediaType> media_type;
    GUID major = {};
    if (FAILED(node->GetObject(&object)) || FAILED(object.As(&transform))) return std::nullopt;
    DWORD inputs = 0, outputs = 0, input_stream = 0, output_stream = 0;
    if (FAILED(transform->GetStreamCount(&inputs, &outputs)) || inputs != 1 || outputs != 1) return std::nullopt;
    const auto ids = transform->GetStreamIDs(1, &input_stream, 1, &output_stream);
    if (FAILED(ids) && ids != E_NOTIMPL) return std::nullopt;
    if (ids == E_NOTIMPL) output_stream = 0;
    if (FAILED(transform->GetOutputCurrentType(output_stream, &media_type))
        || FAILED(media_type->GetGUID(MF_MT_MAJOR_TYPE, &major))) return std::nullopt;
    if (major != MFMediaType_Video) continue;

    DWORD output_count = 0, next_input = 0, sink_stream = 0;
    ComPtr<IMFTopologyNode> downstream;
    ComPtr<IUnknown> downstream_object;
    ComPtr<IMFStreamSink> sink;
    TOPOID decoder_node = 0, sink_node = 0;
    if (chosen || FAILED(node->GetOutputCount(&output_count)) || output_count != 1
        || FAILED(node->GetOutput(0, &downstream, &next_input))
        || FAILED(downstream->GetNodeType(&kind)) || kind != MF_TOPOLOGY_OUTPUT_NODE
        || FAILED(node->GetTopoNodeID(&decoder_node)) || FAILED(downstream->GetTopoNodeID(&sink_node))
        || FAILED(downstream->GetObject(&downstream_object)) || FAILED(downstream_object.As(&sink))
        || FAILED(sink->GetIdentifier(&sink_stream))) return std::nullopt;
    chosen = DecoderGraph{
        .binding = {.session = reinterpret_cast<uintptr_t>(session),
                    .session_serial = factory_serial,
                    .topology_id = topology_id,
                    .decoder_node = decoder_node,
                    .transform = reinterpret_cast<uintptr_t>(transform.Get()),
                    .output_stream = output_stream,
                    .sink_node = sink_node,
                    .sink = reinterpret_cast<uintptr_t>(sink.Get()),
                    .sink_stream = sink_stream},
        .decoder = std::move(transform),
        .sink = std::move(sink)};
  }
  return chosen;
}

// Scope only the existing call on the application thread. A nested call
// leaves both observations unusable rather than borrowing an outer result.
template <typename Observation>
class NativeCallScope {
 public:
  explicit NativeCallScope(Observation* next) : parent_(current_) {
    if (parent_ && next) {
      parent_->ambiguous = true;
      next->ambiguous = true;
      current_ = nullptr;
    } else {
      current_ = next;
    }
  }
  ~NativeCallScope() { current_ = parent_; }
  NativeCallScope(const NativeCallScope&) = delete;
  NativeCallScope& operator=(const NativeCallScope&) = delete;

  static Observation* Current() { return current_; }

 private:
  inline static thread_local Observation* current_ = nullptr;
  Observation* const parent_;
};

struct SessionObservation {
  ComPtr<IMFMediaSession> session;
  uint64_t serial = 0;
  uint64_t graph_revision = 0;
  bool ambiguous = false;

  void Observe(IMFMediaSession* candidate, uint64_t factory_serial, uint64_t revision) {
    if (candidate == nullptr || factory_serial == 0
        || (session && (session.Get() != candidate || serial != factory_serial || graph_revision != revision))) {
      ambiguous = true;
      return;
    }
    if (!session) {
      session = candidate;
      serial = factory_serial;
      graph_revision = revision;
    }
  }
};

using SessionScope = NativeCallScope<SessionObservation>;
using TransferScope = NativeCallScope<TransferObservation>;

}  // namespace renodx::addons::dlss5::temporal_media::mf::source_authority
