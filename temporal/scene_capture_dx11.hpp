/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "scene_constants_dx11.hpp"
#include "scene_inputs_dx11.hpp"
#include "scene_ue4_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11 {
namespace internal {

struct Plane {
  uint32_t slot = 0;
  bool buffer = false;
  uint32_t x = 0, y = 0, width = 0, height = 0, pitch = 0;
  uint32_t offset = 0, first_row = 0;
  DXGI_FORMAT decoded_format = DXGI_FORMAT_UNKNOWN;
  ComPtr<ID3D11Resource> staging;
  std::unique_ptr<uint8_t[]> data;

  bool Copy(ID3D11DeviceContext* context, ID3D11Device* device, ID3D11Texture2D* source, UINT subresource,
            const D3D11_TEXTURE2D_DESC& desc, bool whole) noexcept {
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) return false;
    const D3D11_BOX box{x, y, 0, x + width, y + height, 1};
    context->CopySubresourceRegion(texture.Get(), 0, 0, 0, 0, source, subresource, whole ? nullptr : &box);
    staging = std::move(texture);
    return true;
  }
};

struct Sample {
  Pass pass;
  std::vector<Plane> planes;
  ComPtr<ID3D11Query> finished;
  uint64_t staging_bytes = 0, file_bytes = 0;
  struct {
    uintptr_t motion = 0, coverage = 0, depth = 0;
    uint32_t width = 0, height = 0;
    uint64_t reference_frame = 0;
    bool game_reset = false, camera_known = false;
  } decoded;
};

struct Candidate {
  Pass pass;
  int score = 0;
  bool layout_match = false;
};

struct Request {
  uint64_t id = 0;
  uint32_t requested = 0, shader = 0, crop_width = 0, crop_height = 0;
  uint32_t observed = 0, captured = 0, saved = 0;
  uint64_t last_frame = 0, queue_bytes = 0, total_bytes = 0;
  bool selected = false, compute = false, layout_match = false, ambiguous = false;
  int best_score = -1;
  uint32_t best_shader = 0;
  const char* error = "";
  std::vector<Candidate> passes;
  std::deque<Sample> pending, ready;

  bool Armed() const { return requested > captured && *error == 0; }

  void Fail(const char* reason) {
    if (*error == 0) error = reason;
    pending.clear();
  }
};

struct CaptureState {
  std::shared_mutex mutex;
  Request request;
};
inline CaptureState capture_state;
inline constexpr uint64_t QUEUE_LIMIT = 512ull << 20;
inline constexpr uint64_t SESSION_LIMIT = 2ull << 30;

inline void InterruptCapture(const char* error, uint64_t expected = 0) {
  std::unique_lock lock(capture_state.mutex);
  auto& job = capture_state.request;
  if (expected != 0 && job.id != expected) return;
  if (job.Armed() || !job.pending.empty()) job.Fail(error);
}

