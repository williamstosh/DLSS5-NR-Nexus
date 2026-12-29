# NR Nexus Database third-party notices

## Luma Framework · non-commercial license

Copyright (c) 2024+ Filippo Tarpini. Retain [the complete Luma license](sources/luma-license.md)
with the material identified below, including in offline and cached catalogs.
Commercial use requires a separate paid license agreed in writing in advance.

- [Unreal Engine module, revision 78405c46](https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Source/Games/Unreal%20Engine/main.cpp#L2240-L2317).
  `tools/upstream_luma.py` adapts the TAA resource-role test from live D3D11 views to offline
  descriptors and verifies the observed roles against Nexus replay results.
  The [shader detector](https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Source/Games/Unreal%20Engine/includes/shader_detect.hpp)
  is checked as a dependency. No decompiler, external libraries or Unreal Engine shaders are distributed.
- The same license applies to `sources/luma.json` and the rule
  `upstream-the-bridge-curse-dx11-taa` in `data/rules/` and bundled catalogs.
  Look for `LicenseRef-Luma-NonCommercial` in the rule's sources.
  Its shader identity and history checks come from independent Nexus captures.
- [Luma game modules and shared SR paths at 78405c46](https://github.com/Filoppi/Luma-Framework/tree/78405c46ec4284362dccd22bf12d4e78287a30c7/Source/Games)
  are the source of `tools/community_luma.py`, `sources/research/Filoppi--Luma-Framework.json`
  and the generated readings carrying that license. The adapter extracts render
  operations and resource roles from active source branches. Credit to Filippo
  Tarpini and the Luma contributors, including Pumbo, DristoforColumb, Izueh,
  Ersh, Musa, PetarBadzhakov and williamstosh. Each file retains its own
  attribution and license. External libraries and game shader implementations
  are excluded.
- The [Unreal Engine shader list](https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Shaders/Unreal%20Engine/Unreal%20Engine%20EULA.md)
  identifies six files containing code derived from Unreal Engine, Copyright
  Epic Games, Inc. The [separate Unreal Engine EULA](https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Shaders/Unreal%20Engine/Unreal%20Engine%20EULA.txt)
  applies to that code. The inventory records file hashes for change detection.
  No implementation from the six listed shaders is included in the database,
  its adapters or the generated rules.

## Rendering observations

The [project inventory](sources/community-projects.json) and [revision lock](sources/community-revisions.json)
identify the repositories behind the research. Each source record identifies the
files, authors where supplied, revisions, terms, algorithms and observations.
The runtime projection carries its source file and revision with each rule.
No license to a game's shader bytecode, an SDK or its binaries is implied.

[Unity Upscaler Bridge](https://github.com/cdozdil/UnityUpscalerBridge),
[DynamicShaderFrameGen](https://github.com/jatelop8/DynamicShaderFrameGen),
[Monster Hunter World DLSS](https://github.com/Gargauth/mhworld-dlss) and
[ReShade Asynchronous Reprojection](https://github.com/xPoiler/Reshade-Asynchronous-Reprojection)
are GPL sources of technical observations. No GPL source code is imported by the
adapters. [MHW-FSR](https://github.com/kooten111/MHW-FSR) is a BSD-2-Clause
reference by odt1. Records with no identifiable license provide context only.

### Components described by the upstream projects

The research records describe rendering behavior. They do not distribute
the projects' game shaders, SDK headers, helper libraries or release binaries.
Those components retain their own terms. For the corresponding notices, see
[AeonSR](https://github.com/BarbatosAWLS/AeonSR/blob/9ae29cc093a11aaa35b92811a6c611aff6e9fd91/THIRD-PARTY-NOTICES.md),
[Monster Hunter World DLSS](https://github.com/Gargauth/mhworld-dlss/blob/c286e9d3adfb305b24e215fc47023d1a55f0d62c/THIRD-PARTY-NOTICES.md)
and [FrameWarp](https://github.com/xPoiler/Reshade-Asynchronous-Reprojection/blob/15f6e561535fde8405897c9527fb6047f28db99a/THIRD_PARTY_NOTICES.md).

GreatDanish1026 lists the components of each applicable game project in
`THIRD_PARTY_NOTICES.txt` at its [locked revision](sources/community-revisions.json).
These vary by project and version. Examples include
[ReShade, Dear ImGui, REFramework and upscaling SDKs](https://github.com/GreatDanish1026/DMC5DLSS/blob/239dc9482e53dfc5fef8d3d0567c874567f9254d/THIRD_PARTY_NOTICES.txt),
[MinHook and Vulkan headers](https://github.com/GreatDanish1026/RDR2FG/blob/9ff251c266d2a037492aef004b602bd1972ceccb/THIRD_PARTY_NOTICES.txt)
and [separate Streamline and DLSS runtime terms](https://github.com/GreatDanish1026/ResonanceTweaks/blob/682ac80f58173e159647617c6f4c23aaa0d3715f/THIRD_PARTY_NOTICES.txt).

## MIT sources

The additional MIT references include the GreatDanish1026 game adapters and
RenoDX fork (GreatDanish, Scott Dinwiddie and the respective RenoDX authors),
DLSS Addons (Gabarsolon), Styx2 Upscaler (MasterBerkay), Elden Ring DLSS
(Mason Petrosky), GRB DLSS (Umair Bin Mohammad), Catalyst Clarity and KCD1
Clarity contributors, Skyrim Upscaler (PureDark and Tim), WotR Upscaler
(Malla-h, with Playdead's separately credited WotRTaa), Siris (laurensanp),
AeonSR (Barbatos AWLS) and OpenNR (cLohan). Individual headers and secondary
components remain subject to their respective terms.

- [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker/tree/e9ac94c53d5785a8c4e6d45859c49cab6e99d3e1/source/native/scene_feed)
  and [RenoDX MFG Unlock](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/tree/069406c58848c7e30b2ed96481260f4c5c33ec2c/src/addons/mfgunlock/scene_feed).
  The latter incorporates MFG Unlocker at [18bd782](https://github.com/dashdogy/MFG-Unlocker/tree/18bd782e0155c2b9382e2cd41a5799ed718916d2).
  `tools/upstream_extractors.py` records engine motion hypotheses, temporal resource tests,
  and the respective composer bindings in `sources/dash.json` and `sources/mavis.json`.
- [StrayDLSS](https://github.com/GreatDanish1026/StrayDLSS/tree/74ab9ac12973f5182c1809b86be742c97be33c8e)
  and [VisageDLSS](https://github.com/GreatDanish1026/VisageDLSS/tree/74979dfe60e0181c54533af5ff387b972a49a765).
  `tools/upstream_extractors.py` and `tools/upstream.py` extract binding and coordinate
  conventions for `sources/stray.json`, `sources/visage.json` and the
  `upstream-stray-dx11-*` and `upstream-visage-dx11-*` rules.
- [NR Nexus](https://github.com/williamstosh/DLSS5-NR-Nexus).
  `sources/nexus.json` tracks the two Stray CRC32 identities separately from the upstream
  FNV-1a identities. The catalog uses the same integer layout hash as the DX11 reader.
  `docs/nexus-history.md` preserves the published [Game Compatibility page](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility).
  `tools/wiki.py` adds measured results to the Wiki draft.

MIT License

Copyright (c) 2026 Michael Robles

Copyright (c) 2026 ImDreamt

Copyright (c) 2026 Scott Dinwiddie

Copyright (c) 2026 GreatDanish

Copyright (c) 2026 Barbatos AWLS

Copyright (c) 2026 Gabarsolon

Copyright (c) 2026 MasterBerkay

Copyright (c) 2026 Mason Petrosky

Copyright (c) 2026 Umair Bin Mohammad

Copyright (c) 2025 Carlos Lopez Jr.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
