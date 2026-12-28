/*
 * Portions adapted from MFG Unlocker v1.8.2, source/native/scene_feed/census_d3d12.cpp
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 *
 * ReShade supplies events, Nexus supplies the bounded DEV session and writer.
 * See third_party/mfg-unlocker/LICENSE for the original license.
 */
#pragma once

namespace dx12 {
using Microsoft::WRL::ComPtr;
using census_policy::DumpKind;

inline constexpr UINT kWriteStates = UINT(D3D12_RESOURCE_STATE_RENDER_TARGET) | UINT(D3D12_RESOURCE_STATE_DEPTH_WRITE);
inline constexpr size_t kMaxReadback = 16;
inline constexpr UINT64 kMaxReadbackBytes = 512ull * 1024ull * 1024ull;
inline constexpr size_t kScanBytesPerBinding = 4096;
inline constexpr int64_t kScanBytesPerFrame = 8 * 1024 * 1024;
inline constexpr size_t kMatricesKeptWhileScanning = 4096;
inline constexpr size_t kMatricesPerList = 1024;
inline constexpr DWORD kFenceWaitMs = 1000;
inline constexpr size_t kMaxListStates = 8192;
struct Op { const char* kind = ""; uint32_t destination = 0, source = 0; };
struct ViewInfo { ID3D12Resource* resource = nullptr; DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; };   // identity only

struct RootUpdate
{
    uint32_t stages, parameter, buffer;
    uint64_t offset, bytes;
    uint32_t heap, cpuPage, scanned = 0, beforeWork = 0;
};

struct Pass
{
    uint32_t rtv[8]{};                 // resource ids by slot, 0 = empty
    void* rtvResource[8]{};            // identity only, never dereferenced
    DXGI_FORMAT rtvFormat[8]{};
    uint32_t dsv = 0;
    void* dsvResource = nullptr;
    DXGI_FORMAT dsvFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t draws = 0, dispatches = 0;
    uint64_t indices = 0;
    bool compute = false, fullscreen = true;
    std::vector<std::pair<uint32_t, uint32_t>> csrv;
    std::vector<uint32_t> uav;
    std::vector<Op> ops;
    std::vector<RootUpdate> constants;
};

struct Binding
{
    SIZE_T rtvHandle[8]{};
    SIZE_T dsvHandle = 0;
    ViewInfo rtv[8]{};
    ViewInfo dsv{};
};

struct TextureInfo { uint32_t width = 0, height = 0, format = 0, samples = 0, mips = 0, bind = 0, usage = 0; };
struct MatrixRecord { uint32_t buffer = 0, offset = 0; census_policy::MatrixClass kind{}; float values[16]{}; };
struct SkippedDump { uint32_t id = 0; const char* reason = ""; };

struct ReadbackSlot
{
    ComPtr<ID3D12Resource> buffer;
    UINT64 bytes = 0;
    bool inUse = false;        // named by a capture
    bool needsSignal = false;  // given up, but the GPU may still write it until a later Signal passes
    bool quarantined = false;  // submitted on a queue this file has no fence for: never reused
    uint64_t fence = 0;        // reusable once the capture fence reaches this
};

struct PendingCapture
{
    ReadbackSlot* slot = nullptr;
    void* resource = nullptr;      // identity only
    uint32_t id = 0;
    DumpKind kind{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    int32_t pass = -1;
    uint32_t width = 0, height = 0, rowPitch = 0;
    uint64_t bytes = 0;
};

struct Counters
{
    uint64_t barriers = 0, renderPasses = 0, enhancedBarriers = 0, indirect = 0, bundles = 0, unmappedRootCbvs = 0;
    void Add(const Counters& other) noexcept
    {
        barriers += other.barriers;
        renderPasses += other.renderPasses;
        enhancedBarriers += other.enhancedBarriers;
        indirect += other.indirect;
        bundles += other.bundles;
        unmappedRootCbvs += other.unmappedRootCbvs;
    }
};

// One per command list, reused for the list's whole life.
struct ListState
{
    SRWLOCK lock = SRWLOCK_INIT;
    std::atomic<bool> ours{false};    // on the observed device; set by each Reset while recording
    bool open = false, closed = false;
    uint64_t epoch = 0;               // the sample run its Reset happened in
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Binding bound{};
    bool bindingCurrent = false;      // the newest pass was made from `bound`
    bool predicated = false;
    D3D12_GPU_VIRTUAL_ADDRESS lastRootCbv = 0;
    std::vector<RootUpdate> pendingConstants;
    Counters counts;
    std::vector<Pass> passes;
    std::vector<MatrixRecord> matrices;
    std::vector<PendingCapture> captures;
    std::vector<SkippedDump> skips;
    std::vector<void*> capturedHere;  // candidates this list has already dealt with
    std::vector<void*> unreliable;    // candidates this list must not capture
};

// What the lists submitted during the window have added up to.
struct FrameLog
{
    std::vector<Pass> passes;
    std::vector<PendingCapture> captures;
    std::vector<SkippedDump> skips;
    std::vector<MatrixRecord> matrices;
    std::unordered_set<uint64_t> matrixKeys;
    std::unordered_set<void*> captured;     // the frame's first capture of a resource is the one kept
    Counters counts;
    uint32_t lists = 0, discardedLists = 0, partialLists = 0;
};

struct OwnObjects
{
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    uint64_t fenceValue = 0;
    uint64_t listBusyUntil = 0;  // the fence value that covers the list's last submission
};

struct Core
{
    SRWLOCK listsLock = SRWLOCK_INIT;
    std::unordered_map<void*, std::unique_ptr<ListState>> lists;

    // Guards everything below it. Taken after a ListState's lock, never before.
    std::mutex mutex;
    std::unordered_map<void*, uint32_t> resourceIds;
    std::unordered_map<uint32_t, TextureInfo> textures;
    std::unordered_set<void*> refreshed;
    std::unordered_set<uint32_t> backBufferIds;
    FrameLog frame;
    uint32_t discardedBeforeWindow = 0;
    std::vector<std::unique_ptr<ReadbackSlot>> readback;
    std::vector<std::unique_ptr<ReadbackSlot>> parkedReadback;
    std::vector<OwnObjects> parkedOwn;
    ID3D12Fence* captureFence = nullptr;
    uint32_t mainDepthId = 0, mainDepthDraws = 0;
    std::array<uint32_t, census_policy::kMaxVelocityCandidates> velocityIds{};

