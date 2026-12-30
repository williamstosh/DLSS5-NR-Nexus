#pragma once
#include "frayxel_d3d12.h"
#include "frayxel_rt.h"

#ifdef __cplusplus
extern "C" {
#endif
typedef struct FxRtStream12 FxRtStream12;
// Serialize calls. Use one ordered compute-capable queue, outside render passes.
// Single-mip/layer/sample textures. Current: NON_PIXEL_SHADER_RESOURCE.
// Outputs: UNORDERED_ACCESS. Resource states restored on return.
// BGRA8 requires RGBA8 output. Other SDR formats match. Rebind compute state.
typedef struct FxRtInput12 {
    uint32_t structSize, flags, multiplier, outputMask;
    uint64_t frameId, timestampNs;
    uint32_t slot; // 0..2, must have retired before reuse
    ID3D12GraphicsCommandList *commands;
    ID3D12Resource *current;
    ID3D12Resource *outputs[FX_MAX_OUTPUTS]; // null iff bit i is clear, time (i+1)/multiplier
} FxRtInput12;

typedef struct FxRtApi12 {
    uint32_t structSize, abiVersion;
    int32_t (*getCaps)(ID3D12CommandQueue *, FxRtCaps *);
    // FLOW only. Budget covers live scratch + history images, zero = unlimited.
    int32_t (*create)(ID3D12CommandQueue *, const FxRtConfig *, uint64_t imageBudgetBytes, FxRtStream12 **);
    int32_t (*queryFormat)(FxRtStream12 *, uint32_t format, uint32_t *flags);
    // OK/WARMUP/HISTORY_ONLY stage one frame. NOT_READY records nothing.
    int32_t (*record)(FxRtStream12 *, const FxRtInput12 *, FxRtResult *);
    // Call after queue submission with a completion fence covering the work.
    int32_t (*submitted)(FxRtStream12 *, uint32_t slot, ID3D12Fence *, uint64_t value);
    // Only for discarded, never submitted commands. Never replay a recording.
    int32_t (*cancel)(FxRtStream12 *, uint32_t slot);
    // Nonblocking. Keep fence and resources alive until OK, then reset fence.
    int32_t (*retire)(FxRtStream12 *, uint32_t slot);
    int32_t (*reset)(FxRtStream12 *);
    void (*destroy)(FxRtStream12 *); // only after GPU completion
    const char *(*lastError)(void);
    int32_t (*pollTiming)(FxRtStream12 *, FxRtTiming *); // available after retire
    uint64_t (*imageBytes)(FxRtStream12 *);
} FxRtApi12;

typedef int32_t (*FxRtGetApi12Fn)(uint32_t requestedAbi, FxRtApi12 *api);
// Optional standalone export. Check FXRT_CAP_PHASES and resolve from the stream's DLL.
typedef int32_t (*FxRtRecordPhases12Fn)(FxRtStream12 *stream, const FxRtInput12 *input,
    const FxRtPhases *phases, FxRtResult *result);
FX12_API int32_t fxRecordPhasesD3D12(FxRtStream12 *stream, const FxRtInput12 *input,
    const FxRtPhases *phases, FxRtResult *result);

// Optional FXRT_CAP_TYPED_VIEWS. Pass explicit typed DXGI formats for the
// input SRV and output UAVs. Null phases uses ordinary multiplier/mask rules.
typedef int32_t (*FxRtRecordViews12Fn)(FxRtStream12*, const FxRtInput12*, uint32_t inputFormat,
    uint32_t outputFormat, const FxRtPhases*, FxRtResult*);
FX12_API int32_t fxRecordViewsD3D12(FxRtStream12*, const FxRtInput12*, uint32_t inputFormat,
    uint32_t outputFormat, const FxRtPhases*, FxRtResult*);

// Check FXRT_CAP_CACHED_FLOW. See the split FLOW contract in frayxel_rt.h.
typedef int32_t (*FxRtRecordFlow12Fn)(FxRtStream12*, const FxRtInput12*, FxRtResult*);
FX12_API int32_t fxRecordFlowD3D12(FxRtStream12*, const FxRtInput12*, FxRtResult*);
typedef int32_t (*FxRtRecordCompose12Fn)(FxRtStream12*, const FxRtInput12*, const FxRtPhases*, FxRtResult*);
FX12_API int32_t fxRecordComposeD3D12(FxRtStream12*, const FxRtInput12*, const FxRtPhases*, FxRtResult*);

// Optional Nexus extension. Default true. Serialize with record/submitted;
// a staged, not yet submitted batch returns NOT_READY. History stays valid.
typedef int32_t (*FxRtSetNexusHudProtection12Fn)(FxRtStream12*, uint32_t enabled);
FX12_API int32_t fxSetNexusHudProtectionD3D12(FxRtStream12*, uint32_t enabled);

FX12_API int32_t fxGetRealtimeApiD3D12(uint32_t requestedAbi, FxRtApi12 *api);
#ifdef __cplusplus
}
#endif