inline void CapturePass(ID3D11DeviceContext* context, uint64_t session, const Pass& pass,
                        const Resources& resources, bool passive = false) noexcept {
  std::unique_lock lock(capture_state.mutex);
  auto& job = capture_state.request;
  if (session != job.id || !job.Armed() || job.last_frame == pass.frame.sequence) return;
  try {
    const bool scene_inputs = pass.colors != 0 && pass.depths != 0 && pass.motions != 0;
    if (job.observed == 0) {
      // Rank for capture only. A motion-blur input, a history texture and a
      // velocity buffer can be indistinguishable from a TAA binding by shape.
      const bool exact = ue4::Matches(pass);
      const int score = (pass.motions > 0 ? 8 : 0) + (pass.depths > 0 ? 4 : 0)
                        + (pass.colors >= 2 ? 4 : 0) + (pass.shader.reflected ? 1 : 0)
                        + (pass.outputs[0].kind == Kind::COLOR ? 2 : 0);
      if (job.passes.size() < 64) {
        job.passes.push_back({.pass = pass, .score = score, .layout_match = exact});
      } else if (exact || (pass.motions && pass.depths)) {
        for (auto& entry : job.passes) {
          if (!entry.layout_match && (exact || entry.score < score)) {
            entry = {.pass = pass, .score = score, .layout_match = exact};
            break;
          }
        }
      }
      if (job.shader == 0 && scene_inputs && pass.shader.crc32 != 0) {
        if ((exact && !job.layout_match) || (exact == job.layout_match && score > job.best_score)) {
          job.best_score = score;
          job.compute = pass.compute;
          job.selected = true;
          job.layout_match = exact;
          job.ambiguous = false;
          job.best_shader = pass.shader.crc32;
        } else if (exact == job.layout_match && score == job.best_score) {
          job.ambiguous = true;
        }
      }
      if (pass.compute && passive && (job.shader ? pass.shader.crc32 == job.shader : exact)) {
        constants.Read(context, nullptr);
      }
      return;
    }
    if (pass.shader.crc32 != job.shader || (job.selected && (!scene_inputs || job.compute != pass.compute))
        || (job.layout_match && !ue4::Matches(pass))) return;
    if (pass.compute && passive) constants.Read(context, nullptr);
    if (job.pending.size() >= 4) return job.Fail("gpu_queue_full");

    Sample sample{.pass = pass};
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const D3D11_QUERY_DESC query{.Query = D3D11_QUERY_EVENT};
    if (FAILED(device->CreateQuery(&query, &sample.finished))) return job.Fail("completion_query");
    const auto reserve = [&](uint64_t staging, uint64_t file) {
      sample.staging_bytes += staging;
      sample.file_bytes += file;
      return job.queue_bytes + sample.staging_bytes + sample.file_bytes <= QUEUE_LIMIT
             && job.total_bytes + sample.file_bytes <= SESSION_LIMIT;
    };
    for (uint32_t i = 0; i < pass.input_count; ++i) {
      const auto& input = pass.inputs[i];
      if (input.kind == Kind::OTHER) continue;
      const uint32_t width = (job.crop_width == 0 ? input.width : std::min(input.width, job.crop_width));
      const uint32_t height = (job.crop_height == 0 ? input.height : std::min(input.height, job.crop_height));
      const uint32_t x = (input.width - width) / 2, y = (input.height - height) / 2;
      const auto bpp = reshade::api::format_row_pitch(static_cast<reshade::api::format>(input.format), 1);
      // D3D11 depth copies require the entire subresource. Trim them only
      // when unpacking the staging texture, never with a partial source box.
      const D3D11_TEXTURE2D_DESC desc{.Width = (input.depth_stencil ? input.width : width),
                                      .Height = (input.depth_stencil ? input.height : height),
                                      .MipLevels = 1, .ArraySize = 1, .Format = input.storage,
                                      .SampleDesc = {.Count = 1}, .Usage = D3D11_USAGE_STAGING,
                                      .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
      if (bpp == 0 || !reserve(uint64_t{desc.Width} * desc.Height * bpp, uint64_t{width} * height * bpp)) {
        return job.Fail("texture_budget");
      }
      Plane plane{.slot = i, .x = x, .y = y, .width = width, .height = height, .pitch = width * bpp,
                  .offset = (input.depth_stencil ? x * bpp : 0), .first_row = (input.depth_stencil ? y : 0)};
      if (!plane.Copy(context, device.Get(), resources.inputs[i].Get(), input.mip, desc, input.depth_stencil)) {
        return job.Fail("texture_staging");
      }
      sample.planes.push_back(std::move(plane));
    }

    ComPtr<ID3D11DeviceContext1> ranged;
    context->QueryInterface(IID_PPV_ARGS(&ranged));
    for (uint32_t slot = 0; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
      if (pass.shader.reflected && !pass.shader.buffers[slot]) continue;
      ComPtr<ID3D11Buffer> buffer;
      UINT first = 0, count = D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT;
      if (ranged != nullptr) {
        if (pass.compute) {
          ranged->CSGetConstantBuffers1(slot, 1, &buffer, &first, &count);
        } else {
          ranged->PSGetConstantBuffers1(slot, 1, &buffer, &first, &count);
        }
      } else if (pass.compute) {
        context->CSGetConstantBuffers(slot, 1, &buffer);
      } else {
        context->PSGetConstantBuffers(slot, 1, &buffer);
      }
      if (buffer == nullptr || count == 0) {
        if (pass.shader.reflected) sample.pass.other_views = true;
        continue;
      }
      D3D11_BUFFER_DESC source{};
      buffer->GetDesc(&source);
      if (first >= source.ByteWidth / 16 || count > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT) return job.Fail("cb_range");
      const uint32_t bytes = std::min(source.ByteWidth - first * 16, count * 16);
      if (!reserve(source.ByteWidth, bytes)) return job.Fail("cb_budget");
      const D3D11_BUFFER_DESC desc{.ByteWidth = source.ByteWidth, .Usage = D3D11_USAGE_STAGING,
                                   .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) return job.Fail("cb_staging");
      context->CopyResource(staging.Get(), buffer.Get());
      sample.planes.push_back({.slot = slot, .buffer = true, .height = 1, .pitch = bytes,
                               .offset = first * 16, .staging = staging});
    }
    context->End(sample.finished.Get());
    job.last_frame = pass.frame.sequence;
    job.queue_bytes += sample.staging_bytes + sample.file_bytes;
    job.total_bytes += sample.file_bytes;
    job.pending.push_back(std::move(sample));
    ++job.captured;
  } catch (...) {
    job.Fail("capture_allocation");
  }
}

// Only the decoder that saw this captured dispatch can append its private
// output. Keep the raw t3 origin even when its allocation exceeds the active grid.
inline void CaptureDecoded(ID3D11DeviceContext* context, uint64_t session, const ue4::Fields& fields,
                           uint64_t reference_frame) noexcept {
  std::unique_lock lock(capture_state.mutex);
  auto& job = capture_state.request;
  if (job.id != session || job.pending.empty()) return;
  auto& sample = job.pending.back();
  const auto& pass = sample.pass;
  if (pass.frame.epoch != fields.frame.epoch || pass.frame.sequence != fields.frame.sequence
      || pass.index != fields.pass_index || sample.decoded.motion) return;
  try {
    const auto raw = std::ranges::find_if(sample.planes, [](const Plane& plane) {
      return !plane.buffer && plane.slot == 3;
    });
    if (raw == sample.planes.end() || raw->x >= fields.width || raw->y >= fields.height) return;
    const auto x = raw->x, y = raw->y;
    const auto width = std::min(raw->width, fields.width - x);
    const auto height = std::min(raw->height, fields.height - y);
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const D3D11_QUERY_DESC query{.Query = D3D11_QUERY_EVENT};
    ComPtr<ID3D11Query> finished;
    if (FAILED(device->CreateQuery(&query, &finished))) return job.Fail("completion_query");
    for (auto* source : {fields.motion.Get(), fields.coverage.Get()}) {
      D3D11_TEXTURE2D_DESC desc{};
      source->GetDesc(&desc);
      const auto pitch = reshade::api::format_row_pitch(static_cast<reshade::api::format>(desc.Format), width);
      const auto bytes = uint64_t{pitch} * height;
      if (!pitch || job.queue_bytes + 2 * bytes > QUEUE_LIMIT || job.total_bytes + bytes > SESSION_LIMIT) {
        return job.Fail("texture_budget");
      }
      desc.Width = width;
      desc.Height = height;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      Plane plane{.x = x, .y = y, .width = width, .height = height, .pitch = pitch, .decoded_format = desc.Format};
      if (!plane.Copy(context, device.Get(), source, 0, desc, false)) return job.Fail("texture_staging");
      sample.planes.push_back(std::move(plane));
      sample.staging_bytes += bytes;
      sample.file_bytes += bytes;
      job.queue_bytes += 2 * bytes;
      job.total_bytes += bytes;
    }
    // The original event only covers the raw inputs. Retire both sets
    // through the same nonblocking reader after the last decoded copy.
    context->End(finished.Get());
    sample.finished = std::move(finished);
    sample.decoded = {.motion = reinterpret_cast<uintptr_t>(fields.motion.Get()),
                      .coverage = reinterpret_cast<uintptr_t>(fields.coverage.Get()),
                      .depth = reinterpret_cast<uintptr_t>(fields.depth.Get()),
                      .width = fields.width, .height = fields.height, .reference_frame = reference_frame,
                      .game_reset = fields.game_reset, .camera_known = fields.camera_known};
  } catch (...) {
    job.Fail("capture_allocation");
  }
}

// Poll only on the source immediate context. Never Flush or wait for an
// incomplete frame. Filesystem work is drained separately by the DEV command.
inline uint64_t AdvanceCapture(ID3D11DeviceContext* context, uint64_t previous) noexcept {
  std::unique_lock lock(capture_state.mutex);
  auto& job = capture_state.request;
  if (job.id == 0 || *job.error != 0) return 0;
  try {
    if (previous == job.id) {
      ++job.observed;
      if (job.observed == 1 && job.shader == 0) {
        if (!job.selected) {
          job.Fail("no_motion_depth_pass");
          return 0;
        }
        if (job.ambiguous) {
          job.Fail("ambiguous_pass");
          return 0;
        }
        // A recognized CRC with an incompatible layout is still useful for an
        // explicit diagnostic, but cannot be selected by generic shape alone.
        if (!job.layout_match && (job.best_shader == ue4::SHADER_CRC32 || job.best_shader == ue4::TAAU_SHADER_CRC32)) {
          job.Fail("layout_mismatch");
          return 0;
        }
        job.shader = job.best_shader;
      }
      if (job.observed > 1 && job.captured + 1 < job.observed && job.Armed()) {
        job.Fail("missing_pass");
        return 0;
      }
      if (job.observed > job.requested + 90 && !job.pending.empty()) {
        job.Fail("readback_timeout");
        return 0;
      }
    }
    // A queue that becomes ready in a burst must not force a burst of CPU
    // copies on one Present. The bounded pending queue absorbs the latency.
    if (!job.pending.empty()) {
      auto& sample = job.pending.front();
      const auto hr = context->GetData(sample.finished.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (hr == S_FALSE) return job.id;
      if (FAILED(hr)) {
        job.Fail("completion_failed");
        return 0;
      }
      for (auto& plane : sample.planes) {
        if (plane.staging == nullptr) continue;
        if (!plane.data) {
          plane.data = std::make_unique_for_overwrite<uint8_t[]>(size_t{plane.pitch} * plane.height);
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const auto result = context->Map(plane.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (result == DXGI_ERROR_WAS_STILL_DRAWING) return job.id;
        if (FAILED(result)) {
          job.Fail("map_failed");
          return 0;
        }
        if (mapped.pData == nullptr || (!plane.buffer && mapped.RowPitch < plane.pitch + plane.offset)) {
          context->Unmap(plane.staging.Get(), 0);
          job.Fail("readback_pitch");
          return 0;
        }
        for (uint32_t row = 0; row < plane.height; ++row) {
          const auto* src = static_cast<const uint8_t*>(mapped.pData)
                            + size_t{row + plane.first_row} * mapped.RowPitch + plane.offset;
          std::memcpy(plane.data.get() + size_t{row} * plane.pitch, src, plane.pitch);
        }
        context->Unmap(plane.staging.Get(), 0);
        plane.staging.Reset();
      }
      sample.finished.Reset();
      job.queue_bytes -= sample.staging_bytes;
      job.ready.push_back(std::move(sample));
      job.pending.pop_front();
    }
    if (job.Armed() || !job.pending.empty()) return job.id;
  } catch (...) {
    job.Fail("readback_allocation");
  }
  return 0;
}

}  // namespace internal

inline bool ArmCapture(uint32_t frames, uint32_t shader = 0, uint32_t crop_width = 1280, uint32_t crop_height = 720) {
  if (frames == 0 || frames > 32 || crop_width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
      || crop_height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || (crop_width == 0) != (crop_height == 0)) return false;
  std::unique_lock lock(internal::capture_state.mutex);
  auto& job = internal::capture_state.request;
  if (job.Armed() || !job.pending.empty() || !job.ready.empty()) return false;
  LARGE_INTEGER counter{};
  QueryPerformanceCounter(&counter);
  job = {.id = static_cast<uint64_t>(counter.QuadPart), .requested = frames, .shader = shader,
         .crop_width = crop_width, .crop_height = crop_height};
  return true;
}

inline nlohmann::json CaptureStatus() {
  std::shared_lock lock(internal::capture_state.mutex);
  const auto& job = internal::capture_state.request;
  nlohmann::json status{{"armed", job.Armed()}, {"pending", job.pending.size()}, {"ready", job.ready.size()},
                        {"observed", job.observed}, {"captured", job.captured}, {"saved", job.saved},
                        {"requested", job.requested}, {"error", job.error}, {"shader", job.shader},
                        {"session", std::to_string(job.id)}, {"total_bytes", job.total_bytes},
                        {"ambiguous", job.ambiguous}, {"layout_match", job.layout_match && !job.ambiguous},
                        {"passes", nlohmann::json::array()}};
  for (const auto& [pass, score, layout_match] : job.passes) {
    status["passes"].push_back({{"shader", pass.shader.crc32}, {"stage", pass.compute ? "cs" : "ps"},
                                {"pass", pass.index}, {"width", pass.outputs[0].width},
                                {"height", pass.outputs[0].height}, {"colors", pass.colors},
                                {"depths", pass.depths}, {"motions", pass.motions},
                                {"score", score}, {"layout_match", layout_match},
                                {"threads", pass.shader.threads}, {"groups", pass.groups}});
    if (layout_match) {
      const bool upscale = ue4::Program(pass) == Ue4Program::TAAU
          || (pass.inputs[1].width < pass.frame.width && pass.inputs[1].height < pass.frame.height);
      status["passes"].back().update({{"layout", upscale ? "taau" : "taa"},
                                      {"input_width", pass.inputs[1].width}, {"input_height", pass.inputs[1].height}});
    }
  }
  return status;
}

inline bool SaveCapture(const std::filesystem::path& directory) {
  auto& state = internal::capture_state;
  uint64_t session = 0;
  try {
    std::error_code ec;
    while (true) {
      internal::Sample sample;
      {
        std::unique_lock lock(state.mutex);
        auto& job = state.request;
        if (job.ready.empty()) return *job.error == 0;
        if (session != 0 && job.id != session) return false;
        session = job.id;
        sample = std::move(job.ready.front());
        job.ready.pop_front();
      }
      std::filesystem::create_directories(directory, ec);
      if (ec) break;
      const auto& pass = sample.pass;
      const auto prefix = std::format("{}-{}", pass.frame.sequence, pass.index);
      const auto shader = std::format("0x{:08X}", pass.shader.crc32);
      const std::string stage = (pass.compute ? "cs" : "ps");
      LARGE_INTEGER frequency{};
      QueryPerformanceFrequency(&frequency);
      const auto& viewport = pass.viewport;
      nlohmann::json record{{"schema", "scene-feed/1"}, {"api", "d3d11"}, {"session", std::to_string(session)},
                            {"stream", std::to_string(pass.frame.epoch)}, {"frame", pass.frame.sequence},
                            {"pass", pass.index}, {"stage", stage}, {"shader", shader}, {"shader_bytes", pass.shader.size},
                            {"qpc", pass.qpc}, {"qpc_frequency", frequency.QuadPart}, {"groups", pass.groups},
                            {"threads", pass.shader.threads}, {"viewport", {viewport.TopLeftX, viewport.TopLeftY,
                                                                         viewport.Width, viewport.Height}},
                            {"bindings_complete", pass.shader.reflected && !pass.other_views},
                            {"inputs", nlohmann::json::array()}, {"outputs", nlohmann::json::array()},
                            {"constant_buffers", nlohmann::json::array()}, {"candidates", nlohmann::json::array()}};
      const auto describe = [&](const Surface& surface, const char* type) {
        const char* kind = "other";
        switch (surface.kind) {
          case Kind::MOTION: kind = "motion"; break;
          case Kind::DEPTH: kind = "depth"; break;
          case Kind::COLOR: kind = "color"; break;
          default: break;
        }
        return nlohmann::json{{"kind", kind}, {"id", surface.id}, {"mip", surface.mip},
                              {"width", surface.width}, {"height", surface.height}, {"format", uint32_t(surface.format)},
                              {"storage_format", uint32_t(surface.storage)}, {"depth_stencil", surface.depth_stencil},
                              {"slot", surface.slot}, {"binding", std::format("{}.{}.{}", stage, type, surface.slot)}};
      };
      for (uint32_t i = 0; i < pass.input_count; ++i) {
        record["inputs"].push_back(describe(pass.inputs[i], "srv"));
      }
      for (uint32_t i = 0; i < pass.output_count; ++i) {
        record["outputs"].push_back(describe(pass.outputs[i], pass.compute ? "uav" : "rtv"));
      }
      record["output"] = record["outputs"][0];
      const auto& decoded = sample.decoded;
      if (decoded.motion) {
        record["decoded"] = {{"type", "ue4"}, {"width", decoded.width}, {"height", decoded.height},
                             {"motion", decoded.motion}, {"coverage", decoded.coverage}, {"depth", decoded.depth},
                             {"game_reset", decoded.game_reset}, {"camera_known", decoded.camera_known},
                             {"reference_frame", (decoded.reference_frame ? nlohmann::json(decoded.reference_frame)
                                                                          : nlohmann::json(nullptr))}};
      }
      const auto write = [&](const std::string& name, const void* data, size_t bytes) {
        const auto path = directory / name;
        if (std::filesystem::exists(path, ec) || ec) return false;
        std::ofstream file(path, std::ios::binary);
        file.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
        file.close();
        return file.good();
      };
      bool ok = true;
      for (const auto& plane : sample.planes) {
        std::string name;
        if (plane.buffer) {
          name = std::format("{}-b{}.bin", prefix, plane.slot);
          record["constant_buffers"].push_back({{"slot", plane.slot}, {"offset", plane.offset},
                                                {"size", plane.pitch}, {"file", name}});
        } else if (plane.decoded_format != DXGI_FORMAT_UNKNOWN) {
          const bool mask = plane.decoded_format == DXGI_FORMAT_R8_UINT;
          name = std::format("{}-{}.bin", prefix, mask ? "coverage" : "motion");
          record["decoded"][mask ? "coverage_plane" : "motion_plane"] = {
              {"file", name}, {"format", uint32_t(plane.decoded_format)}, {"x", plane.x}, {"y", plane.y},
              {"width", plane.width}, {"height", plane.height}, {"row_pitch", plane.pitch}};
        } else {
          const auto& surface = pass.inputs[plane.slot];
          name = std::format("{}-t{}.bin", prefix, surface.slot);
          auto item = record["inputs"][plane.slot];
          item.update({{"frame", pass.frame.sequence}, {"stage", stage}, {"source", "d3d11.srv"}, {"shader", shader},
                       {"file", name}, {"source_width", surface.width}, {"source_height", surface.height},
                       {"x", plane.x}, {"y", plane.y}, {"width", plane.width}, {"height", plane.height},
                       {"row_pitch", plane.pitch}});
          record["candidates"].push_back(std::move(item));
        }
        if (!write(name, plane.data.get(), size_t{plane.pitch} * plane.height)) {
          ok = false;
          break;
        }
      }
      if (!ok) break;
      const auto json = record.dump();
      if (!write(prefix + ".json", json.data(), json.size())) break;
      std::unique_lock lock(state.mutex);
      if (state.request.id != session) return false;
      ++state.request.saved;
      state.request.queue_bytes -= sample.file_bytes;
    }
  } catch (...) {
    // Report the failed export through the same status as failed GPU readback.
  }
  std::unique_lock lock(state.mutex);
  if (state.request.id == session) state.request.Fail("save_failed");
  return false;
}

}  // namespace renodx::addons::dlss5::scene_feed::dx11
#endif