    // Only the presenting thread, and Attach and Detach.
    OwnObjects own;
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

class SrwShared
{
public:
    explicit SrwShared(SRWLOCK& lock) noexcept : lock_(lock) { AcquireSRWLockShared(&lock_); }
    ~SrwShared() { ReleaseSRWLockShared(&lock_); }
    SrwShared(const SrwShared&) = delete;
    SrwShared& operator=(const SrwShared&) = delete;
private:
    SRWLOCK& lock_;
};

// ---- shared with the game's rendering threads ----
inline std::atomic<bool> gRecording{false};       // lists Reset now are tracked
inline std::atomic<bool> gWindow{false};          // submissions now belong to the sampled frame
inline std::atomic<bool> gCaptureArmed{false};    // this run is a burst: candidates are copied
inline std::atomic<int32_t> gOutstanding{0};      // captures a list still holds; Reset and submit keep being watched for them
inline std::atomic<uint64_t> gEpoch{0};
inline std::atomic<int64_t> gScanBudget{0};
inline std::atomic<ID3D12Device*> gDevice{nullptr};
inline std::atomic<ID3D12CommandQueue*> gQueue{nullptr};
inline thread_local int tInside = 0;
// Set once before any hook can run, and the same pointer after that.
inline Core storage;
inline Core* const gCore = &storage;

// Identity only. Changed only while nothing is being recorded, so a capture never sees a half-updated candidate set.
inline std::atomic<void*> gMainDepth{nullptr};
inline std::atomic<uint32_t> gMainDepthFormat{0};
inline std::array<std::atomic<void*>, census_policy::kMaxVelocityCandidates> gVelocity{};
inline std::array<std::atomic<uint32_t>, census_policy::kMaxVelocityCandidates> gVelocityFormat{};
enum class Phase { eIdle, eLeadIn, eWindow };
inline Writer* gWriter = nullptr;
inline Phase gPhase = Phase::eIdle;
inline bool gRunBurst = false;
inline uint32_t gRunFramesLeft = 0;
inline uint32_t gBurstNumber = 0, gBurstIndex = 0;
inline uint64_t gSampledFrames = 0, gDiscardedLists = 0, gPartialLists = 0, gFenceTimeouts = 0;
inline Counters gTotals;
struct InsideScope
{
    InsideScope() noexcept { ++tInside; }
    ~InsideScope() { --tInside; }
    InsideScope(const InsideScope&) = delete;
    InsideScope& operator=(const InsideScope&) = delete;
};
inline ListState* StateOf(const void* list) noexcept
try
{
    Core& core = *gCore;
    SrwShared guard(core.listsLock);
    const auto found = core.lists.find(const_cast<void*>(list));
    if (found == core.lists.end()) return nullptr;
    return found->second->ours.load(std::memory_order_relaxed) ? found->second.get() : nullptr;
}
catch (...) { return nullptr; }

inline ListState* EnsureState(ID3D12GraphicsCommandList* list)
{
    Core& core = *gCore;
    void* const key = list;
    {
        SrwShared guard(core.listsLock);
        const auto found = core.lists.find(key);
        if (found != core.lists.end()) return found->second.get();
    }
    auto fresh = std::make_unique<ListState>();
    SrwExclusive guard(core.listsLock);
    if (core.lists.size() >= kMaxListStates && !core.lists.count(key)) return nullptr;
    return core.lists.try_emplace(key, std::move(fresh)).first->second.get();
}

// Under the core mutex.
inline uint32_t ResourceIdLocked(void* resource)
{
    Core& core = *gCore;
    return core.resourceIds.try_emplace(resource, uint32_t(core.resourceIds.size() + 1)).first->second;
}

// Separate because a resource pointer from a stale table entry could in principle be gone: structured exception handling
// can't share a function with objects that need unwinding.
inline bool SafeDescribe(ID3D12Resource* resource, D3D12_RESOURCE_DESC& desc, D3D12_HEAP_PROPERTIES* heap) noexcept
{
    __try
    {
        desc = resource->GetDesc();
        if (heap && FAILED(resource->GetHeapProperties(heap, nullptr))) heap->Type = D3D12_HEAP_TYPE(0);   // a reserved resource has none
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

inline uint32_t IdOf(ID3D12Resource* resource)
{
    if (!resource) return 0;
    Core& core = *gCore;
    std::lock_guard lock(core.mutex);
    const uint32_t id = ResourceIdLocked(resource);
    if (core.refreshed.insert(resource).second)
    {
        D3D12_RESOURCE_DESC desc{};
        D3D12_HEAP_PROPERTIES heap{};
        if (SafeDescribe(resource, desc, &heap) && desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D)
            core.textures[id] = TextureInfo{uint32_t(desc.Width), desc.Height, uint32_t(desc.Format), desc.SampleDesc.Count, desc.MipLevels,
                uint32_t(desc.Flags), uint32_t(heap.Type)};
    }
    return id;
}

inline bool CandidateOf(const void* resource, DumpKind& kind, DXGI_FORMAT& viewFormat) noexcept
{
    if (!resource) return false;
    if (resource == gMainDepth.load(std::memory_order_relaxed))
    {
        kind = DumpKind::eDepth;
        viewFormat = DXGI_FORMAT(gMainDepthFormat.load(std::memory_order_relaxed));
        return true;
    }
    for (size_t index = 0; index < gVelocity.size(); ++index)
        if (resource == gVelocity[index].load(std::memory_order_relaxed))
        {
            kind = DumpKind::eRg;
            viewFormat = DXGI_FORMAT(gVelocityFormat[index].load(std::memory_order_relaxed));
            return true;
        }
    return false;
}

// Under the core mutex. The GPU may still be copying into the slot, or may yet (the list could be submitted again).
inline void RetireLocked(const PendingCapture& capture) noexcept
{
    capture.slot->inUse = false;
    capture.slot->needsSignal = true;
    gOutstanding.fetch_sub(1, std::memory_order_acq_rel);
}

// With the list's lock held.
inline void RetireCaptures(ListState& state)
{
    if (state.captures.empty()) return;
    std::lock_guard lock(gCore->mutex);
    for (const PendingCapture& capture : state.captures) RetireLocked(capture);
    state.captures.clear();
}

inline ReadbackSlot* AcquireReadback(UINT64 bytes)
{
    if (bytes > kMaxReadbackBytes) return nullptr;
    Core& core = *gCore;
    std::lock_guard lock(core.mutex);
    ID3D12Device* const device = gDevice.load(std::memory_order_acquire);
    if (!device) return nullptr;
    const uint64_t completed = core.captureFence ? core.captureFence->GetCompletedValue() : 0;
    ReadbackSlot* best = nullptr;
    for (const auto& slot : core.readback)
        if (!slot->inUse && !slot->needsSignal && !slot->quarantined && slot->fence <= completed && slot->bytes >= bytes
            && (!best || slot->bytes < best->bytes))
            best = slot.get();
    if (!best)
    {
        if (core.readback.size() >= kMaxReadback) return nullptr;
        uint64_t total = bytes;
        for (const auto& slot : core.readback) total += slot->bytes;
        if (total > kMaxReadbackBytes) return nullptr;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = bytes;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> buffer;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer))))
            return nullptr;
        auto fresh = std::make_unique<ReadbackSlot>();
        fresh->buffer = std::move(buffer);
        fresh->bytes = bytes;
        best = fresh.get();
        core.readback.push_back(std::move(fresh));
    }
    best->inUse = true;
    gOutstanding.fetch_add(1, std::memory_order_acq_rel);
    return best;
}

// Whatever the runtime names the depth plane of a D24 format, its texels are 24-bit depth in the low bytes of 32 bits.
inline DXGI_FORMAT PlaneFormat(DXGI_FORMAT resource, DXGI_FORMAT footprint) noexcept
{
    switch (resource)
    {
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    default:
        return footprint;
    }
}

// The footprint's format when the policy can read it for this kind (depth plane 0 has its own). Otherwise a typeless colour
// target's view says what its bytes are, when the layout matches.
inline DXGI_FORMAT ReadFormat(DumpKind kind, DXGI_FORMAT footprint, DXGI_FORMAT view) noexcept
{
    const uint32_t texelBytes = census_policy::TexelBytes(footprint);
    if (texelBytes && census_policy::SupportsKind(kind, footprint)) return footprint;
    if (texelBytes && view != DXGI_FORMAT_UNKNOWN && census_policy::TexelBytes(view) == texelBytes && census_policy::SupportsKind(kind, view)) return view;
    return DXGI_FORMAT_UNKNOWN;
}

inline void MarkUnreliable(ListState& state, ID3D12Resource* resource, const char* reason)
{
    if (std::find(state.unreliable.begin(), state.unreliable.end(), resource) != state.unreliable.end()) return;
    state.unreliable.push_back(resource);
    state.skips.push_back(SkippedDump{IdOf(resource), reason});
}

// Right after the game's own barrier, on the game's list: from the state the game just put it in, to copy source, copy
// subresource 0 into a readback buffer, and back. Only barriers and a copy.
inline void CaptureOnList(ID3D12GraphicsCommandList* list, ListState& state, ID3D12Resource* resource, D3D12_RESOURCE_STATES after, DumpKind kind, DXGI_FORMAT view)
{
    if (std::find(state.capturedHere.begin(), state.capturedHere.end(), resource) != state.capturedHere.end()) return;
    state.capturedHere.push_back(resource);
    if (std::find(state.unreliable.begin(), state.unreliable.end(), resource) != state.unreliable.end()) return;
    const uint32_t id = IdOf(resource);
    if (state.predicated) { state.skips.push_back(SkippedDump{id, "predicated"}); return; }
    D3D12_RESOURCE_DESC desc{};
    if (!SafeDescribe(resource, desc, nullptr) || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return;
    if (desc.SampleDesc.Count > 1) { state.skips.push_back(SkippedDump{id, "msaa"}); return; }
    ID3D12Device* const device = gDevice.load(std::memory_order_acquire);
    if (!device) return;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 total = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &total);
    const DXGI_FORMAT format = ReadFormat(kind, PlaneFormat(desc.Format, layout.Footprint.Format), view);
    if (format == DXGI_FORMAT_UNKNOWN || !total || total == UINT64_MAX
        || uint64_t(layout.Footprint.RowPitch) < uint64_t(layout.Footprint.Width) * census_policy::TexelBytes(format))
    {
        state.skips.push_back(SkippedDump{id, "format"});
        return;
    }
    ReadbackSlot* const slot = AcquireReadback(total);
    if (!slot) { state.skips.push_back(SkippedDump{id, "capacity"}); return; }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = 0;
    barrier.Transition.StateBefore = after;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    // A read state that already includes copy source (GENERIC_READ, say) needs no transition.
    const bool transition = (UINT(after) & UINT(D3D12_RESOURCE_STATE_COPY_SOURCE)) == 0;
    if (transition) list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = slot->buffer.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = layout;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = resource;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    source.SubresourceIndex = 0;
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    if (transition)
    {
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        barrier.Transition.StateAfter = after;
        list->ResourceBarrier(1, &barrier);
    }

    PendingCapture capture{};
    capture.slot = slot;
    capture.resource = resource;
    capture.id = id;
    capture.kind = kind;
    capture.format = format;
    capture.pass = int32_t(state.passes.size()) - 1;
    capture.width = layout.Footprint.Width;
    capture.height = layout.Footprint.Height;
    capture.rowPitch = layout.Footprint.RowPitch;
    capture.bytes = total;
    state.captures.push_back(capture);
}

inline void OnBarriers(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state || !barriers) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    if (!state->open) return;
    state->counts.barriers += count;
    if (!gCaptureArmed.load(std::memory_order_acquire) || state->type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    for (UINT index = 0; index < count; ++index)
    {
        const D3D12_RESOURCE_BARRIER& barrier = barriers[index];
        if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || (barrier.Flags & D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY)) continue;
        const D3D12_RESOURCE_TRANSITION_BARRIER& transition = barrier.Transition;
        if (!(UINT(transition.StateBefore) & kWriteStates) || (UINT(transition.StateAfter) & kWriteStates)) continue;
        if (transition.Subresource != 0 && transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) continue;
        DumpKind kind{};
        DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
        if (!CandidateOf(transition.pResource, kind, view)) continue;
        // A later barrier in the same call moves it on, so this entry's state isn't the one left behind.
        bool superseded = false;
        for (UINT later = index + 1; later < count && !superseded; ++later)
            superseded = barriers[later].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION && barriers[later].Transition.pResource == transition.pResource;
        if (superseded) continue;
        CaptureOnList(list, *state, transition.pResource, transition.StateAfter, kind, view);
    }
}
catch (...) {}

