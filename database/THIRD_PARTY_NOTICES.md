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

## MIT sources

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
