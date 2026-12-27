# Versioned Manager configuration contract

The runtime preset/configuration declarations are the source of truth. `tools/export-installer-config.py` exports a read-only JSON contract from a specific Git ref; the Manager embeds an equivalent C# table using the same exporter. Future RHI support can consume the JSON without taking a dependency on the Manager executable or duplicating the runtime's field table.

```powershell
python tools/export-installer-config.py --ref v2.3.0 --version 2.3.0 --out <project-tmp>/config-v2.3.0.json
python tools/export-installer-config.py --ref <candidate-commit> --version <candidate-version> --include-v230 --cs-out <project-tmp>/NnmGeneratedContract.cs
```

Match the installed runtime's actual product version and configuration owner, not merely `templateVersion`. The contract contains `sourceCommit`, `configVersion`, `templateVersion`, typed per-key defaults/ranges/choices, `scope`, `stage` and `owner`. `source` means the Bridge source-side INI; `runtime` means the native game INI or the actual Carrier INI. Keys with the `Bridge.` prefix use `[NR-Nexus-Bridge]`; other runtime fields use `[RenoDX.DLSS5]`. Unsupported or unresolved fields remain readable where applicable; consumers must not write unknown types or silently invent defaults. A future unsupported installed version requires a matching contract before editing.

Quality recipes are exported from the actual runtime profile templates. They have their own NR scope and must not change unrelated HDR/FG or other values. Respect the installed runtime profile owner and use the current values as the baseline for per-key conflict resolution. Full-chain requests are available only if the exact contract advertises `pipelineRequest`; when supported, a request is saved as intent and the runtime decides using its actual scene and hardware evidence. Saving an intent does not indicate that the runtime applied it.

The Manager's `NnmConfigService` is a consumer of this contract: it supports pending drafts, per-key merge/conflict handling, distinct configuration owners and typed preset import/export. When a game is running, changes are deferred; an interrupted Manager-owned configuration transaction requires recovery before another save.

Run the independent fixture tests using `tools/test-installer-config.ps1`; `tests/run-installer-profile-parity-tests.ps1` checks the runtime C++ profile reader against the generated profile fixture. These are offline checks, not proof of real-game configuration consumption.