inline void OnRenderPassEnd(ID3D12GraphicsCommandList* list) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    if (!state->open) return;
    state->bound = Binding{};
    state->bindingCurrent = false;
}
catch (...) {}

// Enhanced barriers leave no legacy state to base a capture on. They are counted, and a candidate they touch isn't captured.
inline void OnEnhancedBarrier(ID3D12GraphicsCommandList* list, UINT32 groups, const D3D12_BARRIER_GROUP* barriers) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state || !barriers) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    if (!state->open) return;
    const bool armed = gCaptureArmed.load(std::memory_order_acquire);
    for (UINT32 group = 0; group < groups; ++group)
    {
        state->counts.enhancedBarriers += barriers[group].NumBarriers;
        if (!armed || barriers[group].Type != D3D12_BARRIER_TYPE_TEXTURE || !barriers[group].pTextureBarriers) continue;
        for (UINT32 index = 0; index < barriers[group].NumBarriers; ++index)
        {
            ID3D12Resource* const resource = barriers[group].pTextureBarriers[index].pResource;
            DumpKind kind{};
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
            if (CandidateOf(resource, kind, format)) MarkUnreliable(*state, resource, "enhanced_barrier");
        }
    }
}
catch (...) {}

inline void OnReset(ID3D12GraphicsCommandList* list) noexcept
try
{
    const D3D12_COMMAND_LIST_TYPE type = list->GetType();
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE) return;
    const bool armed = gRecording.load(std::memory_order_acquire);
    ListState* const state = armed ? EnsureState(list) : StateOf(list);
    if (!state) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    RetireCaptures(*state);    // never submitted, or submitted and finished with
    state->passes.clear();
    state->matrices.clear();
    state->skips.clear();
    state->capturedHere.clear();
    state->unreliable.clear();
    state->counts = Counters{};
    state->bound = Binding{};
    state->bindingCurrent = false;
    state->predicated = false;
    state->lastRootCbv = 0;
    state->pendingConstants.clear();
    state->closed = false;
    state->open = armed;
    state->type = type;
    state->epoch = gEpoch.load(std::memory_order_acquire);
    if (armed)
    {
        ComPtr<ID3D12Device> device;
        state->ours.store(SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&device))) && device.Get() == gDevice.load(std::memory_order_acquire), std::memory_order_relaxed);
    }
}
catch (...) {}

