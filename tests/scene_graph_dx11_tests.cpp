/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>

#include <iostream>
#include <stdexcept>
#include <vector>

#include "../temporal/scene_feed_dx11.hpp"

namespace {
using namespace renodx::addons::dlss5::scene_feed::dx11;
using Operation = discovery::graph::Kind;

void Check(bool ok, const char* reason) {
  if (!ok) throw std::runtime_error(reason);
}

constexpr UINT WIDTH = 320, HEIGHT = 192;

Surface Color(uint64_t id) {
  return {.id = id, .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_R16G16B16A16_FLOAT, .kind = Kind::COLOR};
}

enum class Fault { NONE, REPLACED_PARTNER, OVERWRITTEN_PARTNER, AMBIGUOUS_MOTION, MISSING_OUTPUT, CLIPPED, OUTSIDE_VIEWPORT, UNSIZED_GROUP, CHANGED_SHADER,
                   SWITCH_DISPLAY, LATE_OVERWRITE, LATE_DUPLICATE, LATE_UNKNOWN, AUXILIARY, LOST_IMAGE };

void Replay(bool compute, bool scaled, Fault fault = Fault::NONE, MotionFamily family = MotionFamily::eNone,
            bool part = false, bool side = false, Stretch stretch = Stretch::NONE) {
  const UINT width = scaled ? WIDTH / 2 : WIDTH;
  const UINT height = scaled ? HEIGHT / 2 : HEIGHT;
  discovery::Geometry geometry;
  geometry.colors[0] = Color(1);
  geometry.colors[0].width = width;
  geometry.colors[0].height = height;
  geometry.colors[1] = {.id = 2, .width = width, .height = height, .format = DXGI_FORMAT_R16G16_FLOAT, .kind = Kind::MOTION};
  geometry.depth = {.id = 3, .width = width, .height = height, .format = DXGI_FORMAT_D32_FLOAT, .depth_stencil = true};
  geometry.viewport = {.Width = float(width), .Height = float(height), .MaxDepth = 1};
  discovery::Tracker tracker;
  const float normal = 1, reversed = 0;
  for (UINT n = 1; n <= 9; ++n) {
    Frame frame{n, 23, WIDTH, HEIGHT, family};
    tracker.Begin(frame);
    if (n != 7) tracker.Transfer(3, 0, Operation::Clear, n == 5 ? &normal : &reversed);
    if (n == 6) tracker.Transfer(3, 0, Operation::Clear, &normal);
    if (family == MotionFamily::eDunia) {
      geometry.colors[1].id = n % 2 ? 4 : 2;
      geometry.colors[1].format = DXGI_FORMAT_R8G8_UNORM;
      if (part) {
        geometry.colors[1].width = width / 2;
        geometry.colors[1].height = height / 2;
      }
    }
    if (family == MotionFamily::eCreation) {
      geometry.colors[2] = geometry.colors[1];
      geometry.colors[2].id = 4;
      geometry.colors[2].format = DXGI_FORMAT_R16G16_UNORM;
      if (part) {
        geometry.viewport.Width = float((stretch == Stretch::CORNER ? width / 2 : width) - 1);
        geometry.viewport.Height = float((stretch == Stretch::CORNER ? height / 2 : height) - 1);
      }
    }
    if (n == 4 && fault == Fault::AMBIGUOUS_MOTION) {
      geometry.colors[2] = geometry.colors[1];
      geometry.colors[2].id = 4;
    }
    if (n == 4 && fault == Fault::OUTSIDE_VIEWPORT) geometry.viewport.TopLeftX = 7;
    auto observed = geometry;
    // Half-size vectors can come from a compute pass below the graph's
    // size range. The first three PS inputs still identify the pair.
    if (stretch == Stretch::RESAMPLE) observed.colors[1] = {};
    tracker.Draw(observed, 18);
    Pass pass{.frame = frame, .index = 1, .compute = compute,
              .shader = {.crc32 = 12345, .size = 1024, .threads = {8, 8, 1}, .textures = 15,
                         .reflected = true, .generation = 10},
              .input_count = 4, .output_count = 1, .colors = 2, .depths = 1, .motions = 1};
    if (compute) pass.groups = {WIDTH / 8, HEIGHT / 8, 1};
    pass.inputs[0] = geometry.colors[0];
    pass.inputs[1] = geometry.depth;
    pass.inputs[1].format = DXGI_FORMAT_R32_FLOAT;
    pass.inputs[1].kind = Kind::DEPTH;
    pass.inputs[2] = geometry.colors[1];
    pass.inputs[3] = Color(10 + (n + 1) % 2);
    if (family == MotionFamily::eCreation) pass.inputs[pass.input_count++] = geometry.colors[2];
    if (family == MotionFamily::eDunia) {
      pass.shader.textures.set(4);
      pass.inputs[0].slot = 2;
      pass.inputs[1].slot = 3;
      pass.inputs[3].slot = 4;
      auto& previous = pass.inputs[pass.input_count++];
      previous = pass.inputs[2];
      previous.slot = 1;
      previous.id = n % 2 ? 2 : 4;
      if (n == 4 && fault == Fault::REPLACED_PARTNER) previous.id = 5;
      if (n == 4 && fault == Fault::OVERWRITTEN_PARTNER) tracker.Transfer(previous.id, 0, Operation::Clear);
    }
    pass.outputs[0] = Color(10 + n % 2);
    if (stretch == Stretch::RESAMPLE) {
      if (n % 2) {
        pass.shader.textures.set(5);
        pass.inputs[pass.input_count++] = {.id = 87, .slot = 5, .width = 32, .height = 32, .format = DXGI_FORMAT_R8_UNORM};
      }
      pass.inputs[3].width = pass.outputs[0].width = width;
      pass.inputs[3].height = pass.outputs[0].height = height;
    } else if (stretch == Stretch::CORNER) {
      pass.viewport = geometry.viewport;
      pass.outputs[1] = Color(41);
      pass.output_count = 2;
    }
    if (side) {
      pass.output_count = 2;
      if (compute) {
        pass.outputs[1] = pass.outputs[0];
        pass.outputs[0] = Color(31);
        pass.outputs[0].width = WIDTH / 8;
        pass.outputs[0].height = HEIGHT / 8;
      } else {
        pass.outputs[1] = Color(30);
      }
    }
    if (n == 4) {
      if (fault == Fault::AMBIGUOUS_MOTION) pass.inputs[pass.input_count++] = geometry.colors[2];
      if (fault == Fault::CLIPPED) pass.other_views = true;
      if (fault == Fault::UNSIZED_GROUP) pass.groups[0] = 8;
      if (fault == Fault::CHANGED_SHADER) ++pass.shader.generation;
    }
    if (n == 8) tracker.Transfer(pass.inputs[3].id, 0, Operation::Clear);
    if (n == 9) tracker.scene.trace.Invalidate("unobserved_commands");
    tracker.Record(&pass);
    const auto& role = pass.graph;
    if (fault == Fault::AUXILIARY || fault == Fault::LOST_IMAGE) {
      // A later colour transform reads the selected image and a volume LUT.
      // A missing image as well must still invalidate the displayed path.
      Pass tonemap{.frame = frame, .index = 2, .shader = {.crc32 = 27, .reflected = true, .generation = 11},
                   .input_count = 1, .output_count = 1, .other_views = true};
      tonemap.inputs[0] = pass.outputs[0];
      tonemap.outputs[0] = Color(20);
      const bool missing = n == 4 && fault == Fault::LOST_IMAGE;
      discovery::ViewReader reader{.auxiliary = 1, .missing_image = missing};
      tracker.Record(&tonemap, false, &reader);
      Check(!tonemap.graph.accepted && !tonemap.graph.temporal, "auxiliary shader became a TAA candidate");
      const auto proof = tracker.Finish(20);
      Check(role.accepted == (n >= 4) && proof.confirmed == (n == 4 && !missing)
            && tracker.scene.last.incomplete == missing, "wrong distinction between LUT and unreadable image");
      if (n == 4) {
#if defined(NR_NEXUS_DEV_CONTROL)
        Check(tracker.summary.auxiliary == 1 && tracker.summary.gaps == unsigned(missing)
              && (!missing || (tracker.summary.gap_pass == 2 && tracker.summary.gap_shader == 27)),
              "missing post-process diagnostics");
#endif
        return;
      }
      continue;
    }
    if (n == 4 && (fault == Fault::SWITCH_DISPLAY || fault == Fault::LATE_OVERWRITE
                   || fault == Fault::LATE_DUPLICATE || fault == Fault::LATE_UNKNOWN)) {
      Check(role.accepted, "regression requires a provisionally selected pass");
      tracker.Transfer(20, pass.outputs[0].id, Operation::Copy);
      if (fault == Fault::LATE_OVERWRITE) tracker.Transfer(20, 30, Operation::Copy);
      if (fault == Fault::LATE_DUPLICATE) {
        ++pass.index;
        pass.outputs[0] = Color(30);
        tracker.Record(&pass);
        tracker.Transfer(20, 30, Operation::Copy);
      }
      if (fault == Fault::LATE_UNKNOWN) tracker.scene.trace.Invalidate("unobserved_commands");
      Check(!tracker.Finish(fault == Fault::SWITCH_DISPLAY ? 21 : 20).confirmed,
            "a different final displayed picture inherited provisional fields");
      return;
    }
    if (n == 4 && fault == Fault::OUTSIDE_VIEWPORT) {
      Check(role.accepted && role.depth == UINT32_MAX && role.motion == 2,
            "a displaced depth viewport cannot invalidate separately traced motion");
      return;
    }
    if (n == 4 && fault != Fault::NONE) {
      Check(!role.accepted, "ambiguous, incomplete or changed graph reached consumer");
      return;
    }
    Check(role.accepted == (n >= 4 && n <= 7), "requires a stable uninterrupted displayed history");
    if (role.accepted) {
      Check(role.cut == (part && family == MotionFamily::eCreation), "Creation cut edges");
      Check(role.temporal && role.layout && role.color == 0 && role.depth == 1 && role.motion == 2
            && role.history == 3 && role.traced_history && role.output == (side ? 1u : 0u),
            "graph selected incorrect resources");
      Check(role.stretch == stretch && role.width == (stretch == Stretch::CORNER ? width / 2 : width)
            && role.height == (stretch == Stretch::CORNER ? height / 2 : height)
            && role.depth_draws == 18 && role.motion_draws == (stretch == Stretch::RESAMPLE ? 1 : 18),
            "wrong active area or usage");
      if (family == MotionFamily::eDunia) {
        Check(role.motion_previous == 4 && internal::MotionIdentity(pass) == std::array<uint64_t, 2>{2, 4},
              "alternating temporal vectors retain both resource generations");
      }
      if (n <= 6) Check(role.reversed == (n == 4), "the last full clear starts a new depth segment");
      else Check(!role.reversed.has_value(), "missing direction stays unknown");
    }
    if (stretch != Stretch::NONE) {
      Pass upscale{.frame = frame, .index = 2, .shader = {.reflected = true, .generation = 20},
                   .viewport = {.Width = float(WIDTH), .Height = float(HEIGHT)},
                   .input_count = 1, .output_count = 1, .draw = {.count = 3}};
      upscale.inputs[0] = Color(51);
      upscale.outputs[0] = Color(52);
      tracker.Record(&upscale);
      Check(upscale.graph.stretch_input == UINT32_MAX, "a different fullscreen draw cannot consume the held image");
      upscale.inputs[0] = pass.outputs[0];
      upscale.outputs[0] = Color(20);
      tracker.Record(&upscale);
      Check((upscale.graph.stretch_input == 0 && upscale.graph.stretch == stretch) == role.accepted,
            "only the draw reading this TAA receives its held image");
    } else {
      tracker.Transfer(20, pass.outputs[side ? 1 : 0].id, Operation::Copy);
    }
    const auto proof = tracker.Finish(n == 3 && fault == Fault::MISSING_OUTPUT ? 21 : 20);
    Check(proof.confirmed == role.accepted, "valid copied display lost its selected pass");
    if (proof.confirmed) {
      Check(proof.Matches(proof) && !tracker.Finish(21).confirmed, "display identity changed after close");
      auto other = proof;
      ++other.pass_index;
      Check(!proof.Matches(other), "pass identity");
      other = proof;
      ++other.shader_generation;
      Check(!proof.Matches(other), "shader generation");
      other = proof;
      ++other.output_id;
      Check(!proof.Matches(other), "output generation");
      other = proof;
      ++other.frame.sequence;
      Check(!proof.Matches(other), "application sequence");
    }
  }
}

void CheckMotionOnly(bool compute, bool sparse_depth) {
  discovery::Tracker tracker;
  discovery::Geometry geometry;
  geometry.colors[0] = Color(1);
  geometry.colors[1] = {.id = 2, .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_R16G16_FLOAT, .kind = Kind::MOTION};
  geometry.viewport = {.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
  if (sparse_depth) {
    geometry.depth = {.id = 3, .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_D32_FLOAT, .depth_stencil = true};
  }
  for (UINT n = 1; n <= 5; ++n) {
    Frame frame{n, 23, WIDTH, HEIGHT};
    tracker.Begin(frame);
    tracker.Draw(geometry, 1);
    Pass pass{.frame = frame, .index = 1, .compute = compute,
              .shader = {.threads = {8, 8, 1}, .textures = 7, .reflected = true, .generation = 10},
              .input_count = 3, .output_count = 1, .colors = 2, .motions = 1};
    if (compute) pass.groups = {WIDTH / 8, HEIGHT / 8, 1};
    pass.inputs[0] = geometry.colors[0];
    pass.inputs[1] = geometry.colors[1];
    pass.inputs[2] = Color(10 + (n + 1) % 2);
    pass.outputs[0] = Color(10 + n % 2);
    if (sparse_depth) {
      pass.shader.textures.set(3);
      auto& depth = pass.inputs[pass.input_count++];
      depth = geometry.depth;
      depth.format = DXGI_FORMAT_R32_FLOAT;
      depth.kind = Kind::DEPTH;
      ++pass.depths;
    }
    tracker.Record(&pass);
    const auto& role = pass.graph;
    Check(role.accepted == (n >= 4), "the motion vote is independent of the depth vote");
    if (role.accepted) {
      Check(role.depth == UINT32_MAX && !role.reversed && role.motion == 1 && role.history == 2
                && role.width == WIDTH && role.height == HEIGHT, "a motion vote cannot grant a depth slot");
    }
    const auto proof = tracker.Finish(n == 5 ? 30 : pass.outputs[0].id);
    Check(proof.confirmed == (n == 4), "motion still requires this frame's displayed output");
  }
}

enum class FeedbackCase { BORROWED, INDEPENDENT, OVERWRITTEN, FORMAT, REORDERED, RESIZED };

void CheckFeedback(bool compute, bool scaled, FeedbackCase scenario) {
  discovery::Tracker tracker;
  for (UINT n = 1; n <= 7; ++n) {
    const Frame frame{n, 1, WIDTH, HEIGHT};
    tracker.Begin(frame);
    const bool reduced = scaled || (scenario == FeedbackCase::RESIZED && n == 7);
    const UINT width = reduced ? WIDTH / 2 : WIDTH, height = reduced ? HEIGHT / 2 : HEIGHT;
    discovery::Geometry geometry;
    geometry.colors[0] = Color(1);
    geometry.colors[0].width = width;
    geometry.colors[0].height = height;
    geometry.colors[1] = {.id = 2, .width = width, .height = height, .format = DXGI_FORMAT_R16G16B16A16_UNORM,
                          .kind = Kind::MOTION};
    geometry.colors[2] = geometry.colors[0];
    geometry.colors[2].id = 4;
    geometry.depth = {.id = 3, .width = width, .height = height, .format = DXGI_FORMAT_D32_FLOAT, .depth_stencil = true};
    geometry.viewport = {.Width = float(width), .Height = float(height), .MaxDepth = 1};
    tracker.Draw(geometry, 18);
    Pass taa{.frame = frame, .index = 12, .compute = compute,
             .shader = {.threads = {8, 8, 1}, .reflected = true, .generation = 101},
             .input_count = 4, .output_count = 1};
    if (compute) taa.groups = {WIDTH / 8, HEIGHT / 8, 1};
    taa.inputs[0] = geometry.colors[0];
    taa.inputs[1] = geometry.depth;
    taa.inputs[1].format = DXGI_FORMAT_R32_FLOAT;
    taa.inputs[1].kind = Kind::DEPTH;
    taa.inputs[2] = geometry.colors[1];
    taa.inputs[3] = Color(10 + (n + 1) % 2);
    taa.outputs[0] = Color(10 + n % 2);
    Pass effect = taa;
    effect.index = 6;
    effect.compute = !compute;
    effect.shader.generation = 102;
    effect.groups = {WIDTH / 8, HEIGHT / 8, 1};
    effect.outputs[0] = Color(20 + n % 2);
    const bool independent = scenario == FeedbackCase::INDEPENDENT;
    effect.inputs[3] = Color((independent ? 20 : 30) + (n + 1) % 2);
    if (!independent) effect.inputs[effect.input_count++] = geometry.colors[2];
    if (n == 7 && scenario == FeedbackCase::FORMAT) effect.inputs[3].format = DXGI_FORMAT_R11G11B10_FLOAT;
    if (n == 7 && scenario == FeedbackCase::REORDERED) {
      tracker.Record(&taa);
      tracker.Record(&effect);
    } else {
      tracker.Record(&effect);
      tracker.Record(&taa);
    }
    tracker.Transfer(30 + n % 2, taa.outputs[0].id, Operation::Copy);
    if (n == 6 && scenario == FeedbackCase::OVERWRITTEN) tracker.Transfer(30 + n % 2, 4, Operation::Copy);
    // Both temporal results contribute to the displayed picture.
    Pass combine{.frame = frame, .index = 17, .shader = {.reflected = true, .generation = 103},
                 .input_count = 2, .output_count = 1};
    combine.inputs[0] = taa.outputs[0];
    combine.inputs[1] = effect.outputs[0];
    combine.outputs[0] = Color(99);
    tracker.Record(&combine);
    const auto proof = tracker.Finish(99);
    const bool unique = !independent && n >= 4 && (n < 7 || scenario == FeedbackCase::BORROWED);
    Check(!effect.graph.accepted && proof.confirmed == (unique && n >= 6),
          "borrowed history or independent pair misclassified");
    if (n < 2) continue;
    Check(tracker.scene.last.temporal == (unique ? 1u : 2u) && tracker.scene.last.others == unsigned(unique)
              && tracker.scene.last.pipeline == (unique ? 101u : 0u), "temporal evidence lifetime");
#if defined(NR_NEXUS_DEV_CONTROL)
    if (n == 6 && !independent) {
      const auto observations = tracker.summary.TemporalCandidates();
      Check(observations.size() == 2 && observations[0].at("previous_pass") == 12
                && observations[0].at("other") == true && observations[1].at("self_feedback") == true,
            "feedback diagnostic omitted the actual producer");
    }
#endif
  }
}

uint32_t callbacks = 0;
bool observed = false;
bool Observe(ID3D11DeviceContext*, const Pass& pass, const Resources& resources) noexcept {
  ++callbacks;
  observed = pass.compute && pass.shader.taa_srvs == 5 && pass.shader.generation && pass.graph.accepted
             && pass.graph.reversed == true && pass.graph.color == 0 && pass.graph.depth == 1
             && pass.graph.motion == 2 && pass.graph.history == 3 && pass.graph.output == 0
             && resources.inputs[0] && resources.inputs[1] && resources.inputs[2]
             && resources.inputs[3] && resources.outputs[0];
  return false;
}

void CheckAlternatives(ID3D11Device* device, ID3D11DeviceContext* context) {
  namespace policy = discovery::policy;
  const auto texture = [&](DXGI_FORMAT format, UINT bind) {
    D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                              .Format = format, .SampleDesc = {1, 0}, .BindFlags = bind};
    ComPtr<ID3D11Texture2D> result;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &result)), "candidate plane");
    return result;
  };
  const auto read = [&](const discovery::LiveField& field) {
    Check(field && field.image && field.surface.samples == 1, "candidate was saved");
    D3D11_TEXTURE2D_DESC desc{};
    field.image->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> copy;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &copy)), "readback surface");
    context->CopyResource(copy.Get(), field.image.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "candidate readback");
    const float value = *static_cast<const float*>(mapped.pData);
    context->Unmap(copy.Get(), 0);
    return value;
  };
  ComPtr<ID3D11Texture2D> z[2], m[2];
  ComPtr<ID3D11RenderTargetView> rt[2];
  ComPtr<ID3D11DepthStencilView> ds[2];
  discovery::Geometry draws[2];
  for (UINT i = 0; i < 2; ++i) {
    z[i] = texture(DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL);
    m[i] = texture(DXGI_FORMAT_R32G32_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    Check(SUCCEEDED(device->CreateRenderTargetView(m[i].Get(), nullptr, &rt[i]))
          && SUCCEEDED(device->CreateDepthStencilView(z[i].Get(), nullptr, &ds[i])), "candidate targets");
    auto& draw = draws[i];
    draw.depth = {.id = internal::SurfaceId(z[i].Get()), .width = WIDTH, .height = HEIGHT,
                  .format = DXGI_FORMAT_D32_FLOAT, .storage = DXGI_FORMAT_D32_FLOAT, .depth_stencil = true};
    draw.colors[0] = {.id = internal::SurfaceId(m[i].Get()), .width = WIDTH, .height = HEIGHT,
                      .format = DXGI_FORMAT_R32G32_FLOAT, .storage = DXGI_FORMAT_R32G32_FLOAT, .kind = Kind::MOTION};
    draw.viewport = {.Width = WIDTH, .Height = HEIGHT, .MaxDepth = 1};
    draw.depth_writable = true;
    draw.depth_reversed = i != 0;
  }
  discovery::Tracker tracker;
  for (UINT n = 1; n <= 3; ++n) {
    tracker.Begin({n, 17, WIDTH, HEIGHT}, true, false, true);
    for (UINT i = 0; i < 2; ++i) {
      const auto& draw = draws[i];
      const float color[] = {float(10 * n + i), 1, 0, 0};
      context->ClearRenderTargetView(rt[i].Get(), color);
      context->ClearDepthStencilView(ds[i].Get(), D3D11_CLEAR_DEPTH, float(2 * n + i) / 8, 0);
      tracker.BindDepth(draw.depth, z[i]);
      tracker.velocity.Bind(draw.colors[0], m[i]);
      tracker.Draw(draw, policy::kMinSceneDraws + 2 - i);
      if (n == 3) continue;
      const float empty[4]{};
      tracker.velocity.Overwrite(context, draw.colors[0].id);
      tracker.Transfer(draw.colors[0].id, 0, Operation::Clear);
      tracker.EndDepth(context, draw.depth.id, empty, false, nullptr);
      tracker.Transfer(draw.depth.id, 0, Operation::Clear, empty);
      context->ClearRenderTargetView(rt[i].Get(), empty);
      context->ClearDepthStencilView(ds[i].Get(), D3D11_CLEAR_DEPTH, 0, 0);
    }
    tracker.scene.trace.Invalidate("opaque_post");
    const auto result = tracker.Finish(10001, context);
    const auto i = n == 3 ? 1 : 0;
    Check(result.motion == draws[i].colors[0].id && result.independent_depth == draws[i].depth.id,
          "independent primary choices and auditor promotion");
    const auto live = tracker.velocity.Field(context, result.motion);
    if (n == 1) {
      Check(!live && result.other_motion, "learn velocity even when every frame ends in a clear");
      continue;
    }
    Check(read(live) == float(10 * n + i) && (live.image == m[i]) == (n != 2), "only save M across an overwrite");
    if (n == 2) {
      Check(result.other_motion == draws[1].colors[0].id && result.other_depth == draws[1].depth.id,
            "both alternatives survive a clear on the same frame");
      const auto main = tracker.SelectedDepth().Field(result.independent_depth);
      const auto other = tracker.probe_depth->Field(result.other_depth);
      Check(read(main) == .5f && read(other) == .625f && main.reversed == false && other.reversed == true,
            "depth snapshots retain their own values and original Z directions");
      Check(read(tracker.velocity.Field(context, result.other_motion)) == 21.f, "other velocity did not alias the main");
      tracker.scene.feedback.Observe(result.other_motion, true, n);
      tracker.scene.feedback.Depth(result.other_depth, n);
      tracker.depth_source.Expect(result.other_depth);
    }
    if (n == 3) Check(!result.other_motion && !tracker.next_depth, "proof suspends probe capture");
  }
  tracker.Begin({4, 17, WIDTH, HEIGHT}, false, false, true);
  {
    ComPtr<ID3D11DeviceContext> deferred;
    ComPtr<ID3D11CommandList> list;
    Check(SUCCEEDED(device->CreateDeferredContext(0, &deferred)), "velocity recorder");
    discovery::DepthList recording, finished;
    recording.frame = tracker.frame;
    recording.vectors = true;
    recording.selection[0].key = tracker.velocity.main;
    deferred->OMSetRenderTargets(1, rt[1].GetAddressOf(), nullptr);
    deferred->RSSetViewports(1, &draws[1].viewport);
    const float before[]{41.f, 1, 0, 0}, after[4]{};
    deferred->ClearRenderTargetView(rt[1].Get(), before);
    recording.Draw(deferred.Get());
    recording.Transfer(deferred.Get(), draws[1].colors[0].id, 0, Operation::Clear);
    deferred->ClearRenderTargetView(rt[1].Get(), after);
    Check(SUCCEEDED(deferred->FinishCommandList(FALSE, &list)), "finish velocity list");
    recording.Finish(finished);
    finished.Replay(context, tracker);
    context->ExecuteCommandList(list.Get(), TRUE);
    const auto result = tracker.Finish(10001, context);
    Check(read(tracker.velocity.Field(context, result.motion)) == 41.f, "read after the recorded draw, before its clear");
  }
  tracker.Begin({5, 17, WIDTH, HEIGHT});
  Check(!discovery::DepthList::allocated.load() && !tracker.velocity.Field(context, draws[1].colors[0].id)
        && !tracker.probe_depth, "stop releases both probes and the recorded image");
}

