/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include <temporal/media_mf.hpp>
#include <temporal/media_mf_source.hpp>

namespace media = renodx::addons::dlss5::temporal_media;
namespace guides = renodx::addons::dlss5::temporal_guides;
using Microsoft::WRL::ComPtr;

class Callback final : public IMFSourceReaderCallback {
 private:
  std::atomic_ulong references_{1};
  std::mutex mutex_;
  std::condition_variable changed_;
  ComPtr<IMFSample> sample_;
  HRESULT result_ = E_PENDING;
  unsigned flushes_ = 0;

 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (out == nullptr) return E_POINTER;
    *out = nullptr;
    if (iid != __uuidof(IUnknown) && iid != __uuidof(IMFSourceReaderCallback)) return E_NOINTERFACE;
    *out = static_cast<IMFSourceReaderCallback*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto count = --references_;
    if (count == 0) delete this;
    return count;
  }
  HRESULT STDMETHODCALLTYPE OnReadSample(HRESULT status, DWORD, DWORD, LONGLONG, IMFSample* sample) override {
    std::lock_guard lock(mutex_);
    result_ = status;
    sample_ = sample;
    changed_.notify_one();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnFlush(DWORD) override {
    std::lock_guard lock(mutex_);
    ++flushes_;
    changed_.notify_one();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
  bool WaitFlush() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(10), [&] { return flushes_ != 0; });
  }
  ComPtr<IMFSample> Wait() {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, std::chrono::seconds(10), [&] { return result_ != E_PENDING; });
    auto sample = sample_;
    sample_.Reset();
    result_ = E_PENDING;
    return sample;
  }
};