inline void OnClose(ID3D12GraphicsCommandList* list) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state) return;
    SrwExclusive guard(state->lock);
    if (state->open)
    {
        state->open = false;
        state->closed = true;
    }
}
catch (...) {}

inline Pass& NewPass(ListState& state)
{
    state.passes.emplace_back();
    state.bindingCurrent = false;
    return state.passes.back();
}

inline void FillBinding(Pass& pass, const Binding& bound)
{
    for (int slot = 0; slot < 8; ++slot)
    {
        if (!bound.rtv[slot].resource) continue;
        pass.rtv[slot] = IdOf(bound.rtv[slot].resource);
        pass.rtvResource[slot] = bound.rtv[slot].resource;
        pass.rtvFormat[slot] = bound.rtv[slot].format;
    }
    if (bound.dsv.resource)
    {
        pass.dsv = IdOf(bound.dsv.resource);
        pass.dsvResource = bound.dsv.resource;
        pass.dsvFormat = bound.dsv.format;
    }
}

enum class Work { eDraw, eDispatch, eIndirect, eBundle };

inline void OnWork(ID3D12GraphicsCommandList* list, Work work, UINT count, UINT instances, UINT calls) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    if (!state->open) return;
    // The root updates precede this work item, even if a different stage
    // uses them later. Keep the event order; don't infer shader consumption.
    const auto bindings = [&](Pass& pass) {
        for (RootUpdate& binding : state->pendingConstants)
        {
            binding.beforeWork = pass.draws + pass.dispatches;
            pass.constants.push_back(binding);
        }
        state->pendingConstants.clear();
    };
    bool compute = work == Work::eDispatch;
    if (work == Work::eIndirect)
    {
        // Whether it draws or dispatches is in its command signature, which isn't tracked: a bound target is the best evidence.
        ++state->counts.indirect;
        bool targets = state->bound.dsvHandle != 0;
        for (const SIZE_T handle : state->bound.rtvHandle) targets = targets || handle != 0;
        compute = !targets;
    }
    else if (work == Work::eBundle) ++state->counts.bundles;

    Pass* pass = state->passes.empty() ? nullptr : &state->passes.back();
    if (compute)
    {
        if (!pass || !pass->compute)
        {
            pass = &NewPass(*state);
            pass->compute = true;
            pass->fullscreen = false;
        }
        bindings(*pass);
        pass->dispatches += calls;
        return;
    }
    if (!pass || pass->compute || !state->bindingCurrent)
    {
        pass = &NewPass(*state);
        FillBinding(*pass, state->bound);
        state->bindingCurrent = true;
    }
    bindings(*pass);
    pass->draws += calls;
    pass->indices += uint64_t(count) * instances;
    if (work != Work::eDraw || !census_policy::FullscreenDraw(count, instances)) pass->fullscreen = false;
}
catch (...) {}

inline void OnOp(ID3D12GraphicsCommandList* list, const char* kind, ID3D12Resource* destination, ID3D12Resource* source) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    if (!state->open) return;
    if (state->passes.empty()) NewPass(*state);
    state->passes.back().ops.push_back(Op{kind, IdOf(destination), IdOf(source)});
}
catch (...) {}

inline void OnPredication(ID3D12GraphicsCommandList* list, bool predicated) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state) return;
    SrwExclusive guard(state->lock);
    state->predicated = predicated;
}
catch (...) {}

struct MatrixHit { uint32_t offset; census_policy::MatrixClass kind; float values[16]; };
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

inline void OnRootCbv(ID3D12GraphicsCommandList* list, uint32_t stages, uint32_t parameter,
    ID3D12Resource* owner, uint64_t offset, uint64_t length) noexcept