void Warp() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                                   nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "WARP");
  ComPtr<ID3D11InfoQueue> info;
  Check(SUCCEEDED(device.As(&info)), "debug info");
  CheckAlternatives(device.Get(), context.Get());
  {
    D3D11_TEXTURE3D_DESC desc{.Width = 16, .Height = 16, .Depth = 16, .MipLevels = 1,
                              .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture3D> lut;
    ComPtr<ID3D11ShaderResourceView> view;
    Check(SUCCEEDED(device->CreateTexture3D(&desc, nullptr, &lut))
          && SUCCEEDED(device->CreateShaderResourceView(lut.Get(), nullptr, &view)), "volume LUT");
    discovery::ViewReader reader;
    Surface ignored;
    Check(!reader.Read<D3D11_SHADER_RESOURCE_VIEW_DESC>(view.Get(), D3D11_SRV_DIMENSION_TEXTURE2D, {}, 2, &ignored)
          && reader.auxiliary == 1 && !ignored.id, "volume LUT treated as a missing scene image");
  }
  constexpr char source[] = R"(
Texture2D<float4> scene : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float2> motion : register(t2);
Texture2D<float4> history : register(t3);
Texture2D<float4> exposure : register(t4);
RWTexture2D<float4> target : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 p : SV_DispatchThreadID) {
  target[p.xy] = scene[p.xy] + depth[p.xy] + motion[p.xy].xyxy + history[p.xy] + exposure[uint2(0,0)];
}
)";
  ComPtr<ID3DBlob> code;
  Check(SUCCEEDED(D3DCompile(source, sizeof(source), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, nullptr)),
        "compile");
  ComPtr<ID3D11ComputeShader> shader;
  Check(SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)), "shader");
  internal::TagShader(shader.Get(), code->GetBufferPointer(), code->GetBufferSize(), true);
  ComPtr<ID3D11Texture2D> images[6];
  ComPtr<ID3D11ShaderResourceView> views[6];
  ComPtr<ID3D11UnorderedAccessView> outputs[2];
  ComPtr<ID3D11RenderTargetView> targets[2];
  ComPtr<ID3D11DepthStencilView> depth;
  for (UINT i = 0; i < 6; ++i) {
    const auto format = i == 1 ? DXGI_FORMAT_R32_TYPELESS : i == 2 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
    const UINT flags = i == 1 ? D3D11_BIND_DEPTH_STENCIL : i < 3 ? D3D11_BIND_RENDER_TARGET : D3D11_BIND_UNORDERED_ACCESS;
    D3D11_TEXTURE2D_DESC desc{.Width = i == 5 ? 1u : WIDTH, .Height = i == 5 ? 1u : HEIGHT, .MipLevels = 1,
                              .ArraySize = 1, .Format = format, .SampleDesc = {.Count = 1},
                              .BindFlags = D3D11_BIND_SHADER_RESOURCE | flags};
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &images[i])), "texture");
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{.Format = i == 1 ? DXGI_FORMAT_R32_FLOAT : format,
                                        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {0, 1}};
    Check(SUCCEEDED(device->CreateShaderResourceView(images[i].Get(), &srv, &views[i])), "SRV");
    if (i == 1) {
      D3D11_DEPTH_STENCIL_VIEW_DESC dsv{.Format = DXGI_FORMAT_D32_FLOAT, .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
      Check(SUCCEEDED(device->CreateDepthStencilView(images[i].Get(), &dsv, &depth)), "DSV");
    } else if (i < 3) {
      Check(SUCCEEDED(device->CreateRenderTargetView(images[i].Get(), nullptr, &targets[i / 2])), "RTV");
    } else if (i < 5) {
      Check(SUCCEEDED(device->CreateUnorderedAccessView(images[i].Get(), nullptr, &outputs[i - 3])), "UAV");
    }
  }
  const uint32_t sentinel = 0xa51de173;
  Check(SUCCEEDED(views[5]->SetPrivateData(discovery::ViewReader::KEY, sizeof(sentinel), &sentinel)), "sentinel");
  const auto crc = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(code->GetBufferPointer()), code->GetBufferSize());
  const float clear = 0;
  auto& graph = discovery::window;
  using Command = discovery::api::indirect_command;
  const auto run_pass = [&](UINT n, bool indirect = false) {
    context->ClearState();
    const auto target_queries = graph.target_queries;
    const auto viewport_queries = graph.viewport_queries;
    ID3D11RenderTargetView* colors[] = {targets[0].Get(), targets[1].Get()};
    context->OMSetRenderTargets(2, colors, depth.Get());
    context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH, clear, 0);
    discovery::Transfer(context.Get(), images[1].Get(), nullptr, Operation::Clear, &clear);
    const D3D11_VIEWPORT viewport{.Width = WIDTH, .Height = HEIGHT, .MaxDepth = 1};
    context->RSSetViewports(1, &viewport);
    // Simulate the two ReShade invalidations separately. Each previously
    // forced both native getters even though only one state changed.
    for (UINT i = 0; i < 18; ++i) {
      if (i == 6) {
        context->OMSetRenderTargets(2, colors, depth.Get());
        graph.dirty.fetch_or(discovery::Window::TARGETS);
      }
      if (i == 12) {
        context->RSSetViewports(1, &viewport);
        graph.dirty.fetch_or(discovery::Window::VIEWPORT);
      }
      if (i < 2) {
        Check(!discovery::Indirect(context.Get(), i ? Command::draw_indexed : Command::draw) && graph.draws == i + 1,
              "indirect geometry was suppressed or not counted");
      } else {
        discovery::GeometryDraw(context.Get());
      }
    }
    Check(graph.target_queries - target_queries == 2 && graph.viewport_queries - viewport_queries == 2,
          "redundant geometry state queries");
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->CSSetShader(shader.Get(), nullptr, 0);
    ID3D11ShaderResourceView* inputs[] = {views[0].Get(), views[1].Get(), views[2].Get(), views[3 + (n + 1) % 2].Get(),
                                         views[5].Get()};
    context->CSSetShaderResources(0, 5, inputs);
    context->CSSetUnorderedAccessViews(0, 1, outputs[n % 2].GetAddressOf(), nullptr);
    if (indirect) {
      const auto probes = graph.probes;
      const auto calls = callbacks;
      Check(!discovery::Indirect(context.Get(), Command::dispatch), "indirect dispatch suppressed");
      const auto& trace = graph.tracker->scene.trace;
      Check(!trace.Incomplete() && trace.Size() && trace.At(trace.Size() - 1).kind == Operation::Compute
            && !trace.At(trace.Size() - 1).temporal && trace.At(trace.Size() - 1).reads == 5
            && trace.At(trace.Size() - 1).writes == 1 && graph.probes == probes && callbacks == calls,
            "unknown dispatch coverage lost bindings or reached TAA");
      return;
    }
    Check(!internal::Observe(context.Get(), true, {WIDTH / 8, HEIGHT / 8, 1}), "passive graph suppressed a dispatch");
    context->Dispatch(WIDTH / 8, HEIGHT / 8, 1);
  };
  SetObserver(&Observe, 0x12345678, 0x87654321, true);
  OnPresent(context.Get(), 0, WIDTH, HEIGHT, true, 7, images[3].Get(), true);
  for (UINT n = 1; n <= 69; ++n) {
    const auto before = graph.reader.hits;
    run_pass(n);
    Check(callbacks == (n <= 3 ? 0 : n - 3) && (n <= 3 || observed), "WARP bindings or history");
    if (n <= 4 || n == 68) Check(graph.reader.hits == before, "learning and periodic full verification");
    if (n == 7 || n == 69) Check(graph.reader.hits - before == 11, "warm view metadata or alternate histories not reused");
    auto* displayed = images[3 + n % 2].Get();
    const auto finishes = graph.finishes;
    Check(!FinishGraph(context.Get(), n, 8, WIDTH, HEIGHT, displayed).confirmed && graph.finishes == finishes,
          "wrong epoch closed the active graph");
    const auto proof = FinishGraph(context.Get(), n, 7, WIDTH, HEIGHT, displayed);
    Check(proof.confirmed == (n >= 4) && graph.finishes == finishes + 1, "close current application before read");
    OnPresent(context.Get(), n, WIDTH, HEIGHT, true, 7, displayed, true);
    Check(graph.finishes == finishes + 1, "opening the next frame finished the previous graph twice");
  }
  UINT saved = 0, bytes = sizeof(saved);
  Check(SUCCEEDED(views[5]->GetPrivateData(discovery::ViewReader::KEY, &bytes, &saved)) && saved == sentinel,
        "overwrote existing private data");
  OnPresent(context.Get(), 70, WIDTH, HEIGHT, true, 7, images[3].Get(), false);
  Check(!graph.tracker && !graph.reader.reuse && !internal::active_draws, "consumer disabled discovery");

  // A matching CRC still reaches the direct consumer immediately. If its view
  // data cannot be decoded, the graph must keep learning in parallel.
  callbacks = 0;
  SetObserver(&Observe, crc, 0, true);
  OnPresent(context.Get(), 0, WIDTH, HEIGHT, true, 7, images[3].Get(), true);
  for (UINT n = 1; n <= 5; ++n) {
    run_pass(n);
    Check(callbacks == n && observed == (n >= 4), "a rejected direct shader suppressed graph acquisition");
    OnPresent(context.Get(), n, WIDTH, HEIGHT, true, 7, images[3 + n % 2].Get(), true);
  }
  run_pass(6, true);
  Check(!discovery::Indirect(context.Get(), Command::unknown) && graph.tracker->scene.trace.Incomplete(),
        "unknown command accepted");
  OnPresent(context.Get(), 6, WIDTH, HEIGHT, true, 8, images[3].Get(), true);
  Check(graph.tracker && !graph.tracker->scene.Layout() && !graph.reader.reuse, "epoch retained previous layout");
  for (UINT n = 7; n <= 14; ++n) {
    if (n == 8) discovery::NoteCommand(context.Get(), Command::unknown, true);
    if (n <= 8) run_pass(n);
    if (n == 8) Check(graph.tracker->scene.trace.Incomplete(), "unobserved command list accepted");
    OnPresent(context.Get(), n, WIDTH, HEIGHT, true, 8, images[3 + n % 2].Get(), true);
  }
  Check(!internal::active_draws && !discovery::window.active && !discovery::window.tracker, "unbounded acquisition");
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto status = GraphStatus();
  const auto& last = status.at("last_probe");
  Check(!status.at("active") && status.at("commands").at("secondary") == 1 && status.at("probes") > 1
        && status.at("commands").at("draw") > 1 && status.at("commands").at("draw_indexed") > 1
        && status.at("commands").at("dispatch") == 1 && status.at("commands").at("other") == 1
        && last.at("epoch") == 8 && last.at("sequence") == 8 && last.at("stage") == "cs" && last.at("shader") == crc
        && last.at("probes") == 1 && last.at("first_command") == "secondary" && last.at("before_probe")
        && last.at("commands").at("secondary") == 1 && last.at("commands").at("draw") == 1
        && last.at("commands").at("dispatch") == 0 && last.at("reason") == "unobserved_commands"
        && last.at("incomplete") && !last.at("accepted") && !last.at("confirmed"),
        "lost the last failed probe or mixed its counters with another frame");
