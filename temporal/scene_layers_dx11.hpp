/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside internal::scene_layers. Observations belong to the
// immediate context, while each swap buffer keeps its own drawing order.
namespace dx11 {
struct __declspec(uuid("eca0c425-87d7-4128-b6cc-ffe982ba64ac")) Bound {
  std::weak_ptr<Output> output;
  uint64_t target = 0;
};

inline std::mutex mutex;
inline std::unordered_map<uint64_t, std::weak_ptr<Output>> watched;
inline std::atomic_bool active = false;

inline bool Observing(api::command_list* list) {
  return active.load(std::memory_order_acquire) && scene_feed::Enabled()
      && list->get_device()->get_api() == api::device_api::d3d11;
}

inline rules::Sample CameraLayer(ID3D11Texture2D* image, uint64_t layout) noexcept {
  if (!image || !layout) return {};
  D3D11_TEXTURE2D_DESC desc{};
  image->GetDesc(&desc);
  return {.layout = layout, .format = static_cast<uint32_t>(desc.Format), .method = rules::Method::SCENE};
}

struct Watch {
  std::vector<std::shared_ptr<Output>> buffers;
  database::Route route = database::Route::PROCESS;
  rules::Sample rule;

  ~Watch() {
    std::lock_guard lock(mutex);
    for (const auto& item : buffers) {
      std::erase_if(watched, [&](const auto& entry) { return entry.second.lock() == item; });
    }
    active.store(!watched.empty(), std::memory_order_release);
  }