try
{
    ListState* const state = StateOf(list);
    if (!state || !owner) return;
    InsideScope inside;
    SrwExclusive guard(state->lock);
    if (!state->open) return;
    D3D12_RESOURCE_DESC desc{};
    D3D12_HEAP_PROPERTIES heap{};
    if (!SafeDescribe(owner, desc, &heap) || desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || offset >= desc.Width) return;
    const uint64_t available = (std::min)(length, desc.Width - offset);
    uint32_t id;
    {
        std::lock_guard lock(gCore->mutex);
        id = ResourceIdLocked(owner);
    }
    state->pendingConstants.push_back({stages, parameter, id, offset, available, uint32_t(heap.Type), uint32_t(heap.CPUPageProperty)});
    // GPU_UPLOAD has ABI value 5. The symbol isn't present in older Windows SDKs.
    // A CUSTOM heap may be CPU-visible and still receive GPU writes. Describe
    // that binding without racing the GPU or borrowing the game's write pointer.
    constexpr auto kGpuUpload = static_cast<D3D12_HEAP_TYPE>(5);
    if (heap.Type != D3D12_HEAP_TYPE_UPLOAD && heap.Type != kGpuUpload) { ++state->counts.unmappedRootCbvs; return; }
    const auto address = owner->GetGPUVirtualAddress() + offset;
    if (address == state->lastRootCbv || state->matrices.size() >= kMatricesPerList) return;
    state->lastRootCbv = address;
    const uint64_t budget = (std::min<uint64_t>)(available, kScanBytesPerBinding);
    if (budget < 64 || gScanBudget.fetch_sub(int64_t(budget), std::memory_order_relaxed) < int64_t(budget)) return;
    thread_local std::array<float, kScanBytesPerBinding / sizeof(float)> values;
    const size_t bytes = embedded_fsr2::Source::ReadUpload(owner, offset, budget, values) * sizeof(float);
    if (!bytes) { ++state->counts.unmappedRootCbvs; return; }
    state->pendingConstants.back().scanned = uint32_t(bytes);
    thread_local MatrixHit hits[64];
    const size_t count = ScanMatrices(reinterpret_cast<const uint8_t*>(values.data()), bytes, hits, std::size(hits));
    if (!count) return;
    const uint32_t offsetInMap = uint32_t(offset);
    for (size_t index = 0; index < count && state->matrices.size() < kMatricesPerList; ++index)
    {
        MatrixRecord record{};
        record.buffer = id;
        record.offset = offsetInMap + hits[index].offset;
        record.kind = hits[index].kind;
        std::memcpy(record.values, hits[index].values, sizeof(record.values));
        state->matrices.push_back(record);
    }
}
catch (...) {}
inline void TakeListLocked(ListState& state, bool presentingQueue)
{
    FrameLog& frame = gCore->frame;
    const int32_t base = int32_t(frame.passes.size());
    for (PendingCapture& capture : state.captures)
    {
        if (!presentingQueue)
        {
            // The capture fence is on the presenting queue, so nothing could say when this copy has finished.
            capture.slot->quarantined = true;
            capture.slot->inUse = false;
            gOutstanding.fetch_sub(1, std::memory_order_acq_rel);
            frame.skips.push_back(SkippedDump{capture.id, "queue"});
            continue;
        }
        capture.pass = capture.pass < 0 ? (base > 0 ? base - 1 : -1) : base + capture.pass;
        if (frame.captured.insert(capture.resource).second) frame.captures.push_back(capture);
        else RetireLocked(capture);
    }
    state.captures.clear();
    frame.passes.insert(frame.passes.end(), std::make_move_iterator(state.passes.begin()), std::make_move_iterator(state.passes.end()));
    state.passes.clear();
    frame.skips.insert(frame.skips.end(), state.skips.begin(), state.skips.end());
    state.skips.clear();
    for (const MatrixRecord& record : state.matrices)
    {
        if (frame.matrices.size() >= kMatricesKeptWhileScanning) break;
        if (frame.matrixKeys.insert((uint64_t(record.buffer) << 32) | record.offset).second) frame.matrices.push_back(record);
    }
    state.matrices.clear();
    frame.counts.Add(state.counts);
    state.counts = Counters{};
    ++frame.lists;
}

inline void OnSubmit(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) noexcept
try
{
    if (!lists) return;
    Core& core = *gCore;
    const bool armed = gRecording.load(std::memory_order_acquire);
    const bool window = gWindow.load(std::memory_order_acquire);
    const uint64_t epoch = gEpoch.load(std::memory_order_acquire);
    const bool presentingQueue = queue == gQueue.load(std::memory_order_acquire);
    InsideScope inside;
    for (UINT index = 0; index < count; ++index)
    {
        ID3D12CommandList* const raw = lists[index];
        if (!raw) continue;
        ListState* const state = StateOf(raw);
        if (!state)
        {
            if (window)
            {
                const D3D12_COMMAND_LIST_TYPE type = raw->GetType();
                if (type == D3D12_COMMAND_LIST_TYPE_DIRECT || type == D3D12_COMMAND_LIST_TYPE_COMPUTE)
                {
                    std::lock_guard lock(core.mutex);
                    ++core.frame.partialLists;
                }
            }
            continue;
        }
        SrwExclusive guard(state->lock);
        if (window && armed && state->closed && state->epoch == epoch)
        {
            std::lock_guard lock(core.mutex);
            TakeListLocked(*state, presentingQueue);
            continue;
        }
        RetireCaptures(*state);
        state->passes.clear();
        state->matrices.clear();
        state->skips.clear();
        state->counts = Counters{};
        if (armed)
        {
            std::lock_guard lock(core.mutex);
            if (window) ++core.frame.partialLists;
            else ++core.discardedBeforeWindow;
        }
    }
}
catch (...) {}
inline bool WaitForCaptureFence(uint64_t value) noexcept
{
    OwnObjects& own = gCore->own;
    if (own.fence->GetCompletedValue() == UINT64_MAX) return false;
    if (own.fence->GetCompletedValue() >= value) return true;
    if (FAILED(own.fence->SetEventOnCompletion(value, own.event))) return false;
    WaitForSingleObject(own.event, kFenceWaitMs);
    const auto completed = own.fence->GetCompletedValue();
    return completed != UINT64_MAX && completed >= value;
}

// Under no lock; `fence` is 0 when the Signal failed, so a later one has to cover these.
inline void ReleaseCaptures(const std::vector<PendingCapture>& captures, uint64_t fence)
{
    std::lock_guard lock(gCore->mutex);
    for (const PendingCapture& capture : captures)
    {
        capture.slot->inUse = false;
        capture.slot->needsSignal = fence == 0;
        capture.slot->fence = fence;
        gOutstanding.fetch_sub(1, std::memory_order_acq_rel);
    }
}

inline void NoteBackBuffer(IDXGISwapChain* chain)
{
    ComPtr<IDXGISwapChain3> chain3;
    ComPtr<ID3D12Resource> backBuffer;
    if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain3))) || FAILED(chain->GetBuffer(chain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backBuffer))) || !backBuffer) return;
    const uint32_t id = IdOf(backBuffer.Get());
    std::lock_guard lock(gCore->mutex);
    gCore->backBufferIds.insert(id);
}

