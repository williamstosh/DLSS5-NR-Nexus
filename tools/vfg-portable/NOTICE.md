# Nexus VFG portable worker

This separate executable combines the pinned Veyra VFG DirectML/HLSL
implementation with an independent GPU-resource IPC adapter. The executable,
adapter C++/HLSL and Veyra shader output are licensed under GPL-3.0-only.
Veyra copyright and source notices are retained. The Nexus parent/add-on and
shared wire protocol are separately licensed under their existing MIT license.

Upstream: https://github.com/Likely7/Veyra-NRVideo/tree/41c34fad845625b09c5c553c6abf6a50da7d90f3

The accompanying vfg-portable-source.zip contains the exact pinned upstream
source subset, original GPL text, DirectMLX license, worker, adapter shims,
wire protocol, `intel-admission.patch` and build scripts. That GPL patch
admits Intel's real vendor ID to the existing ORT DirectML capability checks;
AMD/NVIDIA branches, D3D12/DirectML/model checks and NVIDIA libraries remain
unchanged. Intel physical GPU validation is pending. Build with Visual Studio 2022 C++ tools,
PowerShell 7, DirectX Shader Compiler, ONNX Runtime DirectML 1.24.4 headers,
and DirectML 1.15.4 headers. From the unpacked source root:
`pwsh -File tools/vfg-portable/build.ps1 -SourceDirectory veyra -ToolRoot <DXC-directory> -OrtRoot <NuGet-ORT-directory> -DmlRoot <NuGet-DirectML-directory>`.
The build script accepts project-contained paths; keep the inputs under the
unpacked project directory. The upstream source-lock.json records SHA-256 and
Git blob identities. The runtime dependencies retain their own licenses.

The worker uses the original installed NVIDIA VFG runtime as the upstream's
read-only source of model data; that library and its proprietary model
weights are not part of this source archive. No third-party DLL is modified
or redistributed by this worker's source distribution. The runtime is
provided independently by the existing Nexus VFG runtime installation.
