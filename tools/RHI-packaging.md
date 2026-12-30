# RHI release assets

The normal Windows x64 ZIP remains the complete manual install and the only ZIP
with the `NR-Nexus-` prefix (older RHI versions pick that prefix). For a release
supporting shared dependencies, add `-RhiCore` to the regular
`tools/check-publishing.ps1` command, with its pinned `-NvidiaVfgWheelPath` and
`-DlssNrArchivePath`. It produces two additional sibling assets:

- `RHI-Nexus-v<version>-manifest.json` (schema 1), readable before downloading a ZIP.
- `RHI-Nexus-v<version>-core.zip`: the add-on, Temporal, monitor, FX, license
  notices and other files not in the shared runtime cache.

Asset sizes are compressed download bytes. Each manifest file row includes its
archive path, staged destination, uncompressed size and SHA-256. Rows with a
source and entry identify immutable vendor files omitted from Core; the source
table describes their build provenance, not a requirement to download an SDK.
A manager seeds these files from verified old staging, its versioned vendor
caches or this release's full ZIP. In particular the installer does not need
Python or the Maxine wheel. Only byte-identical files are interchangeable.
The VFG and VSR files reuse the Maxine cache. Core includes the small
`NR-Nexus/nvngx_truehdr.dll` from the same pinned wheel so an existing cache
can receive TrueHDR without a full download. Both ZIPs include the RenoFX
license and NVIDIA VFX notices under `NR-Nexus/licenses/`.

RHI deploys neither the bundled ReShade nor manual-install scripts or the
offline guide. Both install paths put required notices under the private
companion folder. A player's explicit NR DLL selection is applied after
assembly; it must never update a shared cache object.

The publishing check validates the exact full/Core archive hashes and every
reassembled file against the full payload. To repeat that check on disk:
`./tools/check-rhi-package.ps1 -ManifestPath <manifest.json>`.
The regular tag workflow always prepares and validates the three files in its
build artifact. Publication reads the **tag checkout's**
`host/rhi-release-assets.json`: `minimumReleasedRhiVersion: null` keeps the public
release full-package-only. Once a stable RHI version shipping schema 1 has been
verified, commit its version string there before freezing the next release tag.
The same draft preparation and final promotion commands then automatically
verify and publish the complete ZIP, Core ZIP and manifest as one asset set.

The independent `bridgePayloadSchema: 2` opt-in adds
`Bridge-Nexus-v<version>-<source>.zip` to that release. It does
not change the existing schema 1 Full/Core manifest or assert that the minimum
Core-compatible RHI version supports Bridge. The Windows tag build prepares
unmodified x64 and x86 ReShade inputs, builds the companion with
`tools/new-bridge-package.ps1`, and verifies it against the exact
Full/Core and ordinary Bridge build inputs with `tools/check-bridge-package.ps1`.
The publisher independently verifies the companion identity, sidecar, exact
file set, payload hashes, shared Full entries and tag scripts before uploading
the four assets. A Bridge-capable RHI build (or the companion's manual tools)
is required for this optional installation path.

Draft retries use the same tag and artifacts rather than replacing any uploaded
asset. Older tags without the Bridge opt-in keep their original asset set,
including during recovery with a newer publisher. Both ZIP SHA-256 sidecars
stay internal to the verified build artifact.

The private signed GameInput x86/x64 runtime pairs and original notices are included in Full and Core under NR-Nexus/gameinput/.