// The back buffer before any menu is drawn, on a list of our own: PRESENT to copy source and back. `submitted` says the list went out.
inline void RecordBackBuffer(IDXGISwapChain* chain, std::vector<PendingCapture>& pending, std::vector<SkippedDump>& skipped, bool& submitted)
{
    Core& core = *gCore;
    OwnObjects& own = core.own;
    ComPtr<IDXGISwapChain3> chain3;
    ComPtr<ID3D12Resource> backBuffer;
    if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain3))) || FAILED(chain->GetBuffer(chain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backBuffer))) || !backBuffer) return;
    const uint32_t id = IdOf(backBuffer.Get());
    {
        std::lock_guard lock(core.mutex);
        core.backBufferIds.insert(id);
    }
    D3D12_RESOURCE_DESC desc = backBuffer->GetDesc();
    if (desc.SampleDesc.Count > 1) { skipped.push_back(SkippedDump{id, "msaa"}); return; }
    if (!census_policy::TexelBytes(desc.Format) || !census_policy::SupportsKind(DumpKind::eLuma, desc.Format)) { skipped.push_back(SkippedDump{id, "format"}); return; }
    ID3D12CommandQueue* const queue = gQueue.load(std::memory_order_acquire);
    ID3D12Device* const device = gDevice.load(std::memory_order_acquire);
    if (!queue || !device) return;
    if (own.fence->GetCompletedValue() < own.listBusyUntil) { skipped.push_back(SkippedDump{id, "busy"}); return; }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 total = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &total);
    if (!total || total == UINT64_MAX) { skipped.push_back(SkippedDump{id, "format"}); return; }
    ReadbackSlot* const slot = AcquireReadback(total);
    if (!slot) { skipped.push_back(SkippedDump{id, "capacity"}); return; }
    PendingCapture capture{};
    capture.slot = slot;
    capture.resource = backBuffer.Get();
    capture.id = id;
    capture.kind = DumpKind::eLuma;
    capture.format = desc.Format;
    capture.pass = -1;
    capture.width = layout.Footprint.Width;
    capture.height = layout.Footprint.Height;
    capture.rowPitch = layout.Footprint.RowPitch;
    capture.bytes = total;
    if (FAILED(own.allocator->Reset()) || FAILED(own.list->Reset(own.allocator.Get(), nullptr)))
    {
        ReleaseCaptures({capture}, 0);
        skipped.push_back(SkippedDump{id, "list"});
        return;
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = backBuffer.Get();
    barrier.Transition.Subresource = 0;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    own.list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = slot->buffer.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = layout;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = backBuffer.Get();
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    source.SubresourceIndex = 0;
    own.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    own.list->ResourceBarrier(1, &barrier);
    if (FAILED(own.list->Close()))
    {
        ReleaseCaptures({capture}, 0);
        skipped.push_back(SkippedDump{id, "list"});
        return;
    }
    ID3D12CommandList* const lists[] = {own.list.Get()};
    queue->ExecuteCommandLists(1, lists);
    submitted = true;
    pending.push_back(capture);
}

inline std::string CollectBurst(IDXGISwapChain* chain, uint64_t frame, FrameLog& log)
{
    Core& core = *gCore;
    OwnObjects& own = core.own;
    std::vector<PendingCapture> pending = std::move(log.captures);
    std::vector<SkippedDump> skipped = std::move(log.skips);
    bool submitted = false;
    try { RecordBackBuffer(chain, pending, skipped, submitted); }
    catch (...) {}

    ID3D12CommandQueue* const queue = gQueue.load(std::memory_order_acquire);
    const uint64_t value = ++own.fenceValue;
    const bool signalled = queue && SUCCEEDED(queue->Signal(own.fence.Get(), value));
    if (signalled && submitted) own.listBusyUntil = value;
    if (signalled)
    {
        std::lock_guard lock(core.mutex);
        for (const auto& slot : core.readback)
            if (slot->needsSignal)
            {
                slot->needsSignal = false;
                slot->fence = value;
            }
    }
    const char* failure = nullptr;
    if (!signalled) { failure = "signal"; own.listBusyUntil = UINT64_MAX; }
    else if (!WaitForCaptureFence(value))
    {
        failure = "timeout";
        ++gFenceTimeouts;
    }

    std::string dumps;
    std::unordered_set<uint32_t> written;
    const auto separator = [&dumps] { if (!dumps.empty()) dumps += ','; };
    try
    {
        for (const PendingCapture& dump : pending)
        {
            if (failure) { skipped.push_back(SkippedDump{dump.id, failure}); continue; }
            const D3D12_RANGE readRange{0, SIZE_T(dump.bytes)};
            void* mapped = nullptr;
            if (FAILED(dump.slot->buffer->Map(0, &readRange, &mapped)) || !mapped)
            {
                skipped.push_back(SkippedDump{dump.id, "map"});
                continue;
            }
            const uint32_t decimation = census_policy::Decimation(dump.width);
            std::vector<uint8_t> pixels;
            uint32_t width = 0, height = 0;
            const bool decimated = census_policy::Decimate(dump.kind, static_cast<const uint8_t*>(mapped), dump.rowPitch, dump.width, dump.height,
                dump.format, decimation, pixels, width, height);
            const D3D12_RANGE noWrites{0, 0};
            dump.slot->buffer->Unmap(0, &noWrites);
            if (!decimated)
            {
                skipped.push_back(SkippedDump{dump.id, "format"});
                continue;
            }
            const char* const when = dump.kind == DumpKind::eLuma ? "present" : "first_read";
            char name[96]{};
            snprintf(name, sizeof(name), "b%04u-f%u-%s-r%u-%s.bin", gBurstNumber, gBurstIndex, census_policy::DumpKindName(dump.kind), dump.id, when);
            gWriter->File(std::wstring(name, name + strlen(name)), census_policy::BuildDump(dump.kind, width, height, dump.width, dump.height,
                uint32_t(dump.format), decimation, dump.pass, frame, dump.id, pixels));
            written.insert(dump.id);
            separator();
            Append(dumps, "{\"file\":\"%s\",\"kind\":\"%s\",\"resource\":%u,\"when\":\"%s\",\"w\":%u,\"h\":%u,\"src_w\":%u,\"src_h\":%u,\"src_format\":%u,\"decimation\":%u,\"pass\":%d}",
                name, census_policy::DumpKindName(dump.kind), dump.id, when, width, height, dump.width, dump.height, uint32_t(dump.format), decimation, dump.pass);
        }
    }
    catch (...) { gWriter->Fail("dump_encoding"); }
    ReleaseCaptures(pending, signalled ? value : 0);

    // Each resource and reason once, and nothing for a resource that did get its dump.
    std::vector<SkippedDump> unique;
    for (const SkippedDump& skip : skipped)
    {
        if (written.count(skip.id)) continue;
        bool repeated = false;
        for (const SkippedDump& kept : unique) repeated = repeated || (kept.id == skip.id && !std::strcmp(kept.reason, skip.reason));
        if (!repeated) unique.push_back(skip);
    }
    for (const SkippedDump& skip : unique)
    {
        separator();
        Append(dumps, "{\"resource\":%u,\"skipped\":\"%s\"}", skip.id, skip.reason);
    }
    return dumps;
}

