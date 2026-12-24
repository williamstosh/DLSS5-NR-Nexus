#pragma once
#include "frayxel.h"
#include <d3d12.h>
#ifdef FX12_BUILD
#define FX12_API __declspec(dllexport)
#else
#define FX12_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif
enum { FX12_SLOT_COUNT = 3 };
typedef struct FxD3D12 FxD3D12;
// Initial bindings for slot 0, 2..6x. Two single-mip SDR textures of equal size and format.
// RGBA8, RGB10A2, RGBA16 UNORM or RGBA16F. BGRA8 input uses RGBA8 output.
// Supply exactly multiplier-1 distinct matching UAV textures. Optional 121
// finite weights for 2x only, copied on creation. Context retains resources.
FX12_API FxD3D12* fxCreateD3D12(ID3D12Device* device, ID3D12Resource* a, ID3D12Resource* b,
                               unsigned multiplier, ID3D12Resource* const* outputs,
                               unsigned outputCount, const float* weights);
// Limit only device memory allocated for internal scratch images, including
// alignment, all live slots and transient replacement storage. Zero = unlimited.
// The original creator uses zero. Reject over-budget binds without evicting
// any slot. Lowering the cap below current usage fails and keeps the old cap.
FX12_API FxD3D12* fxCreateBudgetedD3D12(ID3D12Device* device, ID3D12Resource* a, ID3D12Resource* b,
                               unsigned multiplier, ID3D12Resource* const* outputs,
                               unsigned outputCount, const float* weights, UINT64 limitBytes);
// Explicit FX_COLOR_* encoding. HDR requires null weights and matching textures.
FX12_API FxD3D12* fxCreateD3D12Ex(ID3D12Device* device, ID3D12Resource* a, ID3D12Resource* b,
                               unsigned multiplier, ID3D12Resource* const* outputs,
                               unsigned outputCount, const float* weights, UINT64 limitBytes, unsigned color);
FX12_API int fxSetScratchLimitD3D12(FxD3D12* context, UINT64 limitBytes);
// Current scratch bytes, or zero for a null context.
FX12_API UINT64 fxScratchBytesD3D12(const FxD3D12* context);

// Record on the host's open DIRECT/COMPUTE list outside render passes.
// A/B: NON_PIXEL_SHADER_RESOURCE. Outputs: UNORDERED_ACCESS. States unchanged.
// Rebind host heaps, root signature, parameters and PSO afterwards. Order
// calls on one queue. Host owns external hazards, submission and fences.
FX12_API int fxRecordD3D12(FxD3D12* context, ID3D12GraphicsCommandList* commands);
// Three independent slots, numbered 0..2. The original record function uses 0.
// Bind infers size/format from A, retaining the context multiplier and weights.
// After recording, bind/release requires a fence/value covering ALL prior uses
// of this slot. Pass null and 0 for an unused slot. Do not replay old lists.
// Returns 0 on success, 1 if pending, -1 on error. Failed calls leave bindings
// intact. No waiting or queue submission. Serialize calls on the host.
FX12_API int fxBindD3D12(FxD3D12* context, unsigned slot, ID3D12Resource* a, ID3D12Resource* b,
                         ID3D12Resource* const* outputs, unsigned outputCount,
                         ID3D12Fence* fence, UINT64 value);
FX12_API int fxRecordSlotD3D12(FxD3D12* context, unsigned slot, ID3D12GraphicsCommandList* commands);
FX12_API int fxReleaseSlotD3D12(FxD3D12* context, unsigned slot, ID3D12Fence* fence, UINT64 value);
// Destroy only after GPU completion and after discarding any unsubmitted lists.
FX12_API void fxDestroyD3D12(FxD3D12* context);
FX12_API const char* fxErrorD3D12(void);
#ifdef __cplusplus
}
#endif
