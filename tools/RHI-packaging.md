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

RHI deploys neither the bundled ReShade nor manual-install scripts or the
offline guide. Both install paths put required notices under the private
companion folder. A player's explicit NR DLL selection is applied after
assembly; it must never update a shared cache object.

The publishing check validates the exact full/Core archive hashes and every
reassembled file against the full payload. To repeat that check on disk:
`./tools/check-rhi-package.ps1 -ManifestPath <manifest.json>`.
Preparing these assets does not publish them; keep releases full-package-only
until a released RHI version supports schema 1.