inline void WriteTimeline(uint64_t frame, int burst, int burstIndex, FrameLog& log)
{
    Core& core = *gCore;
    uint64_t draws = 0, dispatches = 0;
    std::unordered_set<uint32_t> referenced;
    const auto note = [&referenced](uint32_t id) { if (id) referenced.insert(id); };
    for (const Pass& pass : log.passes)
    {
        draws += pass.draws;
        dispatches += pass.dispatches;
        for (const uint32_t id : pass.rtv) note(id);
        note(pass.dsv);
        for (const auto& entry : pass.csrv) note(entry.second);
        for (const auto id : pass.uav) note(id);
        for (const Op& op : pass.ops) { note(op.destination); note(op.source); }
    }

    for (const auto id : core.backBufferIds) referenced.insert(id);
    std::string out;
    out.reserve(4096 + log.passes.size() * 256);
    Append(out, "{\"type\":\"timeline\",\"frame\":%llu,\"burst\":%d,\"burst_index\":%d,\"draws\":%llu,\"dispatches\":%llu,\"deferred_lists\":0,",
        static_cast<unsigned long long>(frame), burst, burstIndex, static_cast<unsigned long long>(draws), static_cast<unsigned long long>(dispatches));
    Append(out, "\"lists\":%u,\"discarded_lists\":%u,\"partial_lists\":%u,\"barriers\":%llu,\"render_passes\":%llu,\"enhanced_barriers\":%llu,\"resources\":[",
        log.lists, log.discardedLists, log.partialLists, static_cast<unsigned long long>(log.counts.barriers),
        static_cast<unsigned long long>(log.counts.renderPasses), static_cast<unsigned long long>(log.counts.enhancedBarriers));
    {
        std::lock_guard lock(core.mutex);
        bool first = true;
        for (const uint32_t id : referenced)
        {
            const auto found = core.textures.find(id);
            if (found == core.textures.end()) continue;
            const TextureInfo& info = found->second;
            Append(out, "%s{\"id\":%u,\"w\":%u,\"h\":%u,\"format\":%u,\"samples\":%u,\"mips\":%u,\"bind\":%u,\"usage\":%u,\"backbuffer\":%s}",
                first ? "" : ",", id, info.width, info.height, info.format, info.samples, info.mips, info.bind, info.usage,
                core.backBufferIds.count(id) ? "true" : "false");
            first = false;
        }
    }

    out += "],\"passes\":[";
    for (size_t index = 0; index < log.passes.size(); ++index)
    {
        const Pass& pass = log.passes[index];
        Append(out, "%s{\"i\":%zu,\"rtv\":[", index ? "," : "", index);
        bool firstTarget = true;
        for (const uint32_t id : pass.rtv)
        {
            if (!id) continue;
            Append(out, firstTarget ? "%u" : ",%u", id);
            firstTarget = false;
        }
        Append(out, "],\"dsv\":%d,\"draws\":%u,\"dispatches\":%u,\"indices\":%llu,\"vs\":-1,\"ps\":-1,\"cs\":-1,\"psrv\":[],\"csrv\":",
            pass.dsv ? int(pass.dsv) : -1, pass.draws, pass.dispatches, static_cast<unsigned long long>(pass.indices));
        dx11::WritePairs(out, pass.csrv);
        out += ",\"uav\":";
        dx11::WriteIdList(out, pass.uav);
        out += ",\"root_cbv_updates\":[";
        for (size_t i = 0; i < pass.constants.size(); ++i)
        {
            const RootUpdate& cb = pass.constants[i];
            Append(out, "%s{\"before_work\":%u,\"stages\":%u,\"parameter\":%u,\"buffer\":%u,\"offset\":%llu,"
                "\"bytes\":%llu,\"heap\":%u,\"cpu_page\":%u,\"scanned\":%u}", i ? "," : "", cb.beforeWork, cb.stages,
                cb.parameter, cb.buffer, static_cast<unsigned long long>(cb.offset), static_cast<unsigned long long>(cb.bytes),
                cb.heap, cb.cpuPage, cb.scanned);
        }
        out += "],";
        Append(out, "\"fullscreen\":%s,\"deferred\":false,\"ops\":[", pass.fullscreen && pass.draws ? "true" : "false");
        for (size_t opIndex = 0; opIndex < pass.ops.size(); ++opIndex)
        {
            const Op& op = pass.ops[opIndex];
            Append(out, "%s{\"op\":\"%s\",\"dst\":%u", opIndex ? "," : "", op.kind, op.destination);
            if (op.source) Append(out, ",\"src\":%u", op.source);
            out += '}';
        }
        out += "]}";
    }

    std::vector<MatrixRecord> matrices = std::move(log.matrices);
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

// Runs once a run has ended, so a capture never meets candidates that are changing under it.
inline void UpdateCandidates(IDXGISwapChain* chain, const std::vector<Pass>& passes)
{
    DXGI_SWAP_CHAIN_DESC swapDesc{};
    if (FAILED(chain->GetDesc(&swapDesc))) return;
    const uint32_t outputWidth = swapDesc.BufferDesc.Width, outputHeight = swapDesc.BufferDesc.Height;

    struct DepthUse { uint32_t id = 0, draws = 0; DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; };
    std::unordered_map<void*, DepthUse> depthUses;
    for (const Pass& pass : passes)
        if (pass.dsvResource)
        {
            DepthUse& use = depthUses[pass.dsvResource];
            use.id = pass.dsv;
            use.draws += pass.draws;
            use.format = pass.dsvFormat;
        }

    Core& core = *gCore;
    std::lock_guard lock(core.mutex);
    const auto usable = [&](uint32_t id) {
        const auto found = core.textures.find(id);
        return found != core.textures.end() && census_policy::AspectMatches(found->second.width, found->second.height, outputWidth, outputHeight)
            && census_policy::LargeEnough(found->second.width, outputWidth);
    };
    void* best = nullptr;
    DepthUse bestUse{};
    for (const auto& item : depthUses)
        if (item.second.draws > bestUse.draws && usable(item.second.id))
        {
            best = item.first;
            bestUse = item.second;
        }
    gMainDepth.store(best, std::memory_order_relaxed);
    gMainDepthFormat.store(uint32_t(bestUse.format), std::memory_order_relaxed);
    core.mainDepthId = bestUse.id;
    core.mainDepthDraws = bestUse.draws;

    std::array<void*, census_policy::kMaxVelocityCandidates> velocity{};
    std::array<uint32_t, census_policy::kMaxVelocityCandidates> formats{};
    core.velocityIds.fill(0);
    size_t count = 0;
    // Two-channel targets first, then the RGBA16F ones.
    for (const bool twoChannel : {true, false})
        for (const Pass& pass : passes)
            for (uint32_t slot = 0; slot < 8 && count < velocity.size(); ++slot)
            {
                void* const resource = pass.rtvResource[slot];
                if (!resource || census_policy::IsTwoChannelFormat(pass.rtvFormat[slot]) != twoChannel) continue;
                if (!census_policy::IsVelocityCandidate(pass.rtvFormat[slot], slot, pass.draws) || !usable(pass.rtv[slot])) continue;
                if (std::find(velocity.begin(), velocity.begin() + count, resource) != velocity.begin() + count) continue;
                velocity[count] = resource;
                formats[count] = uint32_t(pass.rtvFormat[slot]);
                core.velocityIds[count] = pass.rtv[slot];
                ++count;
            }
    for (size_t index = 0; index < velocity.size(); ++index)
    {
        gVelocity[index].store(velocity[index], std::memory_order_relaxed);
        gVelocityFormat[index].store(formats[index], std::memory_order_relaxed);
    }
}

inline void FinishSample(IDXGISwapChain* chain, uint64_t frame, std::vector<Pass>& passes)
{
    Core& core = *gCore;
    FrameLog log;
    {
        std::lock_guard lock(core.mutex);
        log = std::move(core.frame);
        core.frame = FrameLog{};
        log.discardedLists = core.discardedBeforeWindow;
        core.discardedBeforeWindow = 0;
    }
    ++gSampledFrames;
    gDiscardedLists += log.discardedLists;
    gPartialLists += log.partialLists;
    gTotals.Add(log.counts);

    const bool burst = gRunBurst;
    std::string dumps;
    if (burst) dumps = CollectBurst(chain, frame, log);
    else NoteBackBuffer(chain);
    WriteTimeline(frame, burst ? int(gBurstNumber) : -1, burst ? int(gBurstIndex) : -1, log);
    if (burst)
    {
        std::string line;
        Append(line, "{\"type\":\"burst\",\"burst\":%u,\"index\":%u,\"frame\":%llu,\"dumps\":[", gBurstNumber, gBurstIndex, static_cast<unsigned long long>(frame));
        line += dumps;
        line += "]}";
        gWriter->Line(std::move(line));
        ++gBurstIndex;
    }
    passes = std::move(log.passes);
}
// Clears anything a submit racing the last window's close left behind.
inline void ClearFrameLog()
{
    Core& core = *gCore;
    std::lock_guard lock(core.mutex);
    for (const PendingCapture& capture : core.frame.captures) RetireLocked(capture);
    core.frame = FrameLog{};
}

inline void BeginRun(bool burst, uint32_t frames)
{
    ClearFrameLog();
    {
        std::lock_guard lock(gCore->mutex);
        gCore->refreshed.clear();
        gCore->discardedBeforeWindow = 0;
    }
    gScanBudget.store(kScanBytesPerFrame, std::memory_order_relaxed);
    gEpoch.fetch_add(1, std::memory_order_acq_rel);
    gRunBurst = burst;
    gRunFramesLeft = frames;
    gPhase = Phase::eLeadIn;
    gCaptureArmed.store(burst, std::memory_order_release);
    gRecording.store(true, std::memory_order_release);
}

inline void OpenWindow()
{
    ClearFrameLog();
    gScanBudget.store(kScanBytesPerFrame, std::memory_order_relaxed);
    gWindow.store(true, std::memory_order_release);
    gPhase = Phase::eWindow;
}

inline void StopRecording() noexcept
{
    gWindow.store(false, std::memory_order_release);
    gCaptureArmed.store(false, std::memory_order_release);
    gRecording.store(false, std::memory_order_release);
    gPhase = Phase::eIdle;
}
inline bool CreateOwnObjects(ID3D12Device* device)
{
    Core& core = *gCore;
    OwnObjects own;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&own.allocator)))
        || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, own.allocator.Get(), nullptr, IID_PPV_ARGS(&own.list)))
        || FAILED(own.list->Close())
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&own.fence))))
        return false;
    own.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!own.event) return false;
    core.own = std::move(own);
    std::lock_guard lock(core.mutex);
    core.captureFence = core.own.fence.Get();
    return true;
}

