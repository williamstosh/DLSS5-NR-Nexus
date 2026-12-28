/*
 * Portions adapted from MFG Unlocker v1.8.2, source/native/scene_feed/census_d3d11.cpp
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 *
 * ReShade supplies events, Nexus supplies the bounded DEV session and writer.
 * See third_party/mfg-unlocker/LICENSE for the original license.
 */
#pragma once

namespace dx11 {
using Microsoft::WRL::ComPtr;
using census_policy::DumpKind;

struct Op { const char* kind = ""; uint32_t destination = 0, source = 0; };

struct ConstantBinding { const char* stage; UINT slot, buffer, offset, bytes; };

struct Pass
{
    uint32_t rtv[8]{};                 // resource ids by slot, 0 = empty
    void* rtvResource[8]{};            // identity only, never dereferenced
    DXGI_FORMAT rtvFormat[8]{};
    uint32_t dsv = 0;
    void* dsvResource = nullptr;
    uint32_t draws = 0, dispatches = 0;
    uint64_t indices = 0;
    int32_t vs = -1, ps = -1, cs = -1;
    bool compute = false, fullscreen = true, deferred = false;
    std::vector<std::pair<uint32_t, uint32_t>> psrv, csrv;
    std::vector<uint32_t> uav;
    std::vector<Op> ops;
    std::vector<ConstantBinding> constants;
};

class SrwExclusive
{
public:
    explicit SrwExclusive(SRWLOCK& lock) noexcept : lock_(lock) { AcquireSRWLockExclusive(&lock_); }
    ~SrwExclusive() { ReleaseSRWLockExclusive(&lock_); }
    SrwExclusive(const SrwExclusive&) = delete;
    SrwExclusive& operator=(const SrwExclusive&) = delete;
private:
    SRWLOCK& lock_;
};

struct ContextState
{
    SRWLOCK lock = SRWLOCK_INIT;
    bool ours = false;
    std::vector<Pass> passes;
    ID3D11RenderTargetView* boundRtv[8]{};    // identity only
    ID3D11DepthStencilView* boundDsv = nullptr;
    bool boundValid = false;
};

struct TextureInfo { uint32_t width = 0, height = 0, format = 0, samples = 0, mips = 0, bind = 0, usage = 0; };
struct MatrixRecord { uint32_t buffer = 0, offset = 0; census_policy::MatrixClass kind{}; float values[16]{}; };

struct PendingDump
{
    ComPtr<ID3D11Texture2D> staging;
    uint32_t id = 0;
    DumpKind kind{};
    DXGI_FORMAT format{};
    const char* when = "";
    int32_t pass = -1;
    uint32_t width = 0, height = 0;
};
struct SkippedDump { uint32_t id = 0; const char* reason = ""; };
struct LiveTarget { ComPtr<ID3D11Resource> resource; DXGI_FORMAT format{}; DumpKind kind{}; };
struct StagingEntry { ComPtr<ID3D11Texture2D> texture; UINT width = 0, height = 0; DXGI_FORMAT format{}; bool used = false; };

inline constexpr size_t kMaxStaging = 16;
inline constexpr size_t kScanBytesPerBuffer = 4096;
inline constexpr int64_t kScanBytesPerFrame = 8 * 1024 * 1024;
inline constexpr size_t kMatricesKeptWhileScanning = 4096;

// ---- shared between the game's rendering threads ----
inline std::atomic<bool> gSampling{false};
inline std::atomic<bool> gBurstThisFrame{false};

inline std::atomic<int64_t> gScanBudget{0};

inline std::atomic<ID3D11Device*> gDevice{nullptr};
inline std::atomic<ID3D11DeviceContext*> gImmediate{nullptr};
inline thread_local int tInside = 0;

inline SRWLOCK gContextsLock = SRWLOCK_INIT;
inline std::unordered_map<ID3D11DeviceContext*, std::unique_ptr<ContextState>> gContexts;
inline ContextState gImmediateState;

// Guards everything below it. Taken after a ContextState's lock, never before.
inline std::mutex gMutex;
inline std::unordered_map<void*, uint32_t> gResourceIds;
inline std::unordered_map<void*, uint32_t> gShaderIds;
inline std::unordered_map<uint32_t, TextureInfo> gTextures;
inline std::unordered_set<void*> gRefreshed;
inline std::vector<MatrixRecord> gMatrices;
inline std::unordered_set<uint64_t> gMatrixKeys;
inline std::unordered_map<ID3D11CommandList*, std::vector<Pass>> gLists;
inline uint32_t gDeferredListsThisFrame = 0;
inline std::unordered_set<void*> gFirstRead;
inline std::unordered_map<void*, LiveTarget> gFrameLive;
inline std::vector<PendingDump> gPending;
inline std::vector<SkippedDump> gSkipped;
inline std::vector<StagingEntry> gStaging;
// Identity only, updated while nothing is being sampled.
inline void* gMainDepth = nullptr;
inline uint32_t gMainDepthId = 0, gMainDepthDraws = 0;
inline std::array<void*, census_policy::kMaxVelocityCandidates> gVelocity{};
inline std::array<uint32_t, census_policy::kMaxVelocityCandidates> gVelocityIds{};

// ---- only the presenting thread ----
inline Writer* gWriter = nullptr;
inline uint32_t gBurstNumber = 0, gBurstIndex = 0;
inline uint64_t gDeferredTotal = 0, gSampledFrames = 0;

inline uint32_t gBackBufferId = 0;
inline ComPtr<ID3D11Texture2D> gResolve;
struct InsideScope
{
    InsideScope() noexcept { ++tInside; }
    ~InsideScope() { --tInside; }
    InsideScope(const InsideScope&) = delete;
    InsideScope& operator=(const InsideScope&) = delete;
};

inline ContextState* StateOf(ID3D11DeviceContext* context)
{
    if (context == gImmediate.load(std::memory_order_acquire)) return &gImmediateState;
    AcquireSRWLockShared(&gContextsLock);
    const auto found = gContexts.find(context);
    ContextState* const known = found != gContexts.end() ? found->second.get() : nullptr;
    ReleaseSRWLockShared(&gContextsLock);
    if (known) return known->ours ? known : nullptr;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    auto fresh = std::make_unique<ContextState>();
    fresh->ours = device.Get() == gDevice.load(std::memory_order_acquire);
    SrwExclusive guard(gContextsLock);
    ContextState* const stored = gContexts.try_emplace(context, std::move(fresh)).first->second.get();
    return stored->ours ? stored : nullptr;
}

inline void ResetState(ContextState& state)
{
    SrwExclusive guard(state.lock);
    state.passes.clear();
    state.boundValid = false;
}

inline uint32_t ResourceIdLocked(void* resource)
{
    return gResourceIds.try_emplace(resource, uint32_t(gResourceIds.size() + 1)).first->second;
}

inline uint32_t IdOf(ID3D11Resource* resource)
{
    if (!resource) return 0;
    std::lock_guard lock(gMutex);
    const uint32_t id = ResourceIdLocked(resource);
    if (gRefreshed.insert(resource).second)
    {
        D3D11_RESOURCE_DIMENSION dimension{};
        resource->GetType(&dimension);
        if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
        {
            D3D11_TEXTURE2D_DESC desc{};
            static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
            gTextures[id] = TextureInfo{desc.Width, desc.Height, uint32_t(desc.Format), desc.SampleDesc.Count, desc.MipLevels,
                desc.BindFlags, uint32_t(desc.Usage)};
        }
    }
    return id;
}

inline int32_t ShaderIdOf(void* shader)
{
    if (!shader) return -1;
    std::lock_guard lock(gMutex);
    return int32_t(gShaderIds.try_emplace(shader, uint32_t(gShaderIds.size() + 1)).first->second);
}

inline Pass& NewPass(ContextState& state)
{
    state.passes.emplace_back();
    state.boundValid = false;
    return state.passes.back();
}

inline bool CandidateKind(const void* resource, DumpKind& kind) noexcept
{
    // Only read while sampling, and written only while not (FinishSample), so it needs no lock.
    if (resource == gMainDepth) { kind = DumpKind::eDepth; return true; }
    for (const void* candidate : gVelocity)
        if (candidate && candidate == resource) { kind = DumpKind::eRg; return true; }
    return false;
}

inline void Skip(uint32_t id, const char* reason)
{
    std::lock_guard lock(gMutex);
    gSkipped.push_back(SkippedDump{id, reason});
}

inline ID3D11Texture2D* AcquireStaging(const D3D11_TEXTURE2D_DESC& source)
{
    std::lock_guard lock(gMutex);
    for (auto& entry : gStaging)
        if (!entry.used && entry.width == source.Width && entry.height == source.Height && entry.format == source.Format)
        {
            entry.used = true;
            return entry.texture.Get();
        }
    if (gStaging.size() >= kMaxStaging) return nullptr;
    const auto footprint = [](uint32_t width, uint32_t height, DXGI_FORMAT format) {
        return uint64_t(reshade::api::format_row_pitch(static_cast<reshade::api::format>(format), width)) * height;
    };
    auto bytes = footprint(source.Width, source.Height, source.Format);
    for (const auto& entry : gStaging) bytes += footprint(entry.width, entry.height, entry.format);
    if (bytes > scene_feed::dx11::internal::QUEUE_LIMIT) return nullptr;
    ID3D11Device* const device = gDevice.load(std::memory_order_acquire);
    if (!device) return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = source.Width;
    desc.Height = source.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = source.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) return nullptr;
    gStaging.push_back(StagingEntry{texture, source.Width, source.Height, source.Format, true});
    return texture.Get();
}

