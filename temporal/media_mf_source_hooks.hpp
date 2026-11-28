/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included by media_mf.hpp inside mf::internal, after AttachMethod and State.
using EarlyAuthority = source_authority::Authority;
using EarlyGraph = source_authority::DecoderGraph;

inline bool EarlyDemanded() {
  const auto demand = state.early_demand.load(std::memory_order_acquire);
  return demand != nullptr && state.early_source.load(std::memory_order_acquire) != nullptr && demand();
}

// Media Foundation can release its last object before observer teardown. Keep
// the COM implementation mapped while its real method is under observation.
inline bool HoldMethodImage(void* function) {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(function), &module)) {
    return false;
  }
  bool retained = false;
  bool installed = false;
  {
    std::unique_lock lock(state.hooks_mutex);
    installed = state.installed;
    if (installed && std::ranges::find(state.source_method_images, module) == state.source_method_images.end()) {
      state.source_method_images.push_back(module);
      retained = true;
    }
  }
  if (!retained) FreeLibrary(module);
  return installed;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE SourceClock(IMFMediaSession* session, IMFClock** clock) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFMediaSession*, IMFClock**);
  const auto hr = reinterpret_cast<Function>(state.methods[SOURCE_CLOCK][Index].real)(session, clock);
  auto* scope = source_authority::SessionScope::Current();
  if (hr != S_OK || scope == nullptr || clock == nullptr || *clock == nullptr) return hr;
  uint64_t serial = 0, graph_revision = 0;
  {
    std::shared_lock lock(state.mutex);
    const auto found = std::ranges::find(state.source_sessions, reinterpret_cast<uintptr_t>(session), &SourceSession::address);
    if (found != state.source_sessions.end()) {
      serial = found->serial;
      graph_revision = found->graph_revision;
    }
  }
  scope->Observe(session, serial, graph_revision);
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE SourceSessionEvent(IMFMediaSession* session, IMFAsyncResult* result,
                                                     IMFMediaEvent** event) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFMediaSession*, IMFAsyncResult*, IMFMediaEvent**);
  const auto hr = reinterpret_cast<Function>(state.methods[SOURCE_SESSION_EVENT][Index].real)(session, result, event);
  if (hr != S_OK || event == nullptr || *event == nullptr || !state.installed) return hr;
  MediaEventType kind = MEUnknown;
  if (FAILED((*event)->GetType(&kind))) return hr;
  bool actual_boundary = (kind == MESessionClosed || kind == MESessionEnded || kind == MESessionStreamSinkFormatChanged);
  if (kind == MESessionTopologyStatus) {
    UINT32 status = MF_TOPOSTATUS_INVALID;
    if (SUCCEEDED((*event)->GetUINT32(MF_EVENT_TOPOLOGY_STATUS, &status))) {
      actual_boundary = (status == MF_TOPOSTATUS_DYNAMIC_CHANGED || status == MF_TOPOSTATUS_SINK_SWITCHED
                         || status == MF_TOPOSTATUS_ENDED);
    }
  }
  if (actual_boundary) {
    const auto address = reinterpret_cast<uintptr_t>(session);
    std::unique_lock lock(state.mutex);
    const auto found = std::ranges::find(state.source_sessions, address, &SourceSession::address);
    if (found != state.source_sessions.end()) {
      ++found->graph_revision;
      for (auto& e : state.engines) {
        if (e.early.Binding().session_serial == found->serial) e.early.Invalidate(true);
      }
    }
  }
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE SourceTransformInput(IMFTransform* transform, DWORD stream, IMFSample* sample, DWORD flags) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFTransform*, DWORD, IMFSample*, DWORD);
  const auto hr = reinterpret_cast<Function>(state.methods[SOURCE_TRANSFORM_INPUT][Index].real)(transform, stream, sample, flags);
  if (hr == S_OK) {
    if (auto* scope = source_authority::TransferScope::Current()) {
      const auto decoded = source_authority::ReadSampleTexture(sample);
      std::optional<source_authority::SourceInterpretation> interpretation;
      ComPtr<IMFMediaType> type;
      if (decoded && SUCCEEDED(transform->GetInputCurrentType(stream, &type))) {
        D3D11_TEXTURE2D_DESC storage = {};
        decoded->texture->GetDesc(&storage);
        interpretation = source_authority::ReadInterpretation(type.Get(), sample, storage, decoded->sample.surface.subresource);
      }
      scope->ObserveInput(reinterpret_cast<uintptr_t>(transform),
                          decoded ? std::optional{decoded->sample} : std::nullopt, interpretation);
    }
  }
  return hr;
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE SourceTransformOutput(IMFTransform* transform, DWORD flags, DWORD count,
                                                       MFT_OUTPUT_DATA_BUFFER* buffers, DWORD* status) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFTransform*, DWORD, DWORD, MFT_OUTPUT_DATA_BUFFER*, DWORD*);
  const auto transform_key = reinterpret_cast<uintptr_t>(transform);
  source_authority::DecoderCall candidate;
  if (EarlyDemanded()) {
    std::shared_lock lock(state.mutex);
    for (const auto& engine : state.engines) {
      if (engine.early.Binding().transform != transform_key) continue;
      if (candidate.engine_lifetime != 0 || engine.source_change_depth != 0) {
        candidate = {};
        break;
      }
      candidate = {.engine_lifetime = engine.lifetime, .source_epoch = engine.early.Epoch(), .binding = engine.early.Binding()};
    }
  }
  const auto hr = reinterpret_cast<Function>(state.methods[SOURCE_TRANSFORM_OUTPUT][Index].real)(transform, flags, count, buffers, status);
  if (hr == MF_E_TRANSFORM_STREAM_CHANGE && candidate.engine_lifetime) {
    std::unique_lock lock(state.mutex);
    for (auto& e : state.engines) {
      if (e.lifetime == candidate.engine_lifetime && e.early.Epoch() == candidate.source_epoch) e.early.Invalidate(true);
    }
  }
  if (hr != S_OK || buffers == nullptr) return hr;
  auto* transfer = source_authority::TransferScope::Current();
  if (transfer && transfer->converter != transform_key) transfer = nullptr;
  if (transfer == nullptr && candidate.engine_lifetime == 0) return hr;
  for (DWORD index = 0; index < count; ++index) {
    const auto& output = buffers[index];
    if ((output.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) == MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) continue;
    if (!transfer && output.dwStreamID != candidate.binding.output_stream) continue;
    const auto decoded = source_authority::ReadSampleTexture(output.pSample);
    if (transfer != nullptr) {
      transfer->ObserveOutput(transform_key, decoded ? std::optional{decoded->sample} : std::nullopt);
    }
    if (!decoded || candidate.engine_lifetime == 0 || output.dwStreamID != candidate.binding.output_stream) continue;
    ComPtr<IMFMediaType> type;
    if (FAILED(transform->GetOutputCurrentType(output.dwStreamID, &type))) continue;
    D3D11_TEXTURE2D_DESC storage = {};
    decoded->texture->GetDesc(&storage);
    const auto interpretation = source_authority::ReadInterpretation(type.Get(), output.pSample, storage,
                                                                      decoded->sample.surface.subresource);
    if (!interpretation) continue;
    std::optional<source_authority::SourceToken> token;
    {
      std::unique_lock lock(state.mutex);
      for (auto& e : state.engines) {
        if (e.lifetime == candidate.engine_lifetime && e.source_change_depth == 0) {
          token = e.early.Retain(candidate, decoded->sample, *interpretation);
          break;
        }
      }
    }
    if (token) {
      if (const auto observer = state.early_source.load(std::memory_order_acquire); observer != nullptr) {
        observer({.token = *token, .texture = decoded->texture.Get(), .subresource = decoded->sample.surface.subresource,
                  .interpretation = *interpretation});
      }
    }
  }
  return hr;
}