// Under the session lock, recording stopped. Anything the GPU, or a list not yet submitted, may still use is parked for good
// rather than freed. Otherwise everything goes, so the device isn't kept alive by objects of ours.
inline void DropCaptureObjects()
{
    Core& core = *gCore;
    OwnObjects& own = core.own;
    ClearFrameLog();
    bool quiet = gOutstanding.load(std::memory_order_acquire) == 0;
    {
        std::lock_guard lock(core.mutex);
        core.captureFence = nullptr;
        for (const auto& slot : core.readback) quiet = quiet && !slot->quarantined;
    }
    ID3D12CommandQueue* const queue = gQueue.load(std::memory_order_acquire);
    if (quiet && own.fence)
    {
        const uint64_t value = ++own.fenceValue;
        quiet = queue && SUCCEEDED(queue->Signal(own.fence.Get(), value)) && WaitForCaptureFence(value);
    }
    {
        std::lock_guard lock(core.mutex);
        if (quiet)
        {
            core.readback.clear();
            if (own.event) CloseHandle(own.event);
            own = OwnObjects{};
        }
        else
        {
            for (auto& slot : core.readback) core.parkedReadback.push_back(std::move(slot));
            core.readback.clear();
            if (own.fence) core.parkedOwn.push_back(std::move(own));
            own = OwnObjects{};
        }
    }
}

}  // namespace dx12
