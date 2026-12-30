// SPDX-License-Identifier: MIT
// These entries do not run the upstream lens solve or its truth
// diagnostics. Keep their b0 layout and reuse its reserved rows locally.
#define AUDIT_JITTER_UV lens.xy
#define AUDIT_COMPARE_PHASE ((truth.z & 1u) != 0u)
#define AUDIT_REMOVE_PHASE ((truth.z & 2u) != 0u)
#define AUDIT_VELOCITY_YZ ((truth.z & 4u) != 0u)
#define AUDIT_DENSE_VELOCITY ((truth.z & 8u) != 0u)
#define AUDIT_RECEIPT_TAG truth.w