#endif
  for (UINT n = 15; n <= 70; ++n) OnPresent(context.Get(), n, WIDTH, HEIGHT, true, 8, images[3].Get(), true);
  Check(internal::active_draws && discovery::window.active == context.Get(), "no retry after cooldown");
  OnPresent(context.Get(), 71, WIDTH, HEIGHT, false, 8, images[3].Get(), true);
  Check(!internal::active_draws && !discovery::window.active && !internal::active_context, "disabled observer remained active");
  SetObserver(nullptr);
  Reset();
  for (uint64_t i = 0; i < info->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    info->GetMessage(i, nullptr, &size);
    std::vector<std::byte> storage(size);
    auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
    Check(SUCCEEDED(info->GetMessage(i, message, &size)), "debug message");
    Check(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING, message->pDescription);
  }
}
}  // namespace

int main() {
  try {
    for (bool compute : {true, false}) {
      CheckMotionOnly(compute, false);
      CheckMotionOnly(compute, true);
      CheckFeedback(compute, false, FeedbackCase::BORROWED);
      CheckFeedback(compute, false, FeedbackCase::INDEPENDENT);
      Replay(compute, false);
      Replay(compute, true);
      Replay(compute, false, Fault::NONE, MotionFamily::eNone, false, true);
      Replay(compute, false, Fault::AUXILIARY);
      Replay(compute, false, Fault::LOST_IMAGE);
      for (auto fault : {Fault::SWITCH_DISPLAY, Fault::LATE_OVERWRITE, Fault::LATE_DUPLICATE, Fault::LATE_UNKNOWN}) {
        Replay(compute, false, fault);
      }
    }
    Replay(false, false, Fault::NONE, MotionFamily::eCreation);
    Replay(false, false, Fault::NONE, MotionFamily::eCreation, true);
    Replay(false, false, Fault::NONE, MotionFamily::eDunia, true);
    Replay(false, true, Fault::NONE, MotionFamily::eDunia, true, false, Stretch::RESAMPLE);
    Replay(false, false, Fault::NONE, MotionFamily::eCreation, true, false, Stretch::CORNER);
    for (auto fault : {Fault::NONE, Fault::REPLACED_PARTNER, Fault::OVERWRITTEN_PARTNER}) {
      Replay(false, false, fault, MotionFamily::eDunia);
    }
    CheckFeedback(true, true, FeedbackCase::BORROWED);
    for (auto scenario : {FeedbackCase::OVERWRITTEN, FeedbackCase::FORMAT, FeedbackCase::REORDERED, FeedbackCase::RESIZED}) {
      CheckFeedback(true, false, scenario);
    }
    for (auto fault : {Fault::AMBIGUOUS_MOTION, Fault::MISSING_OUTPUT, Fault::CLIPPED, Fault::OUTSIDE_VIEWPORT,
                       Fault::UNSIZED_GROUP, Fault::CHANGED_SHADER}) {
      Replay(true, true, fault);
    }
    Warp();
    std::cout << "PASS DX11 scene graph compute and pixel selection\n";
#if defined(NR_NEXUS_DEV_CONTROL)
    std::cout << "PASS scene-graph-dx11 dev=1\n";
#else
    std::cout << "PASS scene-graph-dx11 dev=0\n";
#endif
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