  ComPtr<ID3D11Texture2D> Take(ID3D11DeviceContext* context, uint64_t color, bool* nothing_over = nullptr) {
    rule = {};
    if (nothing_over) *nothing_over = false;
    for (const auto& item : buffers) {
      if (item->buffer != color) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool offscreen = item->offscreen.clean;
#endif
      const bool kept = item->Finish(context);
      if (kept) rule = item->rule;
      item->rule = {};
      if (nothing_over) {
        *nothing_over = !kept && item->NothingOver();
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool enabled = temporal_backend::xefg_stage_timing::Enabled();
      const auto& observed = item->observation;
      if (enabled && observed.enabled) {
        char passes[2][1792]{};
        for (size_t i = 0; i < observed.passes.size(); ++i) {
          const auto& pass = observed.passes[i];
          if (!pass.vertices) continue;
          auto& text = passes[i];
          auto used = std::snprintf(text, sizeof(text),
              "vertices=%u instances=%u target=%llu rtv=%u inspected=%u ps=%llu crc=%08x reflected=%u several=%u source=%llu joined=%llu slots=%u",
              pass.vertices, pass.instances, static_cast<unsigned long long>(pass.target), unsigned(pass.format),
              unsigned(pass.inspected), static_cast<unsigned long long>(pass.pixel), pass.crc, unsigned(pass.reflected),
              unsigned(pass.several), static_cast<unsigned long long>(pass.source),
              static_cast<unsigned long long>(pass.layer), pass.count);
          for (const auto& input : pass.inputs) {
            if (!input.read.id || used < 0 || static_cast<size_t>(used) >= sizeof(text)) break;
            const auto& tracked = input.tracked;
            const auto& joined = input.joined;
            const auto& clear = joined.clear.color;
            const auto added = std::snprintf(text + used, sizeof(text) - static_cast<size_t>(used),
                " | t%u id=%llu size=%ux%u fmt=%u srv=%u accepted=%u tracked=%u drawn=%u scene=%u over=%u saved=%u"
                " candidate=%u clear=%u transparent=%u black=%u laid=%u solid=%u filled=%u score=%u",
                input.slot, static_cast<unsigned long long>(input.read.id), input.read.width, input.read.height,
                unsigned(input.read.format), unsigned(input.view), unsigned(input.accepted), unsigned(tracked.id != 0),
                unsigned(tracked.drawn), unsigned(tracked.scene), tracked.over, unsigned(tracked.saved),
                unsigned(joined.id != 0), unsigned(joined.draws.cleared), unsigned(joined.draws.cleared && clear[3] == 0),
                unsigned(joined.draws.cleared && clear[0] == 0 && clear[1] == 0 && clear[2] == 0),
                joined.draws.laid, joined.draws.solid, joined.draws.filled, joined.next_score);
            if (added < 0) break;
            used += added;
          }
        }
        TraceLoggingWrite(temporal_backend::xefg_stage_timing::Provider(), "SceneLayerDx11Take", TraceLoggingLevel(5),
            TraceLoggingUInt64(color, "ApplicationColor"), TraceLoggingUInt32(item->shape.Format, "ApplicationFormat"),
            TraceLoggingUInt64(observed.first_target, "FirstTarget"), TraceLoggingUInt32(observed.first_format, "FirstViewFormat"),
            TraceLoggingUInt32(observed.binds, "Binds"), TraceLoggingUInt32(observed.opaque, "Opaque"),
            TraceLoggingUInt32(observed.partial, "PartialViewport"), TraceLoggingUInt32(observed.alpha, "Alpha"),
            TraceLoggingUInt32(observed.unknown, "Unknown"), TraceLoggingUInt32(observed.copies, "Copies"),
            TraceLoggingUInt32(observed.clears, "Clears"), TraceLoggingUInt32(observed.attempts, "SaveAttempts"),
            TraceLoggingUInt64(observed.target, "SaveTarget"), TraceLoggingUInt32(observed.view_format, "SaveViewFormat"),
            TraceLoggingUInt32(observed.texture.Format, "SaveFormat"), TraceLoggingUInt32(observed.texture.Width, "SaveWidth"),
            TraceLoggingUInt32(observed.texture.Height, "SaveHeight"), TraceLoggingUInt32(observed.saved, "Saved"),
            TraceLoggingBool(observed.proxy_saved, "ProxySaved"), TraceLoggingUInt64(observed.proxy_input, "ProxyInput"),
            TraceLoggingBool(observed.proxy_rendered, "ProxyRendered"),
            TraceLoggingBool(offscreen, "OffscreenClean"),
            TraceLoggingString(passes[0], "Opaque1"), TraceLoggingString(passes[1], "Opaque2"),
            TraceLoggingUInt32(item->overlay.draws, "FinalDraws"), TraceLoggingBool(!kept && item->NothingOver(), "Quiet"),
            TraceLoggingUInt64(kept ? reinterpret_cast<uintptr_t>(item->before.Get()) : 0, "BeforeUi"));
      }
      item->observation = {.enabled = enabled};
#endif
      item->overlay.Clear();
      item->layered = false;
      if (kept) return item->before;
      return {};
    }
    auto item = std::make_shared<Output>();
    item->buffer = color;
    item->offscreen.joined.route = route;
    reinterpret_cast<ID3D11Texture2D*>(static_cast<uintptr_t>(color))->GetDesc(&item->shape);
    buffers.emplace_back(item);
    std::lock_guard lock(mutex);
    watched[color] = item;
    active.store(true, std::memory_order_release);
    return {};
  }
};

inline std::shared_ptr<Output> Find(uint64_t buffer) {
  std::lock_guard lock(mutex);
  const auto it = watched.find(buffer);
  return it == watched.end() ? nullptr : it->second.lock();
}

// Share the existing binding lookup for both forms of offscreen input.
// A direct swap buffer always keeps its own owner.
inline void Publish(const std::shared_ptr<Output>& output) {
  auto& tracker = output->offscreen;
  if (!tracker.changed && !tracker.joined.changed) return;
  std::lock_guard lock(mutex);
  const auto owner = watched.find(output->buffer);
  if (owner == watched.end() || owner->second.lock() != output) return;
  std::erase_if(watched, [&](const auto& entry) {
    const auto id = static_cast<uintptr_t>(entry.first);
    return entry.first != output->buffer && entry.second.lock() == output && !tracker.Find(id) && !tracker.joined.Find(id);
  });
  try {
    for (const auto& one : tracker.tracked) {
      if (one.id) watched.try_emplace(one.id, output);
    }
    for (const auto& one : tracker.joined.inputs) {
      if (one.id) watched.try_emplace(one.id, output);
    }
    tracker.changed = tracker.joined.changed = false;
  } catch (const std::bad_alloc&) {
    // Retry after the next observed draw without losing existing entries.
  }
}

inline void Bind(api::command_list* list, uint32_t count, const api::resource_view* colors) {
  auto* state = list->get_private_data<Bound>();
  if (state) state->output.reset();
  if (count != 1 || !colors || !colors->handle) return;
  const auto id = list->get_device()->get_resource_from_view(*colors).handle;
  auto target = Find(id);
  if (!target) return;
  if (!state) state = list->create_private_data<Bound>();
#if defined(NR_NEXUS_DEV_CONTROL)
  if (id == target->buffer && reinterpret_cast<ID3D11DeviceContext*>(list->get_native())->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
      && target->observation.enabled) {
    ++target->observation.binds;
  }
#endif
  state->output = target;
  state->target = id;
}

inline void Draw(api::command_list* list, const auto& record) {
  auto* bound = list->get_private_data<Bound>();
  if (!bound) return;
  auto output = bound->output.lock();
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  record(context, output.get(), bound->target);
  Publish(output);
}

struct DrawShader {
  scene_feed::dx11::Shader shader{};
  uintptr_t id = 0;