class SourceChangeScope {
 public:
  SourceChangeScope(uintptr_t object, bool transform) : object_(object), transform_(transform) {
    std::unique_lock lock(state.mutex);
    for (auto& e : state.engines) {
      if ((transform_ ? e.early.Binding().transform : e.early.Binding().sink) != object_) continue;
      affected_.push_back(e.lifetime);
      ++e.source_change_depth;
      e.early.Invalidate();
    }
  }
  ~SourceChangeScope() {
    std::unique_lock lock(state.mutex);
    for (auto& e : state.engines) {
      if (e.source_change_depth != 0 && std::ranges::find(affected_, e.lifetime) != affected_.end()) --e.source_change_depth;
    }
  }
  SourceChangeScope(const SourceChangeScope&) = delete;
  SourceChangeScope& operator=(const SourceChangeScope&) = delete;

 private:
  uintptr_t object_;
  bool transform_;
  std::vector<uint64_t> affected_;
};

template <size_t Index>
static HRESULT STDMETHODCALLTYPE SourceTransformMessage(IMFTransform* transform, MFT_MESSAGE_TYPE message, ULONG_PTR param) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFTransform*, MFT_MESSAGE_TYPE, ULONG_PTR);
  const auto real = reinterpret_cast<Function>(state.methods[SOURCE_TRANSFORM_MESSAGE][Index].real);
  if (message != MFT_MESSAGE_COMMAND_FLUSH && message != MFT_MESSAGE_COMMAND_FLUSH_OUTPUT_STREAM) {
    return real(transform, message, param);
  }
  const SourceChangeScope changing(reinterpret_cast<uintptr_t>(transform), true);
  return real(transform, message, param);
}