// The source's first mip into a staging texture of ours, on the context that holds the current contents. A copy changes no
// pipeline state. `idOverride` names the dump after another resource (a resolved back buffer).
inline void Capture(ID3D11DeviceContext* context, ID3D11Resource* resource, DXGI_FORMAT format, DumpKind kind, const char* when,
    int32_t pass, uint32_t idOverride = 0)
{
    D3D11_RESOURCE_DIMENSION dimension{};
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
    D3D11_TEXTURE2D_DESC desc{};
    static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
    const uint32_t id = idOverride ? idOverride : IdOf(resource);
    if (desc.SampleDesc.Count > 1) { Skip(id, "msaa"); return; }
    if (!census_policy::TexelBytes(format) || !census_policy::SupportsKind(kind, format)) { Skip(id, "format"); return; }
    ID3D11Predicate* predicate = nullptr;
    context->GetPredication(&predicate, nullptr);
    if (predicate) { predicate->Release(); Skip(id, "predicated"); return; }
    ID3D11Texture2D* const staging = AcquireStaging(desc);
    if (!staging) { Skip(id, "capacity"); return; }
    context->CopySubresourceRegion(staging, 0, 0, 0, 0, resource, 0, nullptr);
    std::lock_guard lock(gMutex);
    gPending.push_back(PendingDump{staging, id, kind, format, when, pass, desc.Width, desc.Height});
}

