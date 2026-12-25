# Frayxel D3D12 device identity regression

The SDK validates D3D12 child ownership for legacy binding, command recording,
real-time input/output and GPU completion fences. A ReShade-wrapped resource
can expose a different D3D12 device COM face than the native evaluation list
and queue of the same real device.

The active MIT Frayxel source is locked by file hashes in
`host/frayxel-source-lock.json`. Historical 0.8.1 and pre-HUD 0.8.3 source locks remain available; use `build-frayxel-source.ps1 -Historical081` or `-Historical083` for the corresponding comparison. The active shader bundle additionally applies the pinned HUD patch. The small `host/frayxel-device-identity.patch`
keeps the original identical-pointer fast path. On mismatch it checks the
canonical COM IUnknown identity of the underlying device, using the host's
explicit ReShade base-interface contract when available. There is no
same-adapter-LUID exception.

Rebuild the two isolated candidates and pass the generated manifest to the
physical GPU fixture:

~~~powershell
$manifest = ./tools/build-frayxel-source.ps1
./tools/test-frayxel-device-identity.ps1 -Manifest $manifest
~~~

The source build uses the existing project-locked DXC and its support libraries,
the upstream D3D12-only target, Visual Studio 2022 and Windows SDK 10.0.26100.0.
It verifies the immutable source before applying the single patch and records
both DLL identities and their identical embedded DXIL bundle. It does not
replace the installed or official SDK. The normal product build uses the
compatibility variant automatically; the official archive remains available
through `setup-frayxel.ps1 -Official`. Build paths and compiler versions may
affect PE bytes; the manifest records the actual compiler and inputs.

## RTX 5090 D physical validation (0.8.1), driver 621.47

- Actual full add-on ReShade host creates D3D12 resources whose device interface
  differs from the unwrapped device exposed by the native command queue and
  list. Both interfaces refer to the same real device.
- The unmodified rebuilt SDK rejects the mixed faces with
  `FXRT_INVALID: Different D3D12 device`.
- The compatibility build accepts this genuine same-device input/output and
  generates the next real-frame pair's midpoint. A hardware queue executes
  the entire batch; the actual GPU readback matched the synthetic continuous
  midpoint with mean absolute RGB code-value error zero.
- The official D3D12 device factory creates a genuinely separate device with
  the same adapter LUID. The patched SDK rejects its resource, command list and
  completion fence. The legacy create/bind route likewise accepts the correct
  ReShade ownership and rejects the separate device's resource.

This validates the D3D12 device-ownership contract, GPU execution and synthetic
pixel result. A real game's Streamline output groups are a separate acceptance
test.
