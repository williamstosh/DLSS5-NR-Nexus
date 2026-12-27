# NR Nexus Manager

The independent Windows x64 Manager is being restored for the next Nexus release. RHI remains the recommended installation method and the manual ZIPs remain supported.

The Manager uses the Windows .NET Framework WPF stack. It discovers the local game library, displays the actual installation plan, prepares matching official assets, and invokes the existing native or Bridge installation transactions. The executable carries the installation engine and language resources, not the model files or a system-wide PowerShell installer. A private official PowerShell runtime is prepared when a compatible trusted local runtime is unavailable.

## Build and test

From the project root with PowerShell 7:

~~~powershell
./tools/build-game-installer.ps1 -OutputDirectory tmp/nnm/build
./tools/test-nnm-library.ps1
./tools/test-nnm-install.ps1 -OfflineAssets <verified-release-asset-folder> -PrivateRuntimeOnly
~~~

Use a fresh output directory. The installer build reports PE version and architecture, source commit and SHA-256. A release build supplies its exact source commit. The separate release executable is verified by `tools/check-nnm-release.ps1`; Full, Core and Bridge archives retain their established structures.

The [versioned configuration contract](config/README.md) is shared with future consumers. The Manager does not take over installations owned by RHI. Official public RHI manifest data, if enabled, is read as a separate optional metadata source (GPL-3.0, [upstream license](https://github.com/RankFTW/RHI/blob/main/LICENSE)); no RHI implementation or database snapshot is bundled. Store artwork is shown from the player's existing local cache or its official public endpoint and is never packaged into the Manager.

The historical v2.3.0 release does not contain this executable. It is still usable with the matching separately released assets when the new Manager's compatibility path is available.