namespace {
void* chained_copy = nullptr;
unsigned chained_copies = 0;
void STDMETHODCALLTYPE ObserveChainedCopy(ID3D11DeviceContext* context,
                                          ID3D11Resource* destination, ID3D11Resource* source) {
  using Function = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
  reinterpret_cast<Function>(chained_copy)(context, destination, source);
  ++chained_copies;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  unsigned checks = 0, failures = 0;
  const auto check = [&](bool result, std::string_view message) {
    ++checks;
    if (!result) {
      ++failures;
      std::cerr << "FAIL media: " << message << '\n';
    }
  };
  const auto hr_check = [&](HRESULT hr, std::string_view message) {
    check(SUCCEEDED(hr), message);
    if (FAILED(hr)) std::cerr << "HRESULT=0x" << std::hex << static_cast<unsigned>(hr) << std::dec << '\n';
    return SUCCEEDED(hr);
  };
  namespace authority = media::mf::source_authority;
  const authority::DecoderBinding active_decoder{
      .session = 1, .session_serial = 2, .topology_id = 3, .decoder_node = 4,
      .transform = 5, .sink_node = 6, .sink = 7};
  const authority::SourceInterpretation decoded_type{
      .dxgi_format = DXGI_FORMAT_NV12, .storage_width = 128, .storage_height = 96,
      .coded_width = 128, .coded_height = 96, .primaries = MFVideoPrimaries_BT709,
      .matrix = MFVideoTransferMatrix_BT709, .transfer = MFVideoTransFunc_709, .range = MFNominalRange_16_235};
  const authority::Sample decoded_frame{.identity = 20,
      .surface = {.texture = 21, .device = 22, .subresource = 2}, .pts_100ns = 2'400'000};
  const authority::Sample transferred_frame{.identity = 30,
      .surface = {.texture = 31, .device = 22, .subresource = 0}, .pts_100ns = 2'400'000};
  authority::Authority early;
  early.Bind(active_decoder);
  const authority::DecoderCall before_seek{
      .engine_lifetime = 17, .source_epoch = early.Epoch(), .binding = active_decoder};
  const auto pending_decoder_frame = early.Retain(before_seek, decoded_frame, decoded_type);
  check(pending_decoder_frame.has_value(), "decode produces a candidate, not a window-bound sample");
  authority::TransferObservation transfer{
      .engine_lifetime = 17, .source_epoch = early.Epoch(), .tick_revision = 4};
  transfer.ObserveInput(45, decoded_frame, decoded_type);
  transfer.ObserveOutput(45, transferred_frame);
  transfer.video_conversion = authority::VideoConversionObservation{
      .input = decoded_frame.surface, .output = transferred_frame.surface,
      .format = {.processor = 46, .input_space = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
                 .output_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709}};
  auto other_picture = transferred_frame.surface;
  ++other_picture.subresource;
  check(!early.Confirm(17, 4, decoded_frame.pts_100ns, other_picture, transfer)
            && !early.Confirm(18, 4, decoded_frame.pts_100ns, transferred_frame.surface, transfer)
            && !early.Confirm(17, 5, decoded_frame.pts_100ns, transferred_frame.surface, transfer),
        "same timestamp cannot claim a different subresource, owner or active transfer");
  const auto owned_frame = early.Confirm(17, 4, decoded_frame.pts_100ns, transferred_frame.surface, transfer);
  check(owned_frame && pending_decoder_frame && owned_frame->token == *pending_decoder_frame
            && owned_frame->interpretation == decoded_type && owned_frame->conversion == transfer.video_conversion->format
            && !early.Confirm(17, 4, decoded_frame.pts_100ns, transferred_frame.surface, transfer),
        "one verified decoder/transfer pair supplies its exact on-time analysis identity once");
  auto recolored_frame = decoded_frame;
  ++recolored_frame.identity;
  auto changed_input_type = decoded_type;
  changed_input_type.transfer = MFVideoTransFunc_2084;
  auto changed_transfer = transfer;
  changed_transfer.input = recolored_frame;
  changed_transfer.input_interpretation = changed_input_type;
  check(early.Retain(before_seek, recolored_frame, decoded_type)
            && !early.Confirm(17, 4, recolored_frame.pts_100ns, transferred_frame.surface, changed_transfer),
        "same sample cannot prepare a different actual color interpretation");
  auto unrelated_blt = transfer;
  unrelated_blt.video_conversion->input.subresource++;
  auto next_decoded = decoded_frame;
  next_decoded.identity += 2;
  unrelated_blt.input = next_decoded;
  const auto other_version = early.Retain(before_seek, next_decoded, decoded_type);
  const auto normal_path = early.Confirm(17, 4, next_decoded.pts_100ns, transferred_frame.surface, unrelated_blt);
  check(other_version && normal_path && !normal_path->conversion,
        "same-PTS Blt of a different native subresource cannot attest the early conversion");
  early.Invalidate();
  check(!early.Retain(before_seek, decoded_frame, decoded_type)
            && !early.Confirm(17, 4, decoded_frame.pts_100ns, transferred_frame.surface, transfer),
        "seek invalidates both the pending decoder generation and old transfer");
  auto after_seek = before_seek;
  after_seek.source_epoch = early.Epoch();
  const auto reused_pts = early.Retain(after_seek, decoded_frame, decoded_type);
  transfer.source_epoch = early.Epoch();
  const auto new_slot = early.Confirm(17, 4, decoded_frame.pts_100ns, transferred_frame.surface, transfer);
  check(reused_pts && new_slot && owned_frame && new_slot->token != owned_frame->token,
        "equal PTS after seek retains a new source identity");

  if (hr_check(MFStartup(MF_VERSION, MFSTARTUP_LITE), "MF media interpretation startup")) {
    {
      ComPtr<IMFMediaType> type;
      ComPtr<IMFSample> sample;
      if (hr_check(MFCreateMediaType(&type), "create actual MF media type")
          && hr_check(MFCreateSample(&sample), "create actual MF sample")
          && hr_check(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), "set native media format")
          && hr_check(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive), "set mixed scan mode")
          && hr_check(MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, 128, 96), "set media extent")
          && hr_check(MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1), "set square pixel aspect")) {
        const D3D11_TEXTURE2D_DESC storage{
            .Width = 128, .Height = 96, .MipLevels = 1, .ArraySize = 1,
            .Format = DXGI_FORMAT_NV12, .SampleDesc = {1, 0}};
        const auto read = [&] { return authority::ReadInterpretation(type.Get(), sample.Get(), storage, 0); };
        auto interpretation = read();
        check(interpretation && !interpretation->progressive && !interpretation->chroma_siting,
              "mixed type without a per-sample scan flag and absent chroma remain unknown");
        sample->SetUINT32(MFSampleExtension_Interlaced, FALSE);
        interpretation = read();
        check(interpretation && interpretation->progressive
                  && interpretation->pixel_aspect == authority::PixelAspect{1, 1},
              "mixed MF type can carry a definite progressive full sample");
        sample->SetUINT32(MFSampleExtension_Interlaced, TRUE);
        interpretation = read();
        check(interpretation && !interpretation->progressive,
              "an actual interlaced sample cannot be interpreted as progressive");
        sample->SetUINT32(MFSampleExtension_Interlaced, FALSE);
        sample->SetUINT32(MFSampleExtension_SingleField, TRUE);
        interpretation = read();
        check(interpretation && !interpretation->progressive, "a single field is not a progressive frame");
        sample->DeleteItem(MFSampleExtension_SingleField);
        type->SetUINT32(MF_MT_VIDEO_CHROMA_SITING, MFVideoChromaSubsampling_MPEG1);
        MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 4, 3);
        interpretation = read();
        check(interpretation && interpretation->progressive
                  && interpretation->chroma_siting == MFVideoChromaSubsampling_MPEG1
                  && interpretation->pixel_aspect == authority::PixelAspect{4, 3},
              "known centered chroma and non-square pixels retain their interpretation");
      }
    }
    MFShutdown();
  }

  guides::Frame application{
      .output = {.swapchain = 7, .device = 5, .generation = 1},
      .source = {.kind = guides::frame_policy::SourceKind::APPLICATION, .source = 7, .generation = 1, .sequence = 1},
      .time = {.ticks = 0},
      .region = {.width = 128, .height = 96}};
  media::Registry registry;
  const auto source = registry.Open(41, 0);
  const auto unrelated = registry.Open(42, 0);
  guides::Sequence sequence;
  const auto observe = [&](uint64_t id, media::Resource resource, int64_t pts, bool cut,
                           std::optional<uint64_t> decode_timestamp = std::nullopt) {
    registry.Decoded(id, resource, {.time = {.ticks = pts, .numerator = 1, .denominator = 1000},
                                    .decode_timestamp_100ns = decode_timestamp,
                                    .aperture = application.region, .discontinuity = cut, .public_pts = true});
    registry.Transfer(resource, {.handle = 99}, application.region, true);
    return registry.Resolve({.handle = 99}, application);
  };
  const auto first = observe(source, {.handle = 10}, 0, false);
  check(first.associated && first.frame.time.kind == guides::ClockKind::MEDIA_PTS && first.frame.time.ticks == 0,
        "zero public PTS remains a valid media timestamp");
  check(sequence.Observe(first.frame) == guides::Observation::NEW_FRAME && !sequence.pair.continuous,
        "media first frame has no cross-source history");
  auto repeated = registry.Resolve({.handle = 99}, application);
  check(repeated.repeated && sequence.Observe(repeated.frame) == guides::Observation::REPEATED,
        "repeated output does not advance content or estimator history");
  media::PresentationTiming relative_clock;
  const auto first_moment = relative_clock.Map(first, 500'000, 10'000'000);
  const auto reissued = observe(source, {.handle = 11}, 0, false);
  check(reissued.associated && reissued.metadata.sample != first.metadata.sample && reissued.repeated
            && reissued.frame.source.sequence == first.frame.source.sequence
            && reissued.frame.source.generation == first.frame.source.generation
            && sequence.Observe(reissued.frame) == guides::Observation::REPEATED
            && sequence.accepted == 1,
        "same decoder timeline slot reissued on a new surface does not advance content or reset history");
  check(relative_clock.Map(reissued, 950'000, 10'000'000).base_due_qpc == first_moment.base_due_qpc
            && first_moment.base_due_qpc == 500'000,
        "a delayed repeat keeps the original relative presentation deadline");
  const auto second = observe(source, {.handle = 10}, 40, false);
  check(relative_clock.Map(second, 1'050'000, 10'000'000).base_due_qpc == 900'000,
        "next true PTS uses the original clock anchor after the duplicate");
  check(sequence.Observe(second.frame) == guides::Observation::NEW_FRAME && sequence.pair.continuous,
        "A0 to B40 advances exactly once");
  registry.Reset(41);
  check(!registry.Resolve({.handle = 99}, application).associated, "seek invalidates old surfaces and destination lineage");
  const auto third = observe(source, {.handle = 10}, 0, false);
  check(sequence.Observe(third.frame) == guides::Observation::NEW_FRAME && !sequence.pair.continuous,
        "seek C0 cannot interpolate with old B40");
  const auto fourth = observe(source, {.handle = 10}, 40, false);
  check(sequence.Observe(fourth.frame) == guides::Observation::NEW_FRAME && sequence.pair.continuous
            && sequence.accepted == 4,
        "C0 to D40 resumes the same estimator");
  auto other_window = application;
  other_window.output.swapchain = 8;
  const auto other_window_first = registry.Resolve({.handle = 99}, other_window);
  check(other_window_first.associated && other_window_first.frame.source.sequence == 1,
        "same decoder in another output has an independent presentation timeline");
  check(registry.Resolve({.handle = 99}, application).frame.source.sequence == fourth.frame.source.sequence,
        "another output never advances the first output content counter");
  const auto other = observe(unrelated, {.handle = 20}, 40, false);
  check(other.frame.source.source != fourth.frame.source.source, "equal PTS from another decoder never aliases source identity");
  const auto parallel_stream = observe(registry.Open(41, 1), {.handle = 21}, 40, false);
  check(!parallel_stream.repeated && parallel_stream.frame.source.source != fourth.frame.source.source,
        "equal PTS from another stream of the same decoder keeps independent identity");
  const auto coded = observe(unrelated, {.handle = 22}, 80, false, 1'000'000);
  const auto without_decode_stamp = observe(unrelated, {.handle = 23}, 80, false);
  const auto coded_reissue = observe(unrelated, {.handle = 24}, 80, false, 1'000'000);
  const auto distinct_coded = observe(unrelated, {.handle = 25}, 80, false, 1'400'000);
  guides::Sequence equal_time;
  const auto before_same_time = equal_time.Observe(coded.frame);
  const auto at_same_time = equal_time.Observe(distinct_coded.frame);
  check(without_decode_stamp.repeated && coded_reissue.repeated && !distinct_coded.repeated
            && before_same_time == guides::Observation::NEW_FRAME && at_same_time == guides::Observation::NEW_FRAME
            && distinct_coded.frame.source.sequence == coded.frame.source.sequence + 1
            && !distinct_coded.frame.discontinuity && !equal_time.pair.continuous,
        "known distinct coded pictures at one PTS keep both bases without a zero-duration interpolation or a marked cut");
  const auto marked_cut = observe(unrelated, {.handle = 26}, 80, true, 1'400'000);
  check(!marked_cut.repeated && marked_cut.frame.discontinuity
            && marked_cut.frame.source.generation != distinct_coded.frame.source.generation,
        "explicit source discontinuity restarts even when PTS and DTS both match");
  check(!registry.Transfer({.handle = 20}, {.handle = 99}, application.region, false)
            && !registry.Resolve({.handle = 99}, application).associated,
        "video sampled as an icon or unproven compositor is not the scene body");
  registry.Reset(41);
  for (int frame = 3; frame >= 1; --frame) {
    registry.Decoded(source, {.handle = static_cast<uintptr_t>(30 + frame)},
                     {.time = {.ticks = frame * 40, .numerator = 1, .denominator = 1000},
                      .aperture = application.region,
                      .public_pts = true});
  }
  sequence.Reset();
  for (int frame = 1; frame <= 3; ++frame) {
    registry.Transfer({.handle = static_cast<uintptr_t>(30 + frame)}, {.handle = 99}, application.region, true);
    const auto shown = registry.Resolve({.handle = 99}, application);
    check(shown.frame.time.ticks == frame * 40
              && sequence.Observe(shown.frame) == guides::Observation::NEW_FRAME
              && (frame == 1 || sequence.pair.continuous),
          "B-frame decode arrival is independent of actual presentation order");
  }
  const auto observed = registry.Open(43, 0);
  registry.Decoded(observed, {.handle = 40}, {.aperture = application.region});
  check(!registry.Resolve({.handle = 40}, application).associated,
        "identified video without PTS waits for body evidence, not a fake clock");
  media::BodyEvidence body{.valid_mask = 0xFFFFFFFFFFFFFF00ull, .observed_ns = 1000};
  body.luminance.fill(.25f);
  check(!registry.ObserveBody({.handle = 123456}, body), "static application pixels cannot create a video source");
  check(registry.ObserveBody({.handle = 40}, body), "body evidence attaches only to an identified source texture");
  const auto observed_first = registry.Resolve({.handle = 40}, application);
  check(observed_first.associated && observed_first.frame.time.kind == guides::ClockKind::OBSERVED,
        "inferred cadence remains explicitly observed, never media PTS");
  registry.Decoded(observed, {.handle = 40}, {.aperture = application.region});
  body.luminance[0] = .9f;
  body.luminance[1] = .8f;
  body.observed_ns = 2000;
  registry.ObserveBody({.handle = 40}, body);
  check(registry.Resolve({.handle = 40}, application).repeated,
        "independent subtitle/black-bar changes do not create body motion");
  registry.Decoded(observed, {.handle = 40}, {.aperture = application.region});
  const auto observed_tag = registry.Inspect({.handle = 40});
  auto old_readback = body;
  old_readback.sample = observed_tag->metadata.sample - 1;
  check(!registry.ObserveBody({.handle = 40}, old_readback), "delayed readback cannot attach to a replaced body sample");
  body.sample = observed_tag->metadata.sample;
  body.luminance[12] = .5f;
  body.luminance[19] = .6f;
  body.observed_ns = 3000;
  registry.ObserveBody({.handle = 40}, body);
  check(!registry.Resolve({.handle = 40}, application).repeated,
        "real multi-block body motion resumes exactly once");
  check(registry.Resolve({.handle = 40}, application).repeated, "one texture observation cannot advance twice");

  const auto confirmed = registry.Open(44, 0);
  const media::Resource render_body{.handle = 50}, display_body{.handle = 51};
  const auto render = [&](uint64_t token, int64_t observed_ns) {
    registry.Decoded(confirmed, render_body,
                     {.time = {.ticks = observed_ns}, .aperture = application.region, .confirmed_body_token = token});
    registry.Transfer(render_body, display_body, application.region, true);
    return registry.Resolve(display_body, application);
  };
  const auto qualified_first = render(11, 1'000'000'000);
  const auto qualified_repeat = render(11, 1'016'000'000);
  const auto qualified_next = render(12, 1'033'000'000);
  check(qualified_first.associated && !qualified_first.metadata.public_pts && !qualified_first.clock
            && qualified_first.frame.time.kind == guides::ClockKind::OBSERVED,
        "a proven decoder-to-render body uses the observed time without claiming a clock");
  check(qualified_repeat.repeated && qualified_repeat.frame.time.ticks == qualified_first.frame.time.ticks
            && qualified_next.frame.source.sequence == qualified_first.frame.source.sequence + 1,
        "the same submitted decoder body keeps one identity and the next confirmed body advances");
  check(render(11, 1'050'000'000).repeated, "a delayed older decoded body never advances relative history");
  registry.Reset(44);
  const auto qualified_seek = render(13, 1'066'000'000);
  check(qualified_seek.associated && !qualified_seek.repeated && qualified_seek.frame.discontinuity
            && qualified_seek.frame.source.generation != qualified_next.frame.source.generation,
        "a source seek opens an independent observed-body generation");
  registry.Close(44);
  check(!registry.Resolve(display_body, application).associated, "closing a decoder drops its confirmed render targets");

  media::Registry image_registry;
  check(!image_registry.HasBindings(), "empty/waiting source has no copy observer work");
  const auto image_source = image_registry.Open(51, 0);
  const std::array image_slices{media::Resource{.handle = 45}, media::Resource{.handle = 45, .subresource = 1}};
  image_registry.Decoded(image_source, image_slices, {.aperture = application.region});
  check(image_registry.HasBindings(), "published decoder image enables copy observer");
  image_registry.Retire(image_slices[0]);
  check(image_registry.HasBindings() && image_registry.Inspect(image_slices[1]),
        "retiring one slice leaves the other actual video binding");
  image_registry.RetireImage(45);
  check(!image_registry.HasBindings() && !image_registry.Inspect(image_slices[1]),
        "whole image retirement drops all subresource lineage and returns to no copy work");

  if (argc == 2 && std::wstring_view(argv[1]) == L"--cpu") {
    std::cout << "CPU temporal_media checks=" << checks << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
  }
  if (argc < 2 || std::filesystem::path(argv[1]).root_name() != L"D:") {
    std::cerr << "Native MF test requires a D: output MP4 path\n";
    return 2;
  }
  if (!hr_check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM startup")
      || !hr_check(MFStartup(MF_VERSION), "MF startup")) return 2;
  const auto input_path = (argc >= 3 ? argv[2] : argv[1]);
  const auto native = [&] {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL feature = {};
    if (!hr_check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                    D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                    nullptr, 0, D3D11_SDK_VERSION, &device, &feature, &context),
                  "native D3D11 hardware video device")) return;
    ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(device.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
    ComPtr<IMFDXGIDeviceManager> manager;
    UINT reset_token = 0;
    if (!hr_check(MFCreateDXGIDeviceManager(&reset_token, &manager), "MF DXGI device manager")
        || !hr_check(manager->ResetDevice(device.Get(), reset_token), "bind real GPU to MF")) return;
    ComPtr<IMFSinkWriter> writer;
    if (!hr_check(MFCreateSinkWriterFromURL(argv[1], nullptr, nullptr, &writer), "real H264 MP4 sink writer")) return;
    ComPtr<IMFMediaType> encoded;
    MFCreateMediaType(&encoded);
    encoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    encoded->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    encoded->SetUINT32(MF_MT_AVG_BITRATE, 1'000'000);
    encoded->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(encoded.Get(), MF_MT_FRAME_SIZE, 128, 96);
    MFSetAttributeRatio(encoded.Get(), MF_MT_FRAME_RATE, 25, 1);
    MFSetAttributeRatio(encoded.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    DWORD stream = 0;
    if (!hr_check(writer->AddStream(encoded.Get(), &stream), "H264 stream")) return;
    ComPtr<IMFMediaType> input;
    MFCreateMediaType(&input);
    encoded->CopyAllItems(input.Get());
    input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (!hr_check(writer->SetInputMediaType(stream, input.Get(), nullptr), "RGB32 encode input")
        || !hr_check(writer->BeginWriting(), "begin native MF encoding")) return;
    for (unsigned frame = 0; frame < 10; ++frame) {
      ComPtr<IMFSample> sample;
      ComPtr<IMFMediaBuffer> buffer;
      MFCreateSample(&sample);
      MFCreateMemoryBuffer(128 * 96 * 4, &buffer);
      BYTE* pixels = nullptr;
      buffer->Lock(&pixels, nullptr, nullptr);
      for (unsigned y = 0; y < 96; ++y) {
        for (unsigned x = 0; x < 128; ++x) {
          const auto at = (y * 128 + x) * 4;
          const BYTE value = (x >= frame * 8 && x < frame * 8 + 24 && y >= 24 && y < 72 ? 230 : 35);
          pixels[at] = value;
          pixels[at + 1] = value;
          pixels[at + 2] = value;
          pixels[at + 3] = 255;
        }
      }
      buffer->Unlock();
      buffer->SetCurrentLength(128 * 96 * 4);
      sample->AddBuffer(buffer.Get());
      sample->SetSampleTime(frame * 400'000ll);
      sample->SetSampleDuration(400'000);
      if (!hr_check(writer->WriteSample(stream, sample.Get()), "write timed real source sample")) return;
    }
    if (!hr_check(writer->Finalize(), "finalize MP4")) return;
    writer.Reset();
    static std::atomic_bool body_sampling_needed{false};
    check(media::mf::Install([]() noexcept { return body_sampling_needed.load(std::memory_order_relaxed); }),
          "install production MF source hooks");
    if (!media::mf::GetStatus().installed) return;
    check(media::mf::ObserveDevice(device.Get()), "observe actual public video-context conversion");
    ComPtr<IMFAttributes> attributes;
    MFCreateAttributes(&attributes, 4);
    attributes->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.Get());
    attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    ComPtr<IMFSourceReader> reader;
    if (!hr_check(MFCreateSourceReaderFromURL(input_path, attributes.Get(), &reader), "real SourceReader passes through production factory hook")) return;
    ComPtr<IMFMediaType> decoded;
    MFCreateMediaType(&decoded);
    decoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    decoded->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (!hr_check(reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, decoded.Get()), "real DXGI NV12 decode type")) return;
    D3D11_TEXTURE2D_DESC destination_desc{.Width = 128, .Height = 96, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_NV12, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT};
    ComPtr<ID3D11Texture2D> destination;
    if (!hr_check(device->CreateTexture2D(&destination_desc, nullptr, &destination), "native output scene texture")) return;
    auto staging_desc = destination_desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (!hr_check(device->CreateTexture2D(&staging_desc, nullptr, &staging), "native output readback")) return;
    ComPtr<ID3D11VideoDevice> video_device;
    ComPtr<ID3D11VideoContext> video_context;
    device.As(&video_device);
    context.As(&video_context);
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
                                               .InputFrameRate = {25, 1},
                                               .InputWidth = 128,
                                               .InputHeight = 96,
                                               .OutputFrameRate = {25, 1},
                                               .OutputWidth = 128,
                                               .OutputHeight = 96,
                                               .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
    if (!hr_check(video_device->CreateVideoProcessorEnumerator(&content, &enumerator), "actual video processor enumerator")
        || !hr_check(video_device->CreateVideoProcessor(enumerator.Get(), 0, &processor), "actual video processor")) return;
    auto rgba_desc = destination_desc;
    rgba_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rgba_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> rgba;
    ComPtr<ID3D11VideoProcessorOutputView> video_output;
    if (!hr_check(device->CreateTexture2D(&rgba_desc, nullptr, &rgba), "RGB scene output surface")) return;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_view{.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
    output_view.Texture2D.MipSlice = 0;
    if (!hr_check(video_device->CreateVideoProcessorOutputView(rgba.Get(), enumerator.Get(), &output_view, &video_output),
                  "actual video output view")) return;
    ComPtr<ID3D11Texture2D> rgba_copy, unrelated_color;
    if (!hr_check(device->CreateTexture2D(&rgba_desc, nullptr, &rgba_copy), "RGB scene copy")
        || !hr_check(device->CreateTexture2D(&rgba_desc, nullptr, &unrelated_color), "unrelated RGB scene overwrite")) return;
    const media::Resource copied_rgb{.handle = reinterpret_cast<uintptr_t>(rgba_copy.Get())};
    const RECT full{0, 0, 128, 96};
    video_context->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &full);
    video_context->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &full);
    video_context->VideoProcessorSetOutputTargetRect(processor.Get(), TRUE, &full);
    auto rgba_staging_desc = rgba_desc;
    rgba_staging_desc.BindFlags = 0;
    rgba_staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    rgba_staging_desc.Usage = D3D11_USAGE_STAGING;
    ComPtr<ID3D11Texture2D> rgba_staging;
    if (!hr_check(device->CreateTexture2D(&rgba_staging_desc, nullptr, &rgba_staging), "RGB conversion readback")) return;
    guides::Sequence native_sequence;
    std::vector<int64_t> decoded_pts;
    std::vector<uint64_t> hashes;
    std::vector<uint64_t> rgba_hashes;
    for (unsigned frame = 0; frame < 6; ++frame) {
      DWORD actual = 0, flags = 0;
      LONGLONG pts = -1;
      ComPtr<IMFSample> sample;
      if (!hr_check(reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &actual, &flags, &pts, &sample), "read real decoded sample") || !sample) return;
      decoded_pts.push_back(pts);
      ComPtr<IMFMediaBuffer> buffer;
      ComPtr<IMFDXGIBuffer> dxgi;
      ComPtr<ID3D11Texture2D> texture;
      sample->GetBufferByIndex(0, &buffer);
      if (!hr_check(buffer.As(&dxgi), "real decoder produced IMFDXGIBuffer")
          || !hr_check(dxgi->GetResource(IID_PPV_ARGS(&texture)), "decoded sample has native GPU resource")) return;
      UINT subresource = 0;
      dxgi->GetSubresourceIndex(&subresource);
      D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC video_input_desc{.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D};
      video_input_desc.Texture2D.ArraySlice = subresource;
      ComPtr<ID3D11VideoProcessorInputView> video_input;
      if (!hr_check(video_device->CreateVideoProcessorInputView(texture.Get(), enumerator.Get(), &video_input_desc, &video_input),
                    "decoded surface native video input view")) return;
      const D3D11_VIDEO_PROCESSOR_STREAM video_stream{.Enable = TRUE, .pInputSurface = video_input.Get()};
      if (!hr_check(video_context->VideoProcessorBlt(processor.Get(), video_output.Get(), frame, 1, &video_stream),
                    "actual NV12 to RGB video processor dispatch")) return;
      const auto converted = media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(rgba.Get())}, application);
      check(converted.associated && converted.frame.time.ticks == pts,
            "production video processor hook preserves native sample PTS on RGB scene color");
      context->CopyResource(rgba_copy.Get(), rgba.Get());
      const auto rgb_shown = media::registry.Resolve(copied_rgb, application);
      check(rgb_shown.associated && rgb_shown.frame.time.ticks == pts && rgb_shown.metadata.public_pts,
            "production full RGB CopyResource propagates confirmed video lineage");
      context->CopySubresourceRegion(destination.Get(), 0, 0, 0, 0, texture.Get(), subresource, nullptr);
      auto shown = media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(destination.Get())}, application);
      if (!shown.associated || shown.frame.time.ticks != pts || shown.metadata.duration_100ns != 400'000) {
        D3D11_TEXTURE2D_DESC src_desc = {};
        texture->GetDesc(&src_desc);
        const auto source_binding = media::registry.Inspect({.handle = reinterpret_cast<uintptr_t>(texture.Get()), .subresource = subresource});
        std::cerr << "copy sample frame=" << frame << ", pts=" << pts << ", view=" << subresource
                  << ", source_public_pts=" << (source_binding && source_binding->metadata.public_pts)
                  << ", source_binding_pts=" << (source_binding ? source_binding->metadata.time.ticks : -1)
                  << ", destination_tag=" << media::registry.Inspect({.handle = reinterpret_cast<uintptr_t>(destination.Get())}).has_value()
                  << ", shown=" << shown.associated
                  << ", shown_pts=" << shown.frame.time.ticks
                  << ", shown_duration=" << shown.metadata.duration_100ns.value_or(-1)
                  << ", src_format=" << src_desc.Format << ", src_extent=" << src_desc.Width << "x" << src_desc.Height << '\n';
      }
      check(shown.associated && shown.metadata.public_pts && shown.frame.time.ticks == pts
                && pts == decoded_pts.front() + static_cast<int64_t>(frame) * 400'000
                && shown.metadata.duration_100ns == 400'000,
            "actual decoder sample PTS follows submitted GPU copy to output scene");
      check(native_sequence.Observe(shown.frame) == guides::Observation::NEW_FRAME
                && (frame == 0 || native_sequence.pair.continuous),
            "native source timeline advances in displayed presentation order");
      context->CopyResource(staging.Get(), destination.Get());
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (!hr_check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "GPU copy completed and read back")) return;
      uint64_t hash = 1469598103934665603ull;
      for (unsigned y = 0; y < 96; ++y)
        for (unsigned x = 0; x < 128; ++x) {
          hash = (hash ^ *(static_cast<BYTE*>(mapped.pData) + y * mapped.RowPitch + x)) * 1099511628211ull;
        }
      context->Unmap(staging.Get(), 0);
      hashes.push_back(hash);
      context->CopyResource(rgba_staging.Get(), rgba.Get());
      if (!hr_check(context->Map(rgba_staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "RGB video conversion completed on GPU")) return;
      uint64_t rgba_hash = 1469598103934665603ull;
      for (unsigned y = 0; y < 96; ++y)
        for (unsigned x = 0; x < 128 * 4; ++x) {
          rgba_hash = (rgba_hash ^ *(static_cast<BYTE*>(mapped.pData) + y * mapped.RowPitch + x)) * 1099511628211ull;
        }
      context->Unmap(rgba_staging.Get(), 0);
      rgba_hashes.push_back(rgba_hash);
      check(media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(destination.Get())}, application).repeated,
            "repeated native output leaves source history unchanged");
    }
    std::cout << "displayed_pts_100ns=";
    for (size_t i = 0; i < decoded_pts.size(); ++i) {
      std::cout << (i == 0 ? "" : ",") << decoded_pts[i];
    }
    std::cout << '\n';
    if (argc == 2) check(decoded_pts.front() == 0, "zero start PTS from the built-in nonreordered input");
    check(std::adjacent_find(hashes.begin(), hashes.end()) == hashes.end(), "native decoded/copy outputs contain six distinct moving images");
    check(std::adjacent_find(rgba_hashes.begin(), rgba_hashes.end()) == rgba_hashes.end(), "video-processor RGB outputs are six distinct actual images");
    // Exercise the same chain-safe Detours attachment as the existing Bridge.
    renodx::addons::dlss5::detour_guard::Record chain_record;
    chained_copy = (*reinterpret_cast<void***>(context.Get()))[47];
    const renodx::addons::dlss5::detour_guard::Hook chain_hook{.name = "Copy coexistence test", .real = &chained_copy, .detour = reinterpret_cast<void*>(&ObserveChainedCopy), .record = &chain_record};
    size_t chain_failures = 0;
    const bool chained = renodx::addons::dlss5::detour_guard::AttachAll(std::span(&chain_hook, 1), &chain_failures) == 1;
    check(chained && chain_failures == 0, "second real CopyResource observer attaches without replacing existing observer");
    context->CopyResource(rgba_copy.Get(), unrelated_color.Get());
    check(!media::registry.Inspect(copied_rgb) && chained_copies == 1,
          "unrelated full overwrite retires video lineage while chained observer also receives it");
    const D3D11_BOX partial{0, 0, 0, 64, 48, 1};
    context->CopySubresourceRegion(rgba_copy.Get(), 0, 0, 0, 0, rgba.Get(), 0, &partial);
    check(!media::registry.Inspect(copied_rgb), "partial color copy does not claim the whole displayed body");
    renodx::addons::dlss5::detour_guard::Detach(chain_hook);
    context->CopyResource(rgba_copy.Get(), rgba.Get());
    check(media::registry.Inspect(copied_rgb).has_value(), "media observer still works after other observer detaches");
    ComPtr<ID3D11DeviceContext1> context1;
    if (!hr_check(context.As(&context1), "native Context1 for published media writes")) return;
    D3D11_FEATURE_DATA_D3D11_OPTIONS write_support{};
    if (!hr_check(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &write_support, sizeof(write_support)),
                  "native Context1 write capability")) return;
    const auto read_rgb = [&]() -> std::vector<BYTE> {
      context->CopyResource(rgba_staging.Get(), rgba_copy.Get());
      D3D11_MAPPED_SUBRESOURCE mapped{};
      if (!hr_check(context->Map(rgba_staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Context1 RGB output readback")) return {};
      std::vector<BYTE> pixels(128 * 96 * 4);
      for (size_t y = 0; y < 96; ++y) {
        const auto* row = static_cast<const BYTE*>(mapped.pData) + y * mapped.RowPitch;
        std::copy_n(row, 128 * 4, pixels.data() + y * 128 * 4);
      }
      context->Unmap(rgba_staging.Get(), 0);
      return pixels;
    };
    const media::Resource original_rgb{.handle = reinterpret_cast<uintptr_t>(rgba.Get())};
    const auto public_color = media::registry.Inspect(original_rgb);
    if (!public_color) {
      check(false, "public converted source still bound before Context1 copy");
      return;
    }
    const auto same_public_frame = [&] {
      const auto copied = media::registry.Inspect(copied_rgb);
      return copied && copied->metadata.public_pts && copied->metadata.source == public_color->metadata.source
             && copied->metadata.sample == public_color->metadata.sample
             && copied->metadata.time.ticks == public_color->metadata.time.ticks;
    };
    const auto original_pixels = read_rgb();
    context->CopyResource(rgba_copy.Get(), unrelated_color.Get());
    context1->CopySubresourceRegion1(rgba_copy.Get(), 0, 0, 0, 0, rgba.Get(), 0, nullptr, 0);
    check(same_public_frame() && !original_pixels.empty() && read_rgb() == original_pixels,
          "native CopySubresourceRegion1 propagates the public PTS and actual copied RGB");

    const D3D11_BOX empty_box{.left = 2, .top = 0, .front = 0, .right = 2, .bottom = 2, .back = 1};
    const D3D11_BOX overlay_box{.left = 0, .top = 0, .front = 0, .right = 4, .bottom = 4, .back = 1};
    const std::vector<BYTE> replacement(128 * 96 * 4, 0xF3);
    context1->UpdateSubresource1(rgba_copy.Get(), 0, &empty_box, replacement.data(), 128 * 4, 0, 0);
    check(same_public_frame() && read_rgb() == original_pixels, "native empty Context1 update does not change identity or pixels");
    context1->UpdateSubresource1(rgba_copy.Get(), 0, &overlay_box, replacement.data(), 128 * 4, 0, 0);
    const auto overlay_pixels = read_rgb();
    check(same_public_frame() && !overlay_pixels.empty() && overlay_pixels != original_pixels && overlay_pixels.front() == 0xF3,
          "native small Context1 overlay changes pixels without replacing public video");
    context1->UpdateSubresource1(rgba_copy.Get(), 0, nullptr, replacement.data(), 128 * 4, 0, 0);
    check(!media::registry.Inspect(copied_rgb) && read_rgb() == replacement,
          "native full CPU upload removes stale public PTS without assigning one");

    context->CopyResource(rgba_copy.Get(), rgba.Get());
    context->UpdateSubresource(unrelated_color.Get(), 0, nullptr, replacement.data(), 128 * 4, 0);
    context1->CopySubresourceRegion1(rgba_copy.Get(), 0, 0, 0, 0, unrelated_color.Get(), 0, nullptr, 0);
    check(!media::registry.Inspect(copied_rgb) && read_rgb() == replacement,
          "unrelated native Context1 copy invalidates an old public source");
    context->CopyResource(rgba_copy.Get(), rgba.Get());
    context1->DiscardResource(rgba_copy.Get());
    check(media::registry.Inspect(copied_rgb).has_value() == (write_support.DiscardAPIsSeenByDriver == FALSE)
              && media::registry.Inspect(original_rgb).has_value(),
          "native resource discard affects only destination identity and respects driver capability");
    const auto old = native_sequence.pair.current;
    PROPVARIANT zero = {};
    zero.vt = VT_I8;
    zero.hVal.QuadPart = 0;
    if (!hr_check(reader->SetCurrentPosition(GUID_NULL, zero), "real SourceReader seek")) return;
    check(!media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(destination.Get())}, application).associated,
          "production seek hook invalidates old output association");
    DWORD actual = 0, flags = 0;
    LONGLONG pts = -1;
    ComPtr<IMFSample> seek_sample;
    if (!hr_check(reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &actual, &flags, &pts, &seek_sample), "read after native seek")) return;
    ComPtr<IMFMediaBuffer> seek_buffer;
    ComPtr<IMFDXGIBuffer> seek_dxgi;
    ComPtr<ID3D11Texture2D> seek_texture;
    seek_sample->GetBufferByIndex(0, &seek_buffer);
    seek_buffer.As(&seek_dxgi);
    seek_dxgi->GetResource(IID_PPV_ARGS(&seek_texture));
    UINT seek_subresource = 0;
    seek_dxgi->GetSubresourceIndex(&seek_subresource);
    context->CopySubresourceRegion(destination.Get(), 0, 0, 0, 0, seek_texture.Get(), seek_subresource, nullptr);
    const auto sought = media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(destination.Get())}, application);
    check(sought.associated && sought.frame.time.ticks == decoded_pts.front() && sought.frame.source.generation != old.source.generation
              && native_sequence.Observe(sought.frame) == guides::Observation::NEW_FRAME && !native_sequence.pair.continuous,
          "native seek restarts PTS without cross-shot interpolation");
    ComPtr<IMFPresentationClock> clock;
    ComPtr<IMFPresentationTimeSource> time_source;
    MFCreatePresentationClock(&clock);
    MFCreateSystemTimeSource(&time_source);
    clock->SetTimeSource(time_source.Get());
    clock->Start(0);
    check(media::mf::ObserveClock(sought.metadata.source, clock.Get()), "real public MF presentation clock correlation");
    check(media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(destination.Get())}, application).clock.has_value(),
          "only explicitly associated real clock is reported");
    clock->Stop();
    media::mf::internal::ObserveSample(media::mf::internal::GetReaderToken(reader.Get()), actual,
                                       MF_SOURCE_READERF_STREAMTICK, 400'000, nullptr, nullptr, true);
    check(media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(destination.Get())}, application).frame.source.sequence
              == sought.frame.source.sequence,
          "real MF tick event has no sample and cannot advance body");
    ComPtr<Callback> callback;
    callback.Attach(new Callback);
    attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, callback.Get());
    ComPtr<IMFSourceReader> asynchronous;
    if (!hr_check(MFCreateSourceReaderFromURL(input_path, attributes.Get(), &asynchronous), "real asynchronous SourceReader")
        || !hr_check(asynchronous->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, decoded.Get()), "async decode type")) return;
    const auto before = media::mf::GetStatus().surfaces;
    if (!hr_check(asynchronous->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, nullptr, nullptr, nullptr), "request real async sample")) return;
    auto async_sample = callback->Wait();
    check(async_sample != nullptr && media::mf::GetStatus().surfaces > before,
          "real async completion observes native sample before unmodified app callback");
    const auto async_texture_resource = [&] {
      ComPtr<IMFMediaBuffer> buffer;
      ComPtr<IMFDXGIBuffer> dxgi;
      ComPtr<ID3D11Texture2D> texture;
      UINT subresource = 0;
      if (!async_sample || FAILED(async_sample->GetBufferByIndex(0, &buffer))
          || FAILED(buffer.As(&dxgi)) || FAILED(dxgi->GetResource(IID_PPV_ARGS(&texture)))
          || FAILED(dxgi->GetSubresourceIndex(&subresource))) return media::Resource{};
      return media::Resource{.handle = reinterpret_cast<uintptr_t>(texture.Get()), .subresource = subresource};
    }();
    const auto async_before_flush = media::registry.Inspect(async_texture_resource);
    check(async_before_flush && async_before_flush->metadata.public_pts
              && async_before_flush->metadata.aperture == application.region,
          "async sample uses snapshot of the same real stream geometry");
    if (!hr_check(asynchronous->Flush(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS)), "actual async MF flush request")) return;
    check(callback->WaitFlush() && !media::registry.Inspect(async_texture_resource),
          "real OnFlush retires old reader revision before app completion");
    ComPtr<IMFSourceReader> shared_callback_reader;
    if (!hr_check(MFCreateSourceReaderFromURL(input_path, attributes.Get(), &shared_callback_reader),
                  "second real reader sharing callback")) return;
    if (!hr_check(asynchronous->SetCurrentPosition(GUID_NULL, zero), "reset source after flush discarded its queued samples")) return;
    const auto before_shared = media::mf::GetStatus();
    if (!hr_check(asynchronous->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0,
                                           nullptr, nullptr, nullptr, nullptr),
                  "request when shared callback is ambiguous")) return;
    const auto raw_sample = callback->Wait();
    check(raw_sample != nullptr && media::mf::GetStatus().surfaces == before_shared.surfaces
              && media::mf::GetStatus().ambiguous_callbacks > before_shared.ambiguous_callbacks,
          "shared callback keeps app data but never tags the wrong reader's source");
    if (!raw_sample) return;
    ComPtr<IMFMediaBuffer> raw_buffer;
    ComPtr<IMFDXGIBuffer> raw_dxgi;
    ComPtr<ID3D11Texture2D> raw_texture;
    UINT raw_subresource = 0;
    if (!hr_check(raw_sample->GetBufferByIndex(0, &raw_buffer), "native decoded sample buffer")
        || !hr_check(raw_buffer.As(&raw_dxgi), "real no-public-PTS decoder output is a DXGI surface")
        || !hr_check(raw_dxgi->GetResource(IID_PPV_ARGS(&raw_texture)), "native decoder output texture")
        || !hr_check(raw_dxgi->GetSubresourceIndex(&raw_subresource), "native decoder output array slice")) return;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC raw_view_desc{.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D};
    raw_view_desc.Texture2D.ArraySlice = raw_subresource;
    ComPtr<ID3D11VideoProcessorInputView> raw_view;
    if (!hr_check(video_device->CreateVideoProcessorInputView(raw_texture.Get(), enumerator.Get(), &raw_view_desc, &raw_view),
                  "actual no-PTS decoder input view")) return;
    const D3D11_VIDEO_PROCESSOR_STREAM raw_stream{.Enable = TRUE, .pInputSurface = raw_view.Get()};
    const auto before_raw_body = media::mf::GetStatus();
    if (!hr_check(video_context->VideoProcessorBlt(processor.Get(), video_output.Get(), 7, 1, &raw_stream),
                  "actual no-PTS color conversion succeeds with body sampling disabled")) return;
    context->CopyResource(rgba_copy.Get(), rgba.Get());
    const auto raw_lineage = media::registry.Inspect(copied_rgb);
    check(raw_lineage && !raw_lineage->metadata.public_pts && !media::registry.Resolve(copied_rgb, application).associated,
          "native decode and copy preserve no-PTS lineage without inventing timing");
    const auto inactive_body = media::mf::GetStatus();
    std::cout << "BODY_DEMAND off_queued=" << inactive_body.bodies_queued - before_raw_body.bodies_queued << '\n';
    check(inactive_body.bodies_queued == before_raw_body.bodies_queued,
          "no consumer leaves real VideoProcessorBlt and CopyResource unsampled");

    body_sampling_needed.store(true, std::memory_order_relaxed);
    if (!hr_check(video_context->VideoProcessorBlt(processor.Get(), video_output.Get(), 8, 1, &raw_stream),
                  "body sampling resumes on the same native video context")) return;
    context->CopyResource(rgba_copy.Get(), rgba.Get());
    const auto resumed_lineage = media::registry.Inspect(copied_rgb);
    check(raw_lineage && resumed_lineage && resumed_lineage->metadata.sample == raw_lineage->metadata.sample,
          "resuming sampling preserves the decoded sample identity");
    check(media::mf::GetStatus().bodies_queued == before_raw_body.bodies_queued + 1,
          "same unedited body is queued once across real Blt and CopyResource");
    body_sampling_needed.store(false, std::memory_order_relaxed);
    // This standalone fixture normally has no Present to submit pending copies.
    // Submit the test GPU work once, then use the production nonblocking poll.
    context->Flush();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (media::mf::PollBody(device.Get()) == 0 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    const auto inferred = media::registry.Resolve(copied_rgb, application);
    check(inferred.associated && inferred.frame.time.kind == guides::ClockKind::OBSERVED
              && inferred.frame.time.ticks > 0 && !inferred.clock
              && media::mf::GetStatus().bodies_read == before_raw_body.bodies_read + 1,
          "real nonblocking GPU evidence reaches already-copied output via sample identity and keeps observed time");
    check(media::registry.Resolve(copied_rgb, application).repeated,
          "re-presenting the same native decoded body does not advance inferred history");
    media::mf::RetireBodyDevice(device.Get());
    shared_callback_reader.Reset();
    const auto status = media::mf::GetStatus();
    std::cout << "NATIVE_GPU MF samples=" << status.samples << " surfaces=" << status.surfaces
              << " video_blits=" << status.video_blits << " full_copies=" << status.full_copies << " body_queued=" << status.bodies_queued << " body_read=" << status.bodies_read << " native_decodes=" << status.decoded_surfaces << " stream_ticks=" << status.stream_ticks << " hook_failures=" << status.hook_failures << '\n';
    check(status.hook_failures == 0 && status.surfaces >= 8 && status.video_blits >= 6 && status.full_copies >= 13 && status.decoded_surfaces >= 6, "production MF hooks installed without observer failures");
    media::mf::Uninstall();
    check(!media::mf::GetStatus().installed
              && !media::registry.Resolve({.handle = reinterpret_cast<uintptr_t>(destination.Get())}, application).associated,
          "unload removes hooks and all source associations");
    const auto uninstalled_count = media::mf::GetStatus().surfaces;
    hr_check(asynchronous->SetCurrentPosition(GUID_NULL, zero), "original async seek after observer uninstall");
    hr_check(asynchronous->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0,
                                      nullptr, nullptr, nullptr, nullptr),
             "async reader remains usable after observer uninstall");
    check(callback->Wait() != nullptr && media::mf::GetStatus().surfaces == uninstalled_count,
          "uninstall preserves app callback and no longer observes its samples");
    asynchronous.Reset();
    reader.Reset();
  };
  native();
  media::mf::Uninstall();
  MFShutdown();
  CoUninitialize();
  std::cout << "temporal_media checks=" << checks << " failures=" << failures << '\n';
  return failures == 0 ? 0 : 1;
}