inline void NoteTarget(ID3D11Resource* resource, DXGI_FORMAT format)
{
    DumpKind kind{};
    if (!gBurstThisFrame.load(std::memory_order_acquire) || !CandidateKind(resource, kind)) return;
    std::lock_guard lock(gMutex);
    gFrameLive.try_emplace(resource, LiveTarget{resource, format, kind});
}

inline void FillBinding(Pass& pass, ID3D11RenderTargetView* const (&views)[8], ID3D11DepthStencilView* depth)
{
    for (int slot = 0; slot < 8; ++slot)
    {
        if (!views[slot]) continue;
        ComPtr<ID3D11Resource> resource;
        views[slot]->GetResource(&resource);
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        views[slot]->GetDesc(&desc);
        pass.rtv[slot] = IdOf(resource.Get());
        pass.rtvResource[slot] = resource.Get();
        pass.rtvFormat[slot] = desc.Format;
        NoteTarget(resource.Get(), desc.Format);
    }
    if (depth)
    {
        ComPtr<ID3D11Resource> resource;
        depth->GetResource(&resource);
        D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
        depth->GetDesc(&desc);
        pass.dsv = IdOf(resource.Get());
        pass.dsvResource = resource.Get();
        NoteTarget(resource.Get(), desc.Format);
    }
}