  void Inspect(ID3D11DeviceContext* context) {
    ComPtr<ID3D11PixelShader> pixel;
    context->PSGetShader(&pixel, nullptr, nullptr);
    id = reinterpret_cast<uintptr_t>(pixel.Get());
    UINT bytes = sizeof(shader);
    if (!pixel || FAILED(pixel->GetPrivateData(scene_feed::dx11::internal::SHADER_KEY, &bytes, &shader))
        || bytes != sizeof(shader)) {
      shader = {};
    }
  }
};

inline Picture ReadPicture(ID3D11DeviceContext* context, const Output& output, JoinedLayers* joined = nullptr,
                           const DrawShader* observed = nullptr
#if defined(NR_NEXUS_DEV_CONTROL)
                           , PictureProbe* probe = nullptr
#endif
) {
  DrawShader pixel;
  if (!observed) {
    pixel.Inspect(context);
    observed = &pixel;
  }
  const auto& shader = observed->shader;
  const bool known = shader.reflected;
  if (joined) {
    joined->shader = shader.crc32;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) {
    probe->inspected = true;
    probe->pixel = observed->id;
    probe->crc = shader.crc32;
    probe->reflected = known;
    return PictureRead(context, output.shape.Width, output.shape.Height, known ? &shader.textures : nullptr, joined, probe);
  }
#endif
  return PictureRead(context, output.shape.Width, output.shape.Height, known ? &shader.textures : nullptr, joined);
}

inline void ObserveDraw(ID3D11DeviceContext* context, Output* output, uint64_t target,
                        const scene_feed::dx11::Draw& draw, UINT instances) {
  if (!draw.count || !instances) return;
  DrawShader pixel;
  const bool inspect = database::program::BeforeHudDX11();
  if (inspect) {
    pixel.Inspect(context);
    if (const auto program = database::program::Read(pixel.shader.program)) {
      const auto& before = program->Get(database::Field::HUDLESS);
      if (before.Direct() && before.method == "shader.rtv" && before.value == "rtv-before" && !before.slot) {
        // The shader identifies a composition boundary even if its source
        // is multisampled or its triangle is not a conventional UI quad.
        ComPtr<ID3D11RenderTargetView> view;
        ComPtr<ID3D11Resource> resource;
        context->OMGetRenderTargets(1, &view, nullptr);
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        if (view) {
          view->GetDesc(&desc);
          view->GetResource(&resource);
        }
        if (resource && reinterpret_cast<uintptr_t>(resource.Get()) == target && before.Fits(desc.Format)
            && desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && !desc.Texture2D.MipSlice) {
          if (target == output->buffer) {
            if (output->rule.method == rules::Method::PROGRAM && output->overlay.Complete(static_cast<uintptr_t>(target))) return;
            if (output->EnsureBefore(context)) {
              output->Replaced();
              CopyWhole(context, output->before.Get(), resource.Get());
              output->overlay.Scene(static_cast<uintptr_t>(target));
              output->overlay.draws = 1;
              output->overlay.saved = true;
              output->rule = {.layout = program->layout, .format = static_cast<uint32_t>(desc.Format),
                              .method = rules::Method::PROGRAM};
              return;
            }
          } else if (auto* image = output->offscreen.Find(static_cast<uintptr_t>(target)); image && !output->redirected) {
            if (output->offscreen.program_layout && image->Kept()) return;
            if (output->replay.Save(context, resource.Get())) {
              output->offscreen.InvalidateCopy();
              image->Draw(true);
              image->Draw(false);
              image->saved = true;
              output->offscreen.program_layout = program->layout;
              return;
            }
          }
        }
      }
    }
  }
  if (target == output->buffer) {
    Observe(context, output, draw.count, instances, [&] {
#if defined(NR_NEXUS_DEV_CONTROL)
      auto& observed = output->observation;
      auto* pass = observed.enabled && observed.opaque && observed.opaque <= observed.passes.size()
          ? &observed.passes[observed.opaque - 1] : nullptr;
      const auto picture = ReadPicture(context, *output, &output->offscreen.joined, inspect ? &pixel : nullptr, pass);
      if (pass) {
        pass->source = picture.source;
        pass->layer = picture.layer ? picture.layer->id : 0;
        pass->several = picture.several;
        for (auto& input : pass->inputs) {
          if (!input.read.id) break;
          if (auto* tracked = output->offscreen.Find(input.read.id)) input.tracked = *tracked;
          if (auto* joined = output->offscreen.joined.Find(input.read.id)) input.joined = *joined;
        }
      }
#else
      const auto picture = ReadPicture(context, *output, &output->offscreen.joined, inspect ? &pixel : nullptr);
#endif
      output->LastDraw(context, picture, [&] {
        if (draw.indexed) {
          context->DrawIndexedInstanced(draw.count, instances, draw.first, draw.base_vertex, draw.instance);
        } else {
          context->DrawInstanced(draw.count, instances, draw.first, draw.instance);
        }
      });
    });
    return;
  }
  auto* one = output->offscreen.Find(static_cast<uintptr_t>(target));
  auto* joined = output->offscreen.joined.Find(static_cast<uintptr_t>(target));
  if (!one && !joined) return;
  const bool shaped = instances == 1 && (draw.count == 3 || draw.count == 4 || draw.count == 6);
  if (!joined && !shaped && (!one->scene || one->over)) {
    one->Draw(false);
    return;
  }
  bool colourless = false;
  const auto kind = Kind(context, &colourless);
  if (colourless) return;
  ComPtr<ID3D11RenderTargetView> view;
  ComPtr<ID3D11Resource> resource;
  ComPtr<ID3D11DepthStencilView> depth;
  context->OMGetRenderTargets(1, &view, joined ? depth.GetAddressOf() : nullptr);
  if (view) view->GetResource(&resource);
  if (!resource || reinterpret_cast<uintptr_t>(resource.Get()) != target) {
    if (joined) joined->Reset();
    return;
  }
  bool whole = false;
  if (shaped && kind == layers::Draw::Opaque) {
    ComPtr<ID3D11Texture2D> image;
    if (FAILED(resource.As(&image))) return;
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    D3D11_VIEWPORT viewport{};
    UINT count = 1;
    context->RSGetViewports(&count, &viewport);
    whole = count == 1 && layers::Full(viewport, desc.Width, desc.Height);
  }
  if (joined) {
    bool tested = false;
    if (depth) {
      ComPtr<ID3D11DepthStencilState> state;
      context->OMGetDepthStencilState(&state, nullptr);
      D3D11_DEPTH_STENCIL_DESC desc{};
      if (state) state->GetDesc(&desc);
      tested = !state || (desc.DepthEnable && desc.DepthFunc != D3D11_COMPARISON_ALWAYS);
    }
    if (tested) {
      ++joined->draws.solid;
    } else if (kind == layers::Draw::Alpha) {
      ++joined->draws.laid;
    } else if (whole) {
      ++joined->draws.filled;
    }
    if (!one) return;
  }
  bool scene = false;
  if (whole) {
    const auto picture = ReadPicture(context, *output, nullptr, inspect ? &pixel : nullptr);
    if (picture.several) {
      one->Clear();
      one->drawn = true;
      return;
    }
    scene = picture.source && picture.source != one->id;
  }
  if (output->redirected) {
    one->Draw(scene);
    return;
  }
  output->offscreen.Draw(context, *one, scene, resource.Get(), output->replay);
}

inline void Clear(api::command_list* list, api::resource_view view, const float* color, uint32_t rects) {
  const auto target = list->get_device()->get_resource_from_view(view).handle;
  const auto output = Find(target);
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  if (target == output->buffer) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (output->observation.enabled) {
      ++output->observation.clears;
    }
#endif
    output->Replaced();
    output->overlay.Clear();
    return;
  }
  if (auto* joined = output->offscreen.joined.Find(static_cast<uintptr_t>(target))) {
    const auto format = static_cast<DXGI_FORMAT>(list->get_device()->get_resource_view_desc(view).format);
    joined->Reset(format, rects ? nullptr : color);
  }
  if (auto* one = output->offscreen.Find(static_cast<uintptr_t>(target))) {
    one->Clear();
    one->drawn = true;
  }
}

inline void Copy(api::command_list* list, api::resource source, uint32_t source_subresource,
                 const api::subresource_box* source_box, api::resource dest, uint32_t dest_subresource,
                 const api::subresource_box* box) {
  const auto output = Find(dest.handle);
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  const auto full = [](const api::subresource_box* area, const D3D11_TEXTURE2D_DESC& desc) {
    return !area || (!area->left && !area->top && area->right == desc.Width && area->bottom == desc.Height);
  };
  if (dest.handle == output->buffer) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (output->observation.enabled) {
      ++output->observation.copies;
    }
#endif
    auto* input = reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(source.handle));
    const bool whole = !dest_subresource && full(box, output->shape);
    output->Copied(context, !source_subresource && full(source_box, output->shape) ? input : nullptr, whole);
    Publish(output);
    return;
  }
  if (auto* joined = output->offscreen.joined.Find(static_cast<uintptr_t>(dest.handle))) {
    joined->Reset();
    ++joined->draws.filled;
  }
  if (auto* one = output->offscreen.Find(static_cast<uintptr_t>(dest.handle))) {
    auto* image = reinterpret_cast<ID3D11Texture2D*>(static_cast<uintptr_t>(dest.handle));
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    if (!dest_subresource && full(box, desc)) {
      one->Draw(true);
    } else {
      one->Clear();
      one->drawn = true;
    }
  }
}

}  // namespace dx11