template <size_t Index>
static HRESULT STDMETHODCALLTYPE SourceSinkFlush(IMFStreamSink* sink) {
  using Function = HRESULT(STDMETHODCALLTYPE*)(IMFStreamSink*);
  const SourceChangeScope changing(reinterpret_cast<uintptr_t>(sink), false);
  return reinterpret_cast<Function>(state.methods[SOURCE_SINK_FLUSH][Index].real)(sink);
}

inline bool AttachEarlyGraph(const EarlyGraph& graph) {
  static const auto callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 3>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SourceTransformOutput<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SourceTransformMessage<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SourceSinkFlush<Index>)...}};
  }(std::make_index_sequence<METHOD_SLOTS>{});
  const auto decoder = *reinterpret_cast<void***>(graph.decoder.Get());
  const auto sink = *reinterpret_cast<void***>(graph.sink.Get());
  // Public IMFTransform::ProcessOutput/ProcessMessage; IMFStreamSink::Flush.
  return HoldMethodImage(decoder[25]) && HoldMethodImage(sink[12])
         && AttachMethod(SOURCE_TRANSFORM_OUTPUT, decoder[25], callbacks[0])
         && AttachMethod(SOURCE_TRANSFORM_MESSAGE, decoder[23], callbacks[1])
         && AttachMethod(SOURCE_SINK_FLUSH, sink[12], callbacks[2]);
}

static HRESULT WINAPI SourceSessionFactory(IMFAttributes* attributes, IMFMediaSession** session) {
  using Function = HRESULT(WINAPI*)(IMFAttributes*, IMFMediaSession**);
  const auto hr = reinterpret_cast<Function>(state.source_session_factory.real)(attributes, session);
  if (hr != S_OK || !state.installed || session == nullptr || *session == nullptr) return hr;
  static const auto callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 3>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SourceClock<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SourceSessionEvent<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&Release<Index>)...}};
  }(std::make_index_sequence<METHOD_SLOTS>{});
  const auto table = *reinterpret_cast<void***>(*session);
  if (HoldMethodImage(table[14]) && AttachMethod(SOURCE_CLOCK, table[14], callbacks[0])
      && AttachMethod(SOURCE_SESSION_EVENT, table[5], callbacks[1])
      && AttachMethod(RELEASE, table[2], callbacks[2])) {
    std::unique_lock lock(state.mutex);
    if (state.installed) state.source_sessions.push_back(
        {.address = reinterpret_cast<uintptr_t>(*session), .serial = ++state.next_source_session});
  }
  return hr;
}

static HRESULT WINAPI SourceCoCreate(REFCLSID clsid, IUnknown* outer, DWORD context, REFIID iid, LPVOID* created) {
  using Function = HRESULT(WINAPI*)(REFCLSID, IUnknown*, DWORD, REFIID, LPVOID*);
  const auto hr = reinterpret_cast<Function>(state.source_co_create.real)(clsid, outer, context, iid, created);
  if (hr != S_OK || !state.installed || clsid != CLSID_VideoProcessorMFT || outer != nullptr
      || created == nullptr || *created == nullptr) return hr;
  ComPtr<IMFTransform> converter;
  if (FAILED(static_cast<IUnknown*>(*created)->QueryInterface(IID_PPV_ARGS(&converter)))) return hr;
  static const auto callbacks = []<size_t... Index>(std::index_sequence<Index...>) {
    return std::array<std::array<void*, sizeof...(Index)>, 2>{
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SourceTransformInput<Index>)...},
        std::array<void*, sizeof...(Index)>{reinterpret_cast<void*>(&SourceTransformOutput<Index>)...}};
  }(std::make_index_sequence<METHOD_SLOTS>{});
  const auto table = *reinterpret_cast<void***>(converter.Get());
  if (HoldMethodImage(table[24]) && AttachMethod(SOURCE_TRANSFORM_INPUT, table[24], callbacks[0])) {
    AttachMethod(SOURCE_TRANSFORM_OUTPUT, table[25], callbacks[1]);
  }
  return hr;
}