inline void NoteShaderResources(ID3D11DeviceContext* context, std::vector<std::pair<uint32_t, uint32_t>>& list,
    ID3D11ShaderResourceView* const (&views)[16], int32_t passIndex)
{
    const bool burst = gBurstThisFrame.load(std::memory_order_acquire);
    for (uint32_t slot = 0; slot < 16; ++slot)
    {
        if (!views[slot]) continue;
        ComPtr<ID3D11Resource> resource;
        views[slot]->GetResource(&resource);
        const uint32_t id = IdOf(resource.Get());
        const std::pair<uint32_t, uint32_t> entry{slot, id};
        if (std::find(list.begin(), list.end(), entry) == list.end()) list.push_back(entry);
        DumpKind kind{};
        if (!burst || context != gImmediate.load() || !CandidateKind(resource.Get(), kind)) continue;
        {
            std::lock_guard lock(gMutex);
            if (!gFirstRead.insert(resource.Get()).second) continue;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        views[slot]->GetDesc(&desc);
        Capture(context, resource.Get(), desc.Format, kind, "first_read", passIndex);
    }
}

// Snapshot actual shader slots with the first draw/dispatch whose shaders we
// already record. Like Looks11::ReadBindings, preserve D3D11.1 subranges.
inline void NoteConstantBuffers(ID3D11DeviceContext* context, Pass& pass)
{
    constexpr UINT kSlots = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    ComPtr<ID3D11DeviceContext1> ranged;
    context->QueryInterface(IID_PPV_ARGS(&ranged));
    const auto capture = [&](const char* stage, auto get, auto getRange) {
        ID3D11Buffer* bound[kSlots]{};
        UINT first[kSlots]{}, count[kSlots]{};
        if (ranged) (ranged.Get()->*getRange)(0, kSlots, bound, first, count);
        else (context->*get)(0, kSlots, bound);
        ComPtr<ID3D11Buffer> buffers[kSlots];
        for (UINT i = 0; i < kSlots; ++i) buffers[i].Attach(bound[i]);
        for (UINT i = 0; i < kSlots; ++i) {
            if (!buffers[i]) continue;
            D3D11_BUFFER_DESC desc{};
            buffers[i]->GetDesc(&desc);
            const UINT offset = first[i] * 16;
            const UINT available = desc.ByteWidth - (std::min)(offset, desc.ByteWidth);
            const UINT bytes = ranged ? (std::min)(count[i] * 16, available) : available;
            std::lock_guard lock(gMutex);
            pass.constants.push_back({stage, i, ResourceIdLocked(buffers[i].Get()), offset, bytes});
        }
    };
    if (pass.compute) {
        capture("cs", &ID3D11DeviceContext::CSGetConstantBuffers, &ID3D11DeviceContext1::CSGetConstantBuffers1);
    } else {
        capture("vs", &ID3D11DeviceContext::VSGetConstantBuffers, &ID3D11DeviceContext1::VSGetConstantBuffers1);
        capture("ps", &ID3D11DeviceContext::PSGetConstantBuffers, &ID3D11DeviceContext1::PSGetConstantBuffers1);
    }
}

inline void OnWork(ID3D11DeviceContext* context, bool compute, UINT count, UINT instances, bool indirect) noexcept
try
{
    ContextState* const state = StateOf(context);
    if (!state) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    Pass* pass = state->passes.empty() ? nullptr : &state->passes.back();
    if (compute)
    {
        if (!pass || !pass->compute) { pass = &NewPass(*state); pass->compute = true; pass->fullscreen = false; }
    }
    else
    {
        ID3D11RenderTargetView* views[8]{};
        ID3D11DepthStencilView* depth = nullptr;
        context->OMGetRenderTargets(8, views, &depth);
        const bool same = pass && !pass->compute && state->boundValid && !std::memcmp(views, state->boundRtv, sizeof(views))
            && depth == state->boundDsv;
        if (!same)
        {
            pass = &NewPass(*state);
            FillBinding(*pass, views, depth);
            std::memcpy(state->boundRtv, views, sizeof(views));
            state->boundDsv = depth;
            state->boundValid = true;
        }
        for (ID3D11RenderTargetView* view : views) if (view) view->Release();
        if (depth) depth->Release();
    }
    const bool first = pass->draws + pass->dispatches == 0;
    if (compute) ++pass->dispatches;
    else
    {
        ++pass->draws;
        pass->indices += uint64_t(count) * instances;
        if (indirect || !census_policy::FullscreenDraw(count, instances)) pass->fullscreen = false;
    }
    if (first)
    {
        NoteConstantBuffers(context, *pass);
        if (compute)
        {
            ID3D11ComputeShader* shader = nullptr;
            context->CSGetShader(&shader, nullptr, nullptr);
            pass->cs = ShaderIdOf(shader);
            if (shader) shader->Release();
        }
        else
        {
            ID3D11VertexShader* vertex = nullptr;
            ID3D11PixelShader* pixel = nullptr;
            context->VSGetShader(&vertex, nullptr, nullptr);
            context->PSGetShader(&pixel, nullptr, nullptr);
            pass->vs = ShaderIdOf(vertex);
            pass->ps = ShaderIdOf(pixel);
            if (vertex) vertex->Release();
            if (pixel) pixel->Release();
        }
    }
    const int32_t passIndex = int32_t(state->passes.size()) - 1;
    ID3D11ShaderResourceView* views[16]{};
    if (compute) context->CSGetShaderResources(0, 16, views);
    else context->PSGetShaderResources(0, 16, views);
    NoteShaderResources(context, compute ? pass->csrv : pass->psrv, views, passIndex);
    for (ID3D11ShaderResourceView* view : views) if (view) view->Release();
    if (compute)
    {
        ID3D11UnorderedAccessView* unordered[8]{};
        context->CSGetUnorderedAccessViews(0, 8, unordered);
        for (ID3D11UnorderedAccessView* view : unordered)
        {
            if (!view) continue;
            ComPtr<ID3D11Resource> resource;
            view->GetResource(&resource);
            const uint32_t id = IdOf(resource.Get());
            if (std::find(pass->uav.begin(), pass->uav.end(), id) == pass->uav.end()) pass->uav.push_back(id);
            view->Release();
        }
    }
}
catch (...) {}

// A game that copies a finished target and reads only the copy never binds it as a shader resource, and by Present the target
// can hold anything (Unity's depth does this: every dump taken at Present in Subnautica was one flat value). The copy is its first
// read, so it is captured here, just before the game's copy runs.
inline void NoteCopiedFrom(ID3D11DeviceContext* context, ID3D11Resource* source, int32_t passIndex)
{
    DumpKind kind{};
    if (!CandidateKind(source, kind)) return;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    {
        std::lock_guard lock(gMutex);
        const auto live = gFrameLive.find(source);
        if (live == gFrameLive.end() || !gFirstRead.insert(source).second) return;
        format = live->second.format;
    }
    Capture(context, source, format, kind, "first_read", passIndex);
}

inline void OnOp(ID3D11DeviceContext* context, const char* kind, ID3D11Resource* destination, ID3D11Resource* source) noexcept
try
{
    ContextState* const state = StateOf(context);
    if (!state) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    if (state->passes.empty()) NewPass(*state);
    state->passes.back().ops.push_back(Op{kind, IdOf(destination), IdOf(source)});
    if (source && context == gImmediate.load() && gBurstThisFrame.load(std::memory_order_acquire))
        NoteCopiedFrom(context, source, int32_t(state->passes.size()) - 1);
}
catch (...) {}

struct MatrixHit { uint32_t offset; census_policy::MatrixClass kind; float values[16]; };

// Separate because a mapped pointer can be write-combined or, in principle, gone: structured exception handling can't share a
// function with objects that need unwinding.
inline size_t ScanMatrices(const uint8_t* data, size_t bytes, MatrixHit* hits, size_t capacity) noexcept
{
    size_t count = 0;
    __try
    {
        for (size_t offset = 0; offset + 64 <= bytes && count < capacity; offset += 16)
        {
            float values[16];
            std::memcpy(values, data + offset, sizeof(values));
            const auto kind = census_policy::ClassifyMatrix(values);
            if (kind == census_policy::MatrixClass::eNone) continue;
            hits[count].offset = uint32_t(offset);
            hits[count].kind = kind;
            std::memcpy(hits[count].values, values, sizeof(values));
            ++count;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return count;
}

inline void ScanBuffer(ID3D11Resource* buffer, const void* data, size_t bytes, uint32_t baseOffset)
{
    if (!data || bytes < 64) return;
    bytes = std::min(bytes, kScanBytesPerBuffer);
    if (gScanBudget.fetch_sub(int64_t(bytes), std::memory_order_relaxed) < int64_t(bytes)) return;
    thread_local MatrixHit hits[64];
    const size_t count = ScanMatrices(static_cast<const uint8_t*>(data), bytes, hits, std::size(hits));
    if (!count) return;
    std::lock_guard lock(gMutex);
    const uint32_t id = ResourceIdLocked(buffer);
    for (size_t index = 0; index < count && gMatrices.size() < kMatricesKeptWhileScanning; ++index)
    {
        const uint32_t offset = baseOffset + hits[index].offset;
        if (!gMatrixKeys.insert((uint64_t(id) << 32) | offset).second) continue;
        MatrixRecord record{};
        record.buffer = id;
        record.offset = offset;
        record.kind = hits[index].kind;
        std::memcpy(record.values, hits[index].values, sizeof(record.values));
        gMatrices.push_back(record);
    }
}

inline bool IsConstantBuffer(ID3D11Resource* resource, UINT& bytes) noexcept
{
    D3D11_RESOURCE_DIMENSION dimension{};
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER) return false;
    D3D11_BUFFER_DESC desc{};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    bytes = desc.ByteWidth;
    return (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0;
}

inline void OnFinishList(ID3D11DeviceContext* context, ID3D11CommandList* list) noexcept
try
{
    ContextState* const state = StateOf(context);
    if (!state || !list) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    std::vector<Pass> passes;
    passes.swap(state->passes);
    state->boundValid = false;
    std::lock_guard lock(gMutex);
    gLists[list] = std::move(passes);
}
catch (...) {}

inline void OnExecuteList(ID3D11DeviceContext* context, ID3D11CommandList* list) noexcept
try
{
    ContextState* const state = StateOf(context);
    if (!state) return;
    InsideScope inside;
    std::vector<Pass> passes;
    {
        std::lock_guard lock(gMutex);
        ++gDeferredListsThisFrame;
        const auto found = gLists.find(list);
        if (found == gLists.end()) return;
        passes = std::move(found->second);
        gLists.erase(found);
    }
    SrwExclusive guard(state->lock);
    for (Pass& pass : passes)
    {
        pass.deferred = true;
        state->passes.push_back(std::move(pass));
    }
    state->boundValid = false;
}
catch (...) {}
inline void ReleaseFrameTargets()
{
    std::lock_guard lock(gMutex);
    gFrameLive.clear();
    gFirstRead.clear();
    for (StagingEntry& entry : gStaging) entry.used = false;
}

inline std::string CollectBurst(IDXGISwapChain* chain, ID3D11DeviceContext* context, uint64_t frame)
{
    // Targets the frame rendered that may never be read by a shader.
    std::vector<LiveTarget> live;
    {
        std::lock_guard lock(gMutex);
        for (const auto& item : gFrameLive) live.push_back(item.second);
    }
    for (const LiveTarget& target : live)
    {
        bool capture = target.kind == DumpKind::eDepth;
        if (!capture)
        {
            std::lock_guard lock(gMutex);
            capture = !gFirstRead.count(target.resource.Get());
        }
        if (capture) Capture(context, target.resource.Get(), target.format, target.kind, "present", -1);
    }

    ComPtr<ID3D11Texture2D> backBuffer;
    if (SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer)
    {
        D3D11_TEXTURE2D_DESC desc{};
        backBuffer->GetDesc(&desc);
        const uint32_t id = IdOf(backBuffer.Get());
        gBackBufferId = id;
        if (desc.SampleDesc.Count <= 1) Capture(context, backBuffer.Get(), desc.Format, DumpKind::eLuma, "present", -1);
        else
        {
            D3D11_TEXTURE2D_DESC resolved = desc;
            resolved.SampleDesc.Count = 1;
            resolved.SampleDesc.Quality = 0;
            resolved.BindFlags = 0;
            resolved.MiscFlags = 0;
            D3D11_TEXTURE2D_DESC current{};
            if (gResolve) gResolve->GetDesc(&current);
            if (!gResolve || current.Width != desc.Width || current.Height != desc.Height || current.Format != desc.Format)
            {
                gResolve.Reset();
                ComPtr<ID3D11Device> device;
                context->GetDevice(&device);
                if (FAILED(device->CreateTexture2D(&resolved, nullptr, &gResolve))) gResolve.Reset();
            }
            if (gResolve)
            {
                context->ResolveSubresource(gResolve.Get(), 0, backBuffer.Get(), 0, desc.Format);
                Capture(context, gResolve.Get(), desc.Format, DumpKind::eLuma, "present", -1, id);
            }
            else Skip(id, "msaa");
        }
    }

    std::vector<PendingDump> pending;
    std::vector<SkippedDump> skipped;
    {
        std::lock_guard lock(gMutex);
        pending.swap(gPending);
        skipped.swap(gSkipped);
    }
    std::string dumps;
    const auto separator = [&dumps] { if (!dumps.empty()) dumps += ','; };
    for (const PendingDump& dump : pending)
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(dump.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            skipped.push_back(SkippedDump{dump.id, "map"});
            continue;
        }
        const uint32_t decimation = census_policy::Decimation(dump.width);
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        const bool decimated = census_policy::Decimate(dump.kind, static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch,
            dump.width, dump.height, dump.format, decimation, pixels, width, height);
        context->Unmap(dump.staging.Get(), 0);
        if (!decimated) { skipped.push_back(SkippedDump{dump.id, "format"}); continue; }
        char name[96]{};
        snprintf(name, sizeof(name), "b%04u-f%u-%s-r%u-%s.bin", gBurstNumber, gBurstIndex, census_policy::DumpKindName(dump.kind), dump.id, dump.when);
        gWriter->File(std::wstring(name, name + strlen(name)), census_policy::BuildDump(dump.kind, width, height, dump.width, dump.height,
            uint32_t(dump.format), decimation, dump.pass, frame, dump.id, pixels));
        separator();
        Append(dumps, "{\"file\":\"%s\",\"kind\":\"%s\",\"resource\":%u,\"when\":\"%s\",\"w\":%u,\"h\":%u,\"src_w\":%u,\"src_h\":%u,\"src_format\":%u,\"decimation\":%u,\"pass\":%d}",
            name, census_policy::DumpKindName(dump.kind), dump.id, dump.when, width, height, dump.width, dump.height, uint32_t(dump.format), decimation, dump.pass);
    }
    for (const SkippedDump& skip : skipped)
    {
        separator();
        Append(dumps, "{\"resource\":%u,\"skipped\":\"%s\"}", skip.id, skip.reason);
    }
    return dumps;
}

inline void WriteIdList(std::string& out, const std::vector<uint32_t>& ids)
{
    out += '[';
    for (size_t index = 0; index < ids.size(); ++index) Append(out, index ? ",%u" : "%u", ids[index]);
    out += ']';
}

inline void WritePairs(std::string& out, const std::vector<std::pair<uint32_t, uint32_t>>& pairs)
{
    out += '[';
    for (size_t index = 0; index < pairs.size(); ++index) Append(out, index ? ",[%u,%u]" : "[%u,%u]", pairs[index].first, pairs[index].second);
    out += ']';
}

inline void WriteTimeline(uint64_t frame, int burst, int burstIndex, const std::vector<Pass>& passes, uint32_t deferredLists)
{
    uint64_t draws = 0, dispatches = 0;
    std::unordered_set<uint32_t> referenced;
    const auto note = [&referenced](uint32_t id) { if (id) referenced.insert(id); };
    for (const Pass& pass : passes)
    {
        draws += pass.draws;
        dispatches += pass.dispatches;
        for (const uint32_t id : pass.rtv) note(id);
        note(pass.dsv);
        for (const auto& entry : pass.psrv) note(entry.second);
        for (const auto& entry : pass.csrv) note(entry.second);
        for (const uint32_t id : pass.uav) note(id);
        for (const Op& op : pass.ops) { note(op.destination); note(op.source); }
    }

    if (gBackBufferId) referenced.insert(gBackBufferId);
    std::string out;
    out.reserve(4096 + passes.size() * 256);
    Append(out, "{\"type\":\"timeline\",\"frame\":%llu,\"burst\":%d,\"burst_index\":%d,\"draws\":%llu,\"dispatches\":%llu,\"deferred_lists\":%u,\"resources\":[",
        static_cast<unsigned long long>(frame), burst, burstIndex, static_cast<unsigned long long>(draws), static_cast<unsigned long long>(dispatches), deferredLists);

    std::vector<MatrixRecord> matrices;
    {
        std::lock_guard lock(gMutex);
        bool first = true;
        for (const uint32_t id : referenced)
        {
            const auto found = gTextures.find(id);
            if (found == gTextures.end()) continue;
            const TextureInfo& info = found->second;
            Append(out, "%s{\"id\":%u,\"w\":%u,\"h\":%u,\"format\":%u,\"samples\":%u,\"mips\":%u,\"bind\":%u,\"usage\":%u,\"backbuffer\":%s}",
                first ? "" : ",", id, info.width, info.height, info.format, info.samples, info.mips, info.bind, info.usage,
                id == gBackBufferId ? "true" : "false");
            first = false;
        }
        matrices.swap(gMatrices);
        gMatrixKeys.clear();
    }

    out += "],\"passes\":[";
    for (size_t index = 0; index < passes.size(); ++index)
    {
        const Pass& pass = passes[index];
        std::vector<uint32_t> targets;
        for (const uint32_t id : pass.rtv) if (id) targets.push_back(id);
        Append(out, "%s{\"i\":%zu,\"rtv\":", index ? "," : "", index);
        WriteIdList(out, targets);
        Append(out, ",\"dsv\":%d,\"draws\":%u,\"dispatches\":%u,\"indices\":%llu,\"vs\":%d,\"ps\":%d,\"cs\":%d,\"psrv\":",
            pass.dsv ? int(pass.dsv) : -1, pass.draws, pass.dispatches, static_cast<unsigned long long>(pass.indices), pass.vs, pass.ps, pass.cs);
        WritePairs(out, pass.psrv);
        out += ",\"csrv\":";
        WritePairs(out, pass.csrv);
        out += ",\"uav\":";
        WriteIdList(out, pass.uav);
        out += ",\"first_work_cbv\":[";
        for (size_t i = 0; i < pass.constants.size(); ++i)
        {
            const auto& binding = pass.constants[i];
            Append(out, "%s{\"stage\":\"%s\",\"slot\":%u,\"buffer\":%u,\"offset\":%u,\"bytes\":%u}",
                i ? "," : "", binding.stage, binding.slot, binding.buffer, binding.offset, binding.bytes);
        }
        out += ']';
        Append(out, ",\"fullscreen\":%s,\"deferred\":%s,\"ops\":[", pass.fullscreen && pass.draws ? "true" : "false", pass.deferred ? "true" : "false");
        for (size_t opIndex = 0; opIndex < pass.ops.size(); ++opIndex)
        {
            const Op& op = pass.ops[opIndex];
            Append(out, "%s{\"op\":\"%s\",\"dst\":%u", opIndex ? "," : "", op.kind, op.destination);
            if (op.source) Append(out, ",\"src\":%u", op.source);
            out += '}';
        }
        out += "]}";
    }

    std::stable_sort(matrices.begin(), matrices.end(), [](const MatrixRecord& a, const MatrixRecord& b) { return uint32_t(a.kind) > uint32_t(b.kind); });
    if (matrices.size() > census_policy::kMaxMatricesPerFrame) matrices.resize(census_policy::kMaxMatricesPerFrame);
    out += "],\"matrices\":[";
    for (size_t index = 0; index < matrices.size(); ++index)
    {
        const MatrixRecord& matrix = matrices[index];
        Append(out, "%s{\"buffer\":%u,\"offset\":%u,\"class\":\"%s\",\"m\":[", index ? "," : "", matrix.buffer, matrix.offset, census_policy::MatrixClassName(matrix.kind));
        for (int value = 0; value < 16; ++value) Append(out, value ? ",%.9g" : "%.9g", double(matrix.values[value]));
        out += "]}";
    }
    out += "]}";
    gWriter->Line(std::move(out));
}

// Runs while nothing is being sampled, so the candidates can change without a lock against readers.
inline void UpdateCandidates(IDXGISwapChain* chain, const std::vector<Pass>& passes)
{
    DXGI_SWAP_CHAIN_DESC swapDesc{};
    if (FAILED(chain->GetDesc(&swapDesc))) return;
    const uint32_t outputWidth = swapDesc.BufferDesc.Width, outputHeight = swapDesc.BufferDesc.Height;

    std::unordered_map<void*, std::pair<uint32_t, uint32_t>> depthDraws;   // resource -> id, draws
    for (const Pass& pass : passes)
        if (pass.dsvResource)
        {
            auto& entry = depthDraws[pass.dsvResource];
            entry.first = pass.dsv;
            entry.second += pass.draws;
        }

    std::lock_guard lock(gMutex);
    const auto usable = [&](uint32_t id) {
        const auto found = gTextures.find(id);
        return found != gTextures.end() && census_policy::AspectMatches(found->second.width, found->second.height, outputWidth, outputHeight)
            && census_policy::LargeEnough(found->second.width, outputWidth);
    };
    void* best = nullptr;
    uint32_t bestId = 0, bestDraws = 0;
    for (const auto& item : depthDraws)
        if (item.second.second > bestDraws && usable(item.second.first))
        {
            best = item.first;
            bestId = item.second.first;
            bestDraws = item.second.second;
        }
    gMainDepth = best;
    gMainDepthId = bestId;
    gMainDepthDraws = bestDraws;

    gVelocity.fill(nullptr);
    gVelocityIds.fill(0);
    size_t count = 0;
    // Preserve the original priority before considering secondary RGBA16_UNORM geometry targets.
    for (const unsigned rank : {0u, 1u, 2u})
        for (const Pass& pass : passes)
            for (uint32_t slot = 0; slot < 8 && count < gVelocity.size(); ++slot)
            {
                void* const resource = pass.rtvResource[slot];
                if (!resource || census_policy::VelocityCandidateRank(pass.rtvFormat[slot]) != rank) continue;
                if (!census_policy::IsVelocityCandidate(pass.rtvFormat[slot], slot, pass.draws) || !usable(pass.rtv[slot])) continue;
                if (std::find(gVelocity.begin(), gVelocity.begin() + count, resource) != gVelocity.begin() + count) continue;
                gVelocity[count] = resource;
                gVelocityIds[count] = pass.rtv[slot];
                ++count;
            }
}

inline void FinishSample(IDXGISwapChain* chain, uint64_t frame)
{
    ID3D11DeviceContext* const context = gImmediate.load(std::memory_order_acquire);
    if (!context) return;
    std::vector<Pass> passes;
    {
        SrwExclusive guard(gImmediateState.lock);
        passes.swap(gImmediateState.passes);
    }
    uint32_t deferredLists = 0;
    {
        std::lock_guard lock(gMutex);
        deferredLists = gDeferredListsThisFrame;
        gDeferredListsThisFrame = 0;
        gLists.clear();
    }
    gDeferredTotal += deferredLists;
    ++gSampledFrames;

    const bool burst = gBurstThisFrame.exchange(false, std::memory_order_acq_rel);
    std::string dumps;
    if (burst) dumps = CollectBurst(chain, context, frame);
    else
    {
        ComPtr<ID3D11Texture2D> backBuffer;
        if (SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer) gBackBufferId = IdOf(backBuffer.Get());
    }
    WriteTimeline(frame, burst ? int(gBurstNumber) : -1, burst ? int(gBurstIndex) : -1, passes, deferredLists);
    if (burst)
    {
        std::string line;
        Append(line, "{\"type\":\"burst\",\"burst\":%u,\"index\":%u,\"frame\":%llu,\"dumps\":[", gBurstNumber, gBurstIndex, static_cast<unsigned long long>(frame));
        line += dumps;
        line += "]}";
        gWriter->Line(std::move(line));
        ++gBurstIndex;
    }
    ReleaseFrameTargets();
    if (!burst || gBurstIndex == census_policy::kBurstFrames) UpdateCandidates(chain, passes);
}

inline void BeginSample(bool burst)
{
    ResetState(gImmediateState);
    AcquireSRWLockShared(&gContextsLock);
    for (const auto& item : gContexts) ResetState(*item.second);
    ReleaseSRWLockShared(&gContextsLock);
    {
        std::lock_guard lock(gMutex);
        gRefreshed.clear();
        gMatrices.clear();
        gMatrixKeys.clear();
        gLists.clear();
        gDeferredListsThisFrame = 0;
        gPending.clear();
        gSkipped.clear();
    }
    gScanBudget.store(kScanBytesPerFrame, std::memory_order_relaxed);
    gBurstThisFrame.store(burst, std::memory_order_release);
    gSampling.store(true, std::memory_order_release);
}

}  // namespace dx11
