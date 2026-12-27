// SPDX-License-Identifier: MIT
// These DX11 entries do not run the upstream lens solve or its truth
// diagnostics. Keep their b0 layout and reuse its reserved rows locally.
#define AUDIT_JITTER_UV lens.xy
#define AUDIT_COMPARE_PHASE ((truth.z & 1u) != 0u)
#define AUDIT_REMOVE_PHASE ((truth.z & 2u) != 0u)
#define AUDIT_RECEIPT_TAG truth.w
