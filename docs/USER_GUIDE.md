# NR Nexus — User Guide / 玩家指南

[English](#english) · [简体中文](#简体中文) · [Wiki Home](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki)

**This guide describes v3.0.0.** Start with the [new settings center](#en-uiux), [DLSS Super Resolution](#en-unified-sr), [Scene Feed](#en-scene-feed) and [automatic FG input](#en-frame-generation). Older menu names and screenshots are labeled v2.3.0. Keep [Bridge and Carrier](#en-bridge-preview) version matched. The [v2.3.0 manual](https://github.com/williamstosh/DLSS5-NR-Nexus/blob/v2.3.0/docs/USER_GUIDE.md) describes the previous release. Experimental features and hardware still needing community verification are marked in the relevant sections.

## English

The [player Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki) is the current online manual. This file is its versioned publication source.

Start with installation, profiles and picture comparisons, then combine up to four NR passes, independent sizes and result edits as needed. **Experimental** marks trial paths with special conditions. **Not supported yet** marks unavailable combinations. [Latest stable downloads and release details](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest)

Images are reviewed offscreen previews with example states and numbers. See each feature's text for supported paths and usage.

<a id="contents"></a>
### Contents

- [New settings center (v3.0.0)](#en-uiux) · [Install, upgrade and uninstall](#en-install) · [Quick start and common goals](#en-start) · [SDR to HDR](#en-sdr-hdr) · [Estimated guides and independent FG](#en-estimated-guides-and-fg)
- [Neural Rendering](#en-quality) · [Frame generation](#en-frame-generation) · [Execution chain and two-pass example](#en-multipass) · [Profiles](#en-presets) · [Diagnostics and monitor](#en-diagnostics) · [General & advanced reference](#en-advanced)
- [Parameter reference](#en-parameters)
- [Troubleshooting and reset](#en-status)
- [Advanced diagnostics and special compatibility](#en-compatibility)
- [中文目录](#zh-contents) · [Wiki Home](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki)

<a id="en-install"></a>
### Install, upgrade and uninstall

Use Windows x64 and check the [GPU and driver requirements](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#en-gpu). Use full Add-on ReShade only in single-player games that permit mods. Keep only one active NR add-on per game.

#### 1. Install and update with RHI (recommended)

1. On Windows 10 or 11 x64, download and run `RHI-Setup.exe` from [RHI Releases](https://github.com/RankFTW/RHI/releases/latest). We recommend the latest beta channel: open **Settings → General → Updates → Get beta updates → On** and confirm installation when offered. Enabling it checks for updates immediately; the channel remains subscribed after a beta becomes stable. See [beta releases](https://github.com/RankFTW/rhi-beta/releases). Stable RHI 2.9.7.7 and newer support native and compatible Bridge routes; beta updates are recommended, not required. If prompted, install [.NET 10 Desktop Runtime (x64)](https://dotnet.microsoft.com/download/dotnet/10.0) or Windows App Runtime 2.5.
2. Close the game and select it in RHI. Verify the game’s actual graphics API if it offers multiple renderers. RHI installs full Add-on ReShade automatically if needed when installing NR Nexus; keep a compatible full Add-on host if you manage it yourself.
3. Under **Neural Rendering → Method**, select **NR Nexus**, leave **NR Nexus Version** on **Latest**, and click **Install Neural Rendering**. If replacing another NR method or manual copy, back it up and remove it first.
4. For automatic updates, keep **Latest** and enable **Automatic updates → Components** in RHI settings. For a manual version change, exit the game and pick the desired release in **NR Nexus Version**; RHI replaces both the add-on and its companion folder. A numbered release stays pinned until you return to **Latest**. For RHI-managed removal or rollback, use the same game's RHI controls. [Official RHI guide](https://github.com/RankFTW/RHI/blob/main/docs/DETAILED_GUIDE.md)

RHI 2.9.7.2 or later uses the full package for a cold install and reuses matching runtime files for smaller Core updates. It also supports installing `NR Nexus.fx`. If RHI leaves an existing player-managed shader folder unchanged, the optional manual step below installs the effect. For Vulkan games installed through RHI, skip the ZIP's Vulkan scripts.

#### 2. Install and configure with NR Nexus Manager (v3.0.0+)

RHI 2.9.7.7 or newer is recommended for supported native and Bridge routes; NNM is the second official installation method, a portable manager for native and suitable Bridge routes. Download the matching Manager EXE from a release that includes it. Open it, select the game (or the actual game EXE), choose a renderer only if required, and review the components and download size. The library uses optional public RHI hints to help locate the game EXE and identify likely graphics APIs; the actual executable and renderer remain authoritative. Click **Install** and confirm. If the detected add-on directory may be shared with other games, review that specific path and confirm separately. NNM prepares the correct official host, Nexus runtime and, when needed, the converter and Bridge. Use **Launch** for the manager's normal or private-layer startup method. Exact availability depends on the installed version and verified route.

Use **Settings and presets** to edit the selected game's supported parameters. Save changes for the next startup; an uninstalled game's draft remains pending until the real version and owner are confirmed. If the game has changed the same setting, compare the values before saving.

In v3.0.0, NNM and the overlay share [six profiles](#en-game-preset). Pick a profile at the top, then adjust individual NR passes by number. Leave **FG input (advanced)** on Auto unless you need to match a specific game protocol. **Scene Feed** controls scene discovery. The bottom selector sets the scope for **Reset** and **Export**. **Save** writes all pending edits.

Open **Compatibility** to contribute saved results from all games, even without selecting one. Select a game to see its settings advice and dated reports. Check versions, hardware and active features before comparing results. See [community contributions](#en-scene-feed).

NNM does not take over an RHI-managed installation. Use **Update**, **Uninstall**, or **Recover** for managed installations after exiting the game. Borrowed/shared components and externally changed files are retained according to the actual ownership record. **Settings** accepts matching official cached/offline assets. Previously verified Release metadata is retained by version, so a restart without Internet access does not revert an installed game to an older version. Uninstall and recovery use the actual installation record. **Feedback** lets you edit a redacted report, save a local ZIP and open GitHub or Discord. Attach it yourself; it does not submit or upload automatically. Existing v2.3.0 and manual ZIP instructions remain below.

NNM checks the official stable Release for a newer Manager when opened. Choose **Update Manager** when it appears, review the version and download size, and confirm. NNM verifies the published SHA-256, replaces only its own executable, then restarts. A failed download or replacement preserves the prior Manager and your per-game files and settings. You can also check manually in **Settings**.

Download only the standalone portable Manager EXE from the official release. The Manager verifies downloads against GitHub's published SHA-256 digest. The footer Wiki and Discord icons open the official help and community. In **Feedback**, edit the report and preview and select any relevant log or configuration attachments. **Save ZIP** exports the redacted bundle locally; attach it yourself to GitHub or Discord. Nothing is uploaded automatically.

#### 3. Install, upgrade or remove manually (alternative)

1. Close the game, back up existing add-ons, settings and DLLs, then download and extract the [Windows x64 main ZIP](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets). Find the actual game EXE; it may be under `Binaries/Win64`.
2. **DX11 / DX12.** If the game has no DXGI loader, place the bundled full Add-on ReShade 6.9.1 (`dxgi.dll`) beside the game EXE; our source-built DLL may show `UNOFFICIAL` at startup. If you have an older or limited ReShade, update the ReShade DLL the game already loads while keeping its installed name. Keep OptiScaler, unrelated loaders and the game's DLLs. Copy `renodx-dlss5.addon64` and the entire `NR-Nexus/` folder to the active ReShade Add-on directory (usually beside the game EXE; use `AddonPath` if configured). To upgrade, replace both together from the same package; to remove or roll back, remove the installed add-on or restore the matching backups. Keep unrelated mods, settings, profiles and licenses.
3. **Vulkan x64.** Double-click `Vulkan/Install.cmd` in the extracted ZIP, select the game's Vulkan EXE, and confirm. For Baldur's Gate 3, select `bg3.exe`, not the launcher or the DX11 EXE.

   **Only if the script reports a missing compatible ReShade Vulkan layer:** Run the [official ReShade installer with full Add-on support](https://reshade.me/), select that same EXE, and choose **Vulkan**. Then run `Vulkan/Install.cmd` again. Do not use the root `dxgi.dll` for Vulkan.

   **Upgrade or remove:** The installer lists files matching published NR Nexus v0.9.0, v1.7.0 or v1.8.0 by path and hash. Type `UPGRADE` to back up and replace them. Unrecognized files are left alone. Run `Vulkan/Uninstall.cmd` for the same game to remove Nexus or restore backups; it keeps the shared ReShade layer and later user edits.
4. If you install manually, **General → Updates** in Nexus can check and download the latest stable ZIP. It does not replace the installed files; exit the game and follow the steps above to upgrade. See [storage locations](#en-profile-details) before removing your profiles or library.

**Optional: [set a custom effect order](#en-present).** Copy the ZIP's `reshade-shaders/` folder as-is next to the game EXE, merging it with any existing folder. Keep one copy of `NR Nexus.fx` in `reshade-shaders/Shaders/`. If it does not appear in ReShade, add that `Shaders` folder under **Settings → Effect search paths** and reload effects. On **Home**, drag **NR Nexus (Drag to Set NR Position)** to the desired position, then check it. Leave it unchecked for the default order.

**After either installation:** Press **Ctrl+F12** or **Menu+View** on a controller (equivalent buttons on other layouts) to open the Nexus floating window in native and Bridge games. Press the same shortcut again to close it and return input to the game. For the embedded view, open ReShade with **Home**, then **Add-ons → NR Nexus**. **Ctrl+Shift+Home** remains a Bridge compatibility shortcut. Check the loaded version and actual NR/SR/FG state in General and Diagnostics, or open the monitor (**F10** by default). v3.0.0 automatically selects Scene Feed inputs and supported estimates. See the [current shortcuts](#en-capture).

#### Built-in update checks for manual installations

1. Open **Diagnostics → Version & about** to check the loaded add-on and runtime. Open **General → Updates** for update checks, latest version and release notes.
2. Startup checks are on by default: they wait 24 hours after a successful check or one hour after a failed check. You can disable startup checks and still check manually.
   **v3.0.0:** open **General → Updates** instead. Plugin checks, automatic scene-database updates and update notifications each have their own switch, initially on. A previously disabled shared startup check remains disabled for both until you change either setting. The database updates in the background, uses a shared six-hour interval (one hour after a failed check), and applies the saved rules on the next launch. Check either independently. A new-version notice never takes menu focus; turn off notifications to keep checks silent. Open **Current version highlights** to reread the installed version’s available offline summary, or **Update history** for the official releases. An upgrade with reviewed highlights is shown once when you open Nexus; first-time users see only the welcome guide. When available, the welcome guide also links to the same version highlights. A version offered by the update check shows its short summary first, with complete release notes on demand.
3. When downloading, the ZIP keeps its original name. The download goes to the active Add-on directory unless you choose another folder. A failed download can be retried; after a forced exit, you can remove leftover `.nr-nexus.part` files. Close the game before applying the downloaded ZIP.


![Built-in update checks and downloads](images/ui/updates.webp)

*Example interface from 0.7.0-dev.1. The remote version, folders and release notes are demonstration data. The current download folder and the completed file's folder can be opened separately.*

<a id="en-bridge-preview"></a>
#### Bridge and fullscreen modes · v2.3.0

Keep the standard install above for 64-bit DX11, DX12 and Vulkan. The separate Bridge kit targets **32- and 64-bit DX9/9Ex, DX10/10.1 and OpenGL (WGL)** plus **32-bit DX11, DX12 and Vulkan** on 64-bit Windows. The DX11 Bridge in v2.2.0 still runs inside the game.

**Choose by the renderer the game actually uses, not the DirectX version installed in Windows.**

```mermaid
flowchart TB
    A["64-bit DX11, DX12 or Vulkan"] --> D["Standard install, inside the game"]
    B["DX9 / DX10 / OpenGL, or a 32-bit DX11 / DX12 / Vulkan game"] -->|"Final image and available scene data"| E["Bridge · same-GPU 64-bit Carrier"]
    C["Older Direct3D, DirectDraw or Glide"] --> W["Compatible wrapper"]
    W -->|"if it exposes a supported API"| E
    D --> F["Display"]
    E --> F
```

Bridge sends the final image with the HUD to Carrier and leaves the game EXE unchanged. v3.0.0 can also send motion, depth and camera data with the frame. Use a matching Bridge and Carrier from the same build.

| Goal | Bridge settings |
| --- | --- |
| NR | Choose **Present** for the final image. In v3.0.0, adjust [Scene data](#en-scene-feed) only if needed. |
| DLSS SR at Present | Enable **DLSS Super Resolution** and turn off VSR. In v3.0.0, matching game and output sizes allow DLAA. For upscaling, set **both** game dimensions below the output. In v2.3.0 use the smaller size, turn on optical flow and turn off separate DLAA. Check **DLSS SR at Present** for actual sizes and order. |
| Change NR order | **NR passes before DLSS SR** and **NR passes before VSR** share one setting. With two Present passes, **0** runs both after upscaling, **1** runs one on each side and **2** runs both first. |
| Frame generation | Bridge receives the final image. Use **Nexus FG**, or leave **Auto** in v3.0.0. In v2.3.0 turn on optical flow for motion-based models. VFG and Frayxel-FG can use color alone. |

**Scene data in Carrier.** In v3.0.0, use **General → Scene data → [Scene Feed](#en-scene-feed)**. It starts on. NR and compatible frame generation algorithms can use game depth with SR off. Carrier can combine it with motion from a different source.

| Scene Feed | What happens in v3.0.0 |
| --- | --- |
| **On** | Carrier requests missing inputs as needed. Compatible DX9Ex, 9On12, DX10/10.1, DX11, DX12, Vulkan and OpenGL paths can send game depth. Motion and camera data depend on which resources the game exposes. |
| **Off** | Bridge stops looking for game depth and motion. Color transfer, direct SDK inputs and supported motion estimation remain available. |

DX9 and DX9Ex share scene detection. When a game uses 9On12, Bridge can transfer compatible textures over the DX12 connection. The ordinary DX9 readback path keeps its color fallback without copying extra full-resolution images to the CPU each frame. Check **Scene data** in gameplay to see what reached each feature. Coverage on older APIs is still being tested.

On DX9Ex, DX10/10.1, DX11 and OpenGL, **General → Source compatibility (experimental) → Depth precision** changes the transfer format on the next launch. **Auto** prefers FP16 and can use FP32. **FP32** requests 32-bit depth. An old **Off** setting migrates to automatic precision. Only **Scene Feed** controls discovery.

In v2.3.0, use **Quality → Source compatibility (experimental) → Game depth → Auto** and restart. That version defaults to **Off** and supplies depth only to Present DLSS SR.

Support is experimental and varies by game. Open the [runtime monitor](#en-capture) to check motion and depth for each feature. Resolving multisampled depth can increase GPU load.

DX9 needs the accelerated 9Ex path and a readable single-sample depth surface. DX10 requires the shared-context route; feature level 10.1 or higher can also read 2×, 4× or 8× MSAA at quality level 0. DX11 can retain single-sample depth before the game clears it. v3.0.0 does the same automatically on compatible DX9Ex paths.

**RHI installation.** [RHI 2.9.7.7](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7) and newer match supported Bridge and converter routes in the same **Neural Rendering → Method** workflow, prompting for any needed converter and reusing compatible existing components. Stable 2.9.7.7 includes this integration; NNM and the manual steps below remain alternatives. Verify the actual game EXE; no separate API Upgrades step is required for the matched route. Under **Display**, **DPI awareness** applies only to direct EXE launches through RHI. For DX9, try **D3D9Ex acceleration** for resource sharing. Turn it off if rendering breaks.

**Manual installation.** Close the game and Carrier, back up existing files and extract the same build's **Full** and **Bridge-Nexus** ZIPs together outside the game folder. Core alone lacks the runtimes. Open PowerShell 7.1+ there and enter the full path to the actual game EXE.

~~~powershell
$game = Read-Host "Game EXE"
~~~

**One-command converter setup (v3.0.0).** With a matching kit that includes this new installer, use the commands below. It detects the game's original API and bitness, recommends a supported route, and installs the needed official converter, Bridge and Carrier together. Complete verified converters are reused. For published v2.3.0, use the existing manual commands below.

~~~powershell
pwsh -File Bridge/Manage.ps1 Inspect $game
pwsh -File Bridge/Manage.ps1 Install $game -WhatIf
pwsh -File Bridge/Manage.ps1 Install $game
~~~

Inspect and WhatIf are read-only previews. Check the source/effective API, bitness, required components, download size and startup method; confirm once if a new converter is needed. Use standard installation for native 64-bit DX11/DX12/Vulkan. If several renderers are offered, select the actual one with `-Api D3D9`, `D3D10` (including DX10.1), `D3D11`, `D3D12`, `OpenGL` or `Vulkan`.

| Game renderer | Recommended clean-install route | Advanced alternatives |
| --- | --- | --- |
| DirectDraw / early Direct3D, 32-bit | dgVoodoo2 → DX11 | dgVoodoo2 → DX12 |
| DX8, 32-bit | dgVoodoo2 → DX11 | d3d8to9 → DX9, DXVK → Vulkan, dgVoodoo2 → DX12 |
| DX8, 64-bit | DXVK → Vulkan | Existing compatible route where verified |
| Glide, 32/64-bit | dgVoodoo2 → DX11 | dgVoodoo2 → DX12 |
| DX9/DX10/OpenGL; 32-bit DX11/DX12/Vulkan | Native API via Bridge | Existing compatible converter where verified |

For advanced options, use `-GraphicsRoute dgvoodoo-dx11` or `dgvoodoo-dx12` for DX8/DirectDraw, `dgvoodoo-glide-dx11` or `dgvoodoo-glide-dx12` for Glide, and `d3d8to9` or `dxvk-dx8` for supported DX8 bitness. DX9 remains native by default; `dgvoodoo-dx9-dx11` and `dgvoodoo-dx9-dx12` are explicit alternate routes. Use `-GraphicsRoute` on its own for automatic route selection; do not combine it with `-Api` or the older `-LegacyApi` / `-Adapter` / `-Api` options. Existing verified converters take priority; uninstall using the original manager before changing routes.

**Cached/offline inputs and automation.** Use `-ConverterCache "X:\NexusCache"` or `-ConverterArchive "X:\Downloads\dgVoodoo2_87_8.zip"` for verified official archives outside the game directory. The installer checks the pinned version, archive and member hashes. After reviewing the plan, `-AcceptDependencies` permits unattended installation; `-Json` without confirmation reports a pending plan rather than prompting.

**Existing v2.3.0 manual Bridge installation (no separate converter required).** For a game that already uses an API supported by Bridge, these commands still work:

~~~powershell
./Bridge/Manage.ps1 Inspect $game
./Bridge/Manage.ps1 Install $game -Api D3D9 -WhatIf
~~~

Replace D3D9 with the actual rendering API. Check the proposed files and ReShade source (`hostSource`), then remove `-WhatIf` and run the installation command.
<a id="en-source-renderers"></a>
**Source engine games.** Choose the renderer you launch. Portal 2 offers native DX9 and a built-in Vulkan option. To switch a manual Bridge install, close the game and Carrier and use `Update` in place of `Install` with the new `-Api`. Select the same renderer in the game or its launch options.

| Renderer | What to check | Install option and launch |
| --- | --- | --- |
| Native DX9 | `Inspect` finds `shaderapidx9.dll` using `d3d9.dll` and proposes `d3d9.dll` beside the renderer. | Use `-Api D3D9`. Launch normally without `-vulkan`. |
| Native DX11 | `Inspect` checks `shaderapidx11.dll` or `rendersystemdx11.dll` and proposes `dxgi.dll` or `d3d11.dll` based on its imports. | Use `-Api D3D11` for a 32-bit game. Prefer the standard installation for 64-bit DX11. |
| Built-in Vulkan | Run `./Bridge/Manage.ps1 Inspect $game -Api Vulkan`. For the verified `shaderapivk.dll` and `dxvk_d3d9.dll` pair, `builtInDxvk` is `True`. | Use `-Api Vulkan` without converter options. If the game needs `-vulkan`, run `./Bridge/Manage.ps1 LaunchVulkan $game -GameArguments '-vulkan'`. |

If `Inspect` lists an unresolved renderer, choose `-Api` after checking which renderer the game uses. A module name alone cannot locate the proxy. If `bridgeDisabled` is `True`, installation and updates keep your setting. To use Bridge again, set `Enabled=1` under `[NR-Nexus-Bridge]` in the game's `ReShade.ini` before launching.

**Vulkan and DXVK.** For every manual Bridge Vulkan launch, run `./Bridge/Manage.ps1 LaunchVulkan $game` without elevation. Add the game's renderer option only if needed. RHI users can launch the EXE directly from RHI. The private layers apply to that launch only. Store shortcuts may skip them.

**Separately installed converters (including v2.3.0).** For a kit without automatic converter setup, first install a compatible converter and check the route explicitly; e.g. `./Bridge/Manage.ps1 Install $game -LegacyApi dx8 -Adapter DXVK -Api Vulkan -WhatIf`, then remove `-WhatIf` to install. DX8 via DXVK requires matching `d3d8.dll` and `d3d9.dll`. Other routes include DX8 via d3d8to9 and DirectDraw or Glide via dgVoodoo. This explicit three-parameter mode borrows already-installed, verified files; it does not download a converter. Uninstall Bridge before changing converters.

**Fullscreen mode** in Nexus **Quality** or RHI **Display** offers **Follow the game** (default) and **Force borderless fullscreen** on the current display. Manual `Install` and `Update` accept `-FullscreenMode Follow` or `-FullscreenMode Borderless`. Set resolution and refresh rate separately. Back up the game's `ReShade.ini` for fullscreen mode and `NR-Nexus-Carrier/ReShade.ini` for processing settings.

**Keep the game’s lower resolution (experimental).** In a DX10, DX11 or DX12 Bridge game, use **General → Preserve source resolution** and restart. Choose a smaller game resolution with the same aspect ratio, then force borderless fullscreen. The Bridge can keep that render size instead of following the larger desktop window. If menus or mouse clicks stop lining up, turn it off (default) and restart.

The same menu shows **Game queue limit (frames)** on DX10/11, **Game V-Sync** on DX9–12 and **Prefer Direct3D 9Ex** on DX9. Leave queue and V-Sync at the game defaults unless testing a specific issue. These control the game side on the next launch; they are separate from Carrier pacing, frame generation and driver-wide settings. If enabling 9Ex prevents startup, close the game and set `UpgradeD3D9=0` under `[NR-Nexus-Bridge]` in the game's `ReShade.ini`.

**Change Bridge settings while playing.** Press **Ctrl+F12** or **Menu+View** on a controller (equivalent buttons on other layouts) to open the Nexus floating window in native and Bridge games. Press the same shortcut again to close it and return input to the game. For the embedded view, open ReShade with **Home**, then **Add-ons → NR Nexus**. **Ctrl+Shift+Home** remains a Bridge compatibility shortcut.

**Carrier queue limit (frames)** is on the **Quality** page. Start with **1** (default) for lower latency. Try **2** if V-Sync drops the displayed rate to half the refresh rate under load. This can add a frame of delay and increase GPU power use. You can switch while playing. The limit applies to the Carrier's application swap chain. The game and frame generation may have their own queues.

Bridge looks for matching renderer modules beside the EXE, in `bin` and, for 64-bit games, in `bin/win64`. The installer sets `[INSTALL] BasePath` to `..` or `../..` for nested proxies so the configuration stays beside the EXE. For Source DX9 and built-in DXVK it adds `nexus-wgl32.dll` or `nexus-wgl64.dll` to `[ADDON] LoadFromDllMain` to handle early display changes. Keep this entry even in Follow mode.

**ReShade builds.** The installer reuses a matching official ReShade 6.9.1 full Add-on DLL already at the proxy path and leaves it in place on uninstall. RHI also checks its cache. To supply official prebuilt files for manual `Install` or `Update`, add `-OfficialSetupPath` with the full path to [the official full Add-on setup](https://reshade.me/) (`ReShade_Setup_6.9.1_Addon.exe`). The script verifies the file's hash and extracts it without running it. Alternatively, use `-OfficialInputDirectory` with both ReShade32 and ReShade64 DLL/JSON pairs. The bundled fallback displays `UNOFFICIAL` because it is built separately from unmodified ReShade source. Nexus supplies Bridge in separate files. Keep older custom Bridge DLLs out of this installation.

**Update and recovery.** Close the game and Carrier. Run `./Bridge/Manage.ps1 Update $game` from a new matching Full + Bridge folder. Updates preserve the installed route and settings. Replace `Update` with `Uninstall` to remove matching files owned by this installation or `Recover` after an interrupted transaction. With the v3.0.0 one-command setup, a converter installed exclusively by this operation is removed when still verified and unshared; borrowed, shared or externally changed converter files are kept. Resolve reported conflicts using the original installer before switching installers.

<a id="en-uiux"></a>
### New settings center · v3.0.0

v3.0.0 reorganizes NR Nexus into six pages. It keeps the same saved settings in the ReShade Add-ons panel and the new in-game floating window; open either view to adjust them.

| Page | Main settings |
| --- | --- |
| **Overview** | Lite / Balanced / Max, Custom 1–3, quick feature switches and current status |
| **Neural Rendering** | Models, passes, insertion points, working resolutions and picture controls |
| **Upscaling** | DLSS Super Resolution / DLAA, actual and requested render ratios, model presets and RTX VSR |
| **Frame Gen** | Algorithm, multiplier, pacing, HUD protection, limits and low latency |
| **General** | Scene Feed, motion estimation, HDR, display mode, driver, interface, shortcuts, monitor and updates |
| **Diagnostics** | Actual input sources, processing chain, compatibility, Layer View and feedback |



![Actual v3.0.0 Stray overview](images/releases/v3.0.0/expanded/overview-f10-en.webp)

![Eight themes](images/releases/v3.0.0/expanded/themes-en.png)

![Eight themes: actual rendered interface preview, synthetic inputs](images/releases/v3.0.0/expanded/themes-rendered.webp)

- **Open:** press Ctrl+F12 (floating window) or Home → Add-ons → NR Nexus (ReShade). Controller default: Menu+View (equivalent buttons on other layouts). Bridge uses the same floating-window and controller bindings; pressing the binding again closes the window and returns control to the game. Ctrl+Shift+Home remains a compatibility shortcut. The unified Bridge focus behavior has been verified in a Vulkan-to-DX12 Carrier game. Edit the bindings, controller symbols, window size and interface in General. The ReShade Overview shows the current keyboard and controller shortcuts for opening the floating window. You can disable the short interface animations; Windows reduced-motion preferences are also respected. The same six pages automatically wrap onto two rows in a narrow panel.
- **First visit:** the Overview introduces NR, SR, FG, Scene Feed and SDR to HDR, recommends Balanced and shows your actual shortcuts. Select **Start playing** to dismiss it across games, without changing any rendering settings. Open **General → Quick start** to read it again. Previously dismissed guides stay dismissed.
- **Controller:** LB/RB switches pages, D-pad or left stick moves and adjusts controls, the bottom face button confirms, the right face button goes back or closes by default, and the right stick scrolls with the focused control. Help appears after the focused control is held still briefly. When Nexus holds focus, XInput controls stay in its menu; closing it returns control to the game. While the menu is closed, the game may also receive the opening combination, so choose a binding that does not conflict with your game. General → Controller lets you record LT/RT (L2/R2 or ZL/ZR) together or with digital buttons; press the triggers about halfway, then release the combination to save it. Menu+View remains the default. The other seven actions can be bound to separate controller combinations in General → Hotkeys; hints follow the last input device. General → Controller shows the matching Kenney controller outline and lets you choose Kenney or Nexus button icons or swap confirm/back without changing game controls. Switch 2 Pro is a separate controller layout. GameInput 4.1 identifies supported devices and exposes their available named extra buttons, with XInput as the normal fallback. Physical extra-button and multi-controller acceptance are still pending. For preset names, feedback reports and paths, the controller opens an on-screen editor in the same host; mouse and keyboard retain the native IME and file dialogs. Native non-XInput controller paths still need compatibility testing.


![Controller layouts / engineering preview](images/releases/v3.0.0/expanded/controller-layouts-preview.png)

- **Runtime monitor:** F10 on a new installation; existing custom bindings remain intact. It is passive during gameplay. Choose minimal, compact, details or trends in General. Minimal displays FPS, effective FG multiplier, latency (PCL), 1% Low, P99 display frame time and measured total board power when available, in two rows of three at normal widths. Use **Edit monitor layout** to select metrics, drag cards or their handles, rename or hide titles, and adjust window position, size and opacity. On a controller, focus a card and use X to resize or Y to move (equivalent physical buttons on other layouts); confirm or cancel with the configured menu keys. Save a named layout for reuse across games; Restore default layout restores the default cards without modifying rendering settings. Minimal shows NR/SR/FG status icons (green check: confirmed running; gray dash: off; question mark: pending; yellow triangle: needs attention; red cross: failure). See Diagnostics for details. Overview shows FPS, observed FG multiplier and **Latency (PCL)**; the FPS tooltip distinguishes its actual timing source; base FPS remains available in other monitor layouts and as a custom metric. The text link at the top of Overview shows both valid keyboard and controller bindings. Hover the readings, or focus that link with a controller, for their timing definitions. A dash means no valid reading. PCL combines average game input-to-simulation and simulation-to-OS-display time, not the display panel response. Reflex or XeLL mode is shown separately in Frame Gen. Private Streamline pacing keeps Reflex On, with optional Boost; a game-owned mode is preserved.


![Actual F10 in game](images/releases/v3.0.0/expanded/monitor-f10-en.webp)

![Custom monitor layout engineering preview](images/releases/v3.0.0/expanded/monitor-diy-edit-wide.png)

- **Fullscreen:** Auto, the new-install default, converts detected exclusive fullscreen to borderless. Ordinary windowed and already-borderless games keep their original mode. Follow game and Force borderless remain available, and an explicit old choice keeps its value. In legacy OpenGL games, changing a running exclusive window to Auto can restore borderless mode while keeping the original rendering. If the existing OpenGL context uses the exchange swap format, restart the game or let it recreate its context normally to enable the Carrier's copy-format display path.
- **Layer View:** choose NR, SR or FG under Diagnostics, then Depth, Motion, Vector Check or All. Motion shows the vectors that consumer actually used. If it used optical flow, the full-screen view shows that flow without running a second estimate. For NR, the first logical pass is the reference and the output preview is bound to that pass's actual preview resource. Without a bound consumer, the inspector labels the latest session-level record instead of presenting it as a current-frame input. Yellow/warm depth is near, blue/cool is far, stripes mean missing data; motion hue and brightness encode direction and magnitude. Vector Check compares current and previous color when matching history is available. A color-only model has no motion/depth input. Open **Actual input details** for the observed source, dimensions, scale and jitter. Choose Off to stop the diagnostic overlay.

This settings center, its controller interaction, Auto fullscreen and Layer View are included in v3.0.0. The shared menus, controller routing via virtual XInput, actual native/reconstructed/optical-flow Layer View inputs, and matched 4K120 display times have been checked in real games. Hands-on physical-controller and visual acceptance, some output routes, and direct UI GPU timing are still pending. The earlier v2.3.0 uses the interface and fullscreen choices documented below.

<a id="en-start"></a>
### Quick start

1. Open the Nexus window with **Ctrl+F12** or **Menu+View**, and use **Overview → Neural Rendering** to switch NR on or off. **F6** toggles NR for comparison.
2. A fresh install uses **Balanced: Present, model B, one pass at 67%** on compatible DirectX and Vulkan paths. Existing settings are retained. Check the selected profile and actual parameters, then compare the picture. For manual troubleshooting, save your current setup and use **one pass, Auto and After SR** (**Upscaled** in v2.3.0), keeping look and advanced compatibility defaults. This troubleshooting route requires compatible DLSS SR or DLAA output.
3. Return to gameplay and read the top status. If waiting, runtime or resource issues appear, click through to **Diagnostics** and follow the reason.
4. Compare the same scene stationary and moving. **Model styling** changes generation; **Adjust NR's look** controls its resulting light, colour and detail.
5. Save favourite settings to a **custom profile**; use the runtime monitor to watch NR GPU cost while playing.

The v2.3.0 modern layout has **Quality**, **Multi-Pass**, **Frame generation**, **Diagnostics** and **Advanced**. In the classic layout, look for the same-named sections. **Manage profiles** opens a separate window from Quality. Expand all/Collapse all affects the current page or pass's advanced groups. Ordinary edits save automatically. Let the picture settle after changing models, pass count, location or size.

**v3.0.0:** the six pages are **Overview** (pipeline presets and quick switches), **Neural Rendering** (one Pass editor), **Upscaling** (DLSS SR/DLAA and RTX VSR), **Frame Gen** (FG and low latency), **General** (scene data, Auto HDR, fullscreen, driver profile, interface and updates), and **Diagnostics** (receipts and feedback). The FG driver shortcut opens General and offers a return action. Page resets keep saved profile slots. Fullscreen and source-side preferences retain their individual reset controls.

<a id="en-game-preset"></a>
#### Choose one pipeline profile

**v3.0.0.** Open **Overview → Pipeline profiles**, or switch using the current profile in the upper-right corner of any modern page. Start with **Balanced**, or choose Lite to reduce NR work. A compatible empty installation starts with Balanced. Upgrading keeps existing settings, including effects you turned off.

| Profile | NR model / working scale | NR look | DLSS SR suggestion | FG first choice |
|---|---|---|---|---|
| **Lite** | B, one pass, Before SR 75% | Default | Balanced | XeSS-FG |
| **Balanced** | B, one pass, Present 67% | Default | Quality | XeSS-FG |
| **Max** | A + B, two Present passes, 100% each | Cinematic + Default | Quality | XeSS-FG |
| **Custom 1–3** | Per-pass settings | Custom | Custom | Custom |

| Shared behavior | Policy |
|---|---|
| Lite | If Before SR does not deliver an effective result, use Present at 50% where supported; avoid duplicate NR in the same frame. |
| DLSS SR | Explicit manual value or valid game render scale takes priority; the suggested mode is not forced. Recommended models: K for DLAA/Quality/Balanced, M for Performance, L for Ultra Performance. |
| FG | Keep valid native FG; independent FG prefers XeSS-FG, Dynamic where supported, otherwise 3× or 2× as available. |
| Scene data | Valid native inputs → Scene Feed → optical flow and other fallback estimates; motion and depth are selected independently. |
| Official profiles | Request NR, SR, FG, Scene Feed and automatic HUD preservation. |

If VFG is selected manually, Lite/Balanced/Max suggest Medium/Medium/High. Max character masking uses 0.80/0.50 in the two passes. The percentages refer to NR working size only. Extra temporal stabilization and adaptive NR sizing start off. Supported routes prefer Streamline; check the actual path in the [runtime monitor](#en-capture) (**F10**).

Choose **Custom 1–3** to [save a setup](#en-presets). Each NR pass can use Before SR, After SR or Present where supported. To restore Lite's automatic placement after changing the stage, pass count or working size, restore the official Lite defaults. Display and HDR preferences, RTX VSR, FPS targets, frame caps, language and shortcuts are independent.

<a id="en-scenarios"></a>
#### Start with your goal

| Goal | Where to start |
| --- | --- |
| Combine independent looks | Follow the [two-pass example](#en-two-pass-example) for models, looks and results. |
| Reduce NR cost | Reduce passes, then compare [working resolution](#en-resolution); use [GPU A/B](#en-gpu-ab). |
| Keep and switch favourites | Create a [custom profile](#en-presets), then export files or copy share text. |
| Replace FSR/XeSS with DLSS, or adjust native DLSS | [Set up DLSS Super Resolution](#en-unified-sr). |
| Upscale a game without a built-in upscaler or reduce blur at the same resolution | [Set up NVIDIA RTX VSR](#en-video-sr). |
| Convert SDR to HDR | [Set up SDR to HDR](#en-sdr-hdr). |
| Add FG to a game without active FG | [Turn on independent frame generation](#en-estimated-guides-and-fg). |
| Smooth edges at the current output resolution | [Use Nexus DLAA](#en-estimated-guides-and-fg). |
| Use the game's own FG or another FG tool | Keep its settings; check the NR route and FG status in [Diagnostics](#en-diagnostics). |
| Use NR when the game provides no usable motion or depth | [Choose Present and check the available inputs](#en-estimated-guides-and-fg). |
| Fix darkening, colour or halos | Tune Darken, Colour, limits or halo suppression in [result edits](#en-results). |
| Start again | [Restore defaults](#en-reset), then enable the effects you want individually. |

<a id="en-unified-sr"></a>
#### Choose DLSS SR or DLAA and check where it runs

Follow the [installation instructions for your version](#en-install). In v3.0.0, open **Upscaling → DLSS Super Resolution**. In v2.3.0, open **Quality → Processing & compatibility → Unified DLSS SR**. NR can stay off. In v2.3.0 the SR switch starts off. In v3.0.0 the same switch covers all three paths below, including DLAA. Leave your game's upscaler enabled if you already use one.

| Available input | What to do | How to tell what ran |
| --- | --- | --- |
| Game or [mod](COMMUNITY_UPSCALERS.md#english) offers DLSS, FSR or XeSS | Keep the game's upscaler selected. Nexus can reuse DLSS or replace a compatible FSR/XeSS call. | Check the successful call and the game input → output. When Nexus detects active in-game upscaling, it skips a second temporal pass at Present. |
| Embedded FSR 2 on DX12, experimental | Enable FSR 2 in the game and keep [Scene Feed](#en-scene-feed) on. Set the rendering resolution with the game’s quality option. | Nexus can use the game’s motion and depth even without a separate FSR 2 DLL. With unified SR on, a successful DLSS evaluation replaces the final FSR 2 image before post-processing. Otherwise the game keeps its FSR 2 output. |
| Verified DX11 TAA pass, experimental | Keep [Scene Feed](#en-scene-feed) on. In Nexus v3.0.0, try a manual 67% render ratio in *Stray* with the game set to 100%. After loading, check **Actual render ratio**. You can also set the scale in the game. | Equal scene and output sizes give in-engine DLAA. A lower scene resolution can give in-engine SR. If the pass or its inputs cannot be verified, the game keeps its own TAA. |
| Finished image only | Use matching input and output sizes for DLAA on a supported path. On [Bridge](#en-bridge-preview), turn off VSR. To upscale, set both game dimensions below the output. | Present uses the actual sizes. When no separate scene image is available, it also processes the HUD. This step cannot lower the game's internal rendering resolution. |

```mermaid
flowchart TD
  A{"Did the game or a mod deliver SR or DLAA to this output?"} -->|Yes| B["Use the game or replacement result"]
  A -->|No| C{"Did Scene Feed deliver in-game DLAA or SR?"}
  C -->|Yes| D["Keep the result before post-processing"]
  C -->|No| E{"Do the settings and sizes allow processing at Present?"}
  E -->|Yes| F["Present DLAA or SR at the available output size"]
  E -->|No| G["Keep the game output"]
```
**If the game keeps its own TAA**, Present DLAA or SR can still run. Turning off Scene Feed stops pass detection and replacement. Direct game and mod upscaler calls still work. Bridge uses the actual input and output sizes. If you prefer the game's built-in anti-aliasing alone, turn off DLSS Super Resolution.

**Check the result in gameplay.** Compare the reported path and dimensions with the request. If they differ, check the status or fallback reason before adjusting the ratio. [RTX VSR](#en-video-sr) has its own switch and takes priority over Present DLSS on the same output. [NR working resolution](#en-resolution) changes NR cost independently.

**Choose a size in v3.0.0**

- Start with **Follows the game** or **Auto**. A label such as **Auto · Quality** shows the accepted profile suggestion. When **Render resolution** is available, open it to choose a quality mode or drag **Custom ratio** to an exact percentage. Your latest choice replaces the previous size request. Legacy per-mode values remain saved. Reselect the upscaler in the game or restart if the game caches size queries.
- **Actual render ratio** is read-only when the game owns the size. If the ratio is read-only on [Bridge](#en-bridge-preview), adjust the source resolution in the game. For dynamic resolution, check the two percentages in gameplay. They are the input width and height divided by the corresponding output dimensions. For example, 1920×1080 → 3840×2160 is 50% on both axes.
- **Render ratio at last call** is read-only. Both sizes came from the last successful DLSS SR call. Nexus has yet to confirm that the output belongs to this window.
- **Manual override** shows a saved request. Check **Actual render ratio** for the measured value. **Waiting for first valid frame** means the size is still unknown. **Waiting for motion and depth** means the required inputs are not ready. If the sizes do not match, experimental TAA replacement can leave the game’s TAA in place.

**Experimental engine control.** Some games first run at their original size while Nexus checks the in-game path. Look at the dimensions during gameplay. On supported native DX11 routes, an explicit lower render ratio may require restarting the game to attach its independent output. A 100% DLAA cold start does not require that output. If the lower-resolution scene never reaches SR, Nexus requests the original size again. Turning off Scene Feed also releases this control. In the 4K test of *The Forest*, menu clicks followed the visible cursor at 2560 × 1440 internal resolution and the game kept its original display settings on exit.

**Read the model feedback**

| Setting or report | How to use it |
| --- | --- |
| **DLSS SR model → Recommended** | Uses K for DLAA, Quality, Balanced and other supported modes, M for Performance and L for Ultra Performance. With no reported mode, a reliable fixed ratio can guide the choice. |
| **Auto** or **J / K / L / M** | Auto keeps the original model selection. A letter requests that model. M and L may cost more on RTX 20 and 30 series cards. |
| **Last DLSS SR call** and **At creation** | Check the source, actual sizes and submitted mode and model. A last-call label describes an evaluation that may precede the current presentation. |
| **NGX preset report** and **Driver override** | NGX reports on the individual feature when available. The driver reports on the game process and can override your request. A missing feature report leaves the actual model unconfirmed. |
| **DLSS Ray Reconstruction** | This path has its own model. In *The Witcher 3* a successful Ray Reconstruction call can appear in place of a separate SR call. |

![DLSS SR settings and model feedback](images/ui/dlss-sr.webp)

- **DLSS SR version** identifies the runtime used by the last successful super resolution call. For FSR/XeSS replacement and DLAA at Present, Nexus looks in `NR-Nexus/` first when starting its own NGX session. A game that has already initialized NGX can keep its runtime. The NVIDIA driver may prioritize an over-the-air (OTA) update. **Not reported** means Nexus could not confirm the active version.

**FSR 2 compatibility.** Nexus supports recognized public DX11 and DX12 interfaces for standalone FSR 2.0, 2.1 and 2.2. Starting with v1.4.1, the Unreal Engine-specific DX11 path is retired. For DLSS replacement in **The Bridge Curse: Road to Salvation**, use DX12.

**What games actually rendered.** The output stayed at 3840×2160. The DX12 checks below used the new ratio controls. Earlier checks on Vulkan and DX11 show how those games handled size recommendations.

| Game and API | What changed with DLSS Super Resolution |
| --- | --- |
| **The Witcher 3**, DX12 | With XeSS Balanced selected, changing only Balanced to 66.67% raised the DLSS input from 1920×1080 to 2560×1440. Native DLSS Balanced used 1920×1080 at 50% and 2560×1440 with a unified 66.67% ratio. |
| **The Bridge Curse**, DX12 | Setting just the FSR 2 Quality ratio to 50% changed input from 2560×1440 to 1920×1080. DLSS, NR and independent XeSS-FG ran together. |
| **Baldur’s Gate 3**, Vulkan | Performance changed native DLSS input from 2560×1440 to 1920×1080. With XeSS selected, DLSS took over but the game kept rendering at 1280×720 even with Quality requested. |
| **Luto**, DX12 | In the title scene, native DLSS used 2562×1441 by default. Setting Quality to 50% or 75% gave 1920×1080 or 2880×1620. With FidelityFX Upscale selected, DLSS took over but the game kept rendering at 2560×1440 after receiving the 50% recommendation. |
| **Stray** with Luma, DX11 | DLSS replaced the FSR 3.1.2 upscaler. Both this path and native DLSS used a full 4K input with Performance requested. |

Nexus recognizes specific FSR 3.1.2 and 3.1.4 SDK interfaces on DX11. Vulkan FidelityFX Upscale and standalone FSR 2 still need in-game checks. DX11 XeSS replacement is unavailable.

At startup, with unsupported variants or when required inputs such as depth are missing, the game can keep its original upscaler. Ray Reconstruction and frame generation have separate controls.

<a id="en-video-sr"></a>
#### Upscale the finished game image or reduce blur with RTX VSR

**Off by default.** The official main ZIP includes NVIDIA RTX Video Super Resolution (VSR). On a compatible RTX GPU, VSR works independently of NR, DLSS SR, frame generation and optical flow estimation. It processes the finished frame, including text, menus and the game's HUD.

1. Open **Upscaling → NVIDIA RTX VSR**.
2. Select **Fit window or screen** to enlarge the game image while preserving its aspect ratio. Both the width and height of the window or screen must exceed the game's output size. Otherwise VSR reduces blur at the original resolution. **Deblur only** always keeps that resolution.
3. For **1920×1080 → 3840×2160**, choose 1080p in the game and use a 4K window or screen. Restart the game after enabling VSR or changing output modes. Check **VSR output** for the actual dimensions. Some games still send 4K after you lower the internal render scale. In that case VSR processes **4K → 4K**.

**Vulkan windows (experimental).** If the game still sends 4K, try **Vulkan input scale** under **Fit window or screen**. The default **100%** keeps the game's choice. **50%** requests a 1080p frame for a 4K window. Restart and check the result. Also set the game to 1080p to reduce its rendering work. This setting affects the finished frame, so text and HUD elements can lose detail. Return to **100%** if the game ignores the size or menus stop lining up.

![Vulkan at 50% input scale with VSR upscaling from 1080p to 4K between two Present NR passes](images/ui/video-sr.webp)

You can adjust these controls while playing.

| Control | What to try |
| --- | --- |
| **VSR quality** | Start at the default **2**. Same-resolution 4K deblur has a high GPU cost. On RTX 5090 D, quality 2 / 50% development measurements were about 2.82 ms for 4K deblur versus 0.61 ms for 1080p-to-4K upscaling (different inputs, model time only). Try **1** or disable deblur if GPU headroom is limited. The four settings select standard levels 1–4 for upscaling and Deblur levels 12–15 at the same size. |
| **VSR strength** | Starts at **50%**. Raise it for sharper outlines or lower it if fine textures shimmer, text looks too sharp or film grain stands out. At **0%** the model still runs. To reduce GPU load, lower VSR quality. |
| **NR passes before VSR** | Set all NR passes to **Present**. The default **0** runs VSR first. With two passes, **1** runs NR → VSR → NR, and **2** runs VSR last. Values up to **4** are saved and capped at the current pass count. |

**VSR output** shows the passes that ran on either side of VSR. Hover over the result for the number of base frames accepted for this output. The count excludes generated frames and does not measure physical display refreshes. Switch VSR off to compare with ordinary scaling. Restart with VSR off to return to the game's original output path.

With NVIDIA frame generation on DX11 or DX12, you can keep the runtime monitor and ReShade FPS counter visible. Check the active multiplier in the monitor. These overlays are processed with the game image, so small text may shimmer during camera movement.

In some exclusive fullscreen games, menu clicks can land away from the cursor after upscaling. Use the keyboard or a controller to navigate, or select **Deblur only** and restart to keep the original dimensions.

**Compatibility.** VSR uses DX11 Bridge, DX12 or Vulkan through DXGI. Game and frame generation combinations are still being tested. On Vulkan, the native AMD FSR frame generation path owns the output and cannot run VSR. If VSR stays unattached after a restart, try with frame generation off. Check the companion files if the component is unavailable. During warm-up or when VSR is busy, fails or cannot use the current format, Nexus tries ordinary scaling.

<a id="en-sdr-hdr"></a>
#### Convert SDR games to HDR

This feature converts the finished SDR game image into an HDR output, with or without Neural Rendering, super resolution or frame generation. Native HDR is still preferable when available.

1. Enable HDR in Windows for the game's display. Turn off other SDR-to-HDR converters, such as Windows Auto HDR, RTX HDR or ReShade inverse tone mapping, before comparing Nexus.
2. Open **General → SDR to HDR** and select a method. Start with RenoFX + HAnS on compatible hardware, or RenoFX for a lighter effect. In v3.0.0, SDR to HDR and HAnS strength share the **General** page.
3. Restart the game after first enabling HDR. Nexus automatically chooses the compatible HDR10 or scRGB output for the active rendering and frame-generation path. Internal HDR processing can use a linear floating-point image even when the actual output is HDR10.
4. Check **HDR output** for the active method, actual output format and resolved peak brightness once the path is active. Compare the same scene with the converter off/on and tune highlights and reference white to your display. The converter is off by default. For the actual signal, open **Diagnostics → HDR signal path**. For example, an SDR input can pass through a linear scRGB image (RGBA16F) and still be presented as HDR10. A direct path skips the intermediate row.

![SDR-to-HDR method, output status and brightness settings](images/ui/sdr-hdr.webp)

*Interface preview: RenoFX + HAnS with automatic peak brightness. The Windows peak shown is example data.*

| Method | When to choose it |
| --- | --- |
| RenoFX | Shader-based highlight expansion with modest processing requirements. |
| RenoFX + HAnS | Emphasizes small, bright highlights such as lamps. Broad white surfaces stay closer to SDR white and may look dimmer than with RenoFX. |
| NVIDIA TrueHDR | AI reconstruction of HDR from SDR. Requires a compatible NVIDIA RTX GPU and runtime; this version uses TrueHDR 1.2.3.0. While preparing or when unavailable, Nexus uses RenoFX and shows the reason. |

| Setting | Default; range / use |
| --- | --- |
| Brightness source / Peak brightness | **Auto** (default): use an explicit valid RHI peak when configured, otherwise Windows' effective peak for the actual game-window display. If neither is available, use 1000 nits. **Custom**: 400–4000 nits (TrueHDR up to 2000 nits). |
| SDR white | 203 nits; 80–400 nits. Adjust normal whites and UI brightness before tuning highlights. |
| Highlight boost | 100%; 0–100%. Controls expansion above reference white. |
| HAnS strength | **General → SDR to HDR**, when HAnS is selected. 100% (default) favors local highlights; lower it to brighten broad areas. At 0% the image matches RenoFX. |
| Saturation / Contrast | 100% each; 0–200%. Neutral starting values. |
| HUD protection | 50%; 0–100%. Limits boosting bright text and UI-like edges; similar scene details may also be affected. |

**Peak brightness integration with RHI:** Select **Auto** in RHI and apply the brightness setting to let Nexus follow the actual game display, while RenoDX and Luma continue to use RHI's detected value. Entering a global value or selecting an explicit per-game display-mode value in RHI overrides the display value. Your **Custom** choice inside Nexus always takes priority. In older RHI settings where the origin of a saved number is unknown, select Auto once to restore display-following behavior. Technically, `NRHdrPeakNits=0` enables automatic selection, and `NRHdrRhiPeakNits=0` clears the RHI override; if Windows has no valid reading, Nexus uses 1000 nits. Windows reports the effective peak, including available calibration. The selected method's supported peak range still applies. Nexus detects the game display without RHI. RHI synchronization requires an RHI version supporting these settings.

**Recovery:** if the image looks over-bright, lower reference white and highlights, or select Off and restart the game. If an HDR output surface is already active, Off preserves SDR near the chosen reference white on that surface until restart. A recognized native HDR source or external HDR converter is passed through without a second expansion; not every external filter declares or identifies its output. Disable competing converters manually if detection is uncertain, and check the actual output status after restarting. Nexus SDR-to-HDR controls are separate from NR's HDR source and brightness-protection controls.

Tested in games on RTX 5090 D: DX11 HDR10, DX12 HDR10/scRGB and Vulkan HDR10. In vkQuake/LibreQuake, all three methods worked without frame generation; HAnS also ran at 3× with Frayxel-FG and Streamline. AMD Radeon integrated graphics ran RenoFX and HAnS in that Vulkan game. Native HDR, PumboAutoHDR (PQ) and Stray with Luma (scRGB) passed through. In The Bridge Curse, external RenoDX Upgrade + RenoFX let players set scene and HUD brightness separately. When using that pair for conversion, leave Nexus SDR to HDR off. In Cyberpunk 2077 with the game’s own 4× DLSS Frame Generation, RenoFX and HAnS converted each displayed base and generated frame from 8-bit SDR to HDR10. This differs from Nexus-managed frame generation, where the source frame is converted before interpolation. TrueHDR fell back to RenoFX in Cyberpunk; its startup fix passed standalone tests and awaits a game retest. The proprietary NVIDIA TrueHDR, VFG and VSR components are governed by the original NVIDIA terms supplied in the package; see [Third-party notices](../THIRD_PARTY_NOTICES.md).

<a id="en-scene-feed"></a>
#### Use game motion and depth with Nexus Scene Feed

**v3.0.0.** Open **General → Scene data**. **Scene Feed** starts on. It looks for usable game resources and can reconstruct motion or [replace compatible TAA or embedded FSR 2 passes](#en-unified-sr). Turning it off stops discovery, including [Bridge game depth](#en-bridge-preview), stops reconstruction, releases the active scene data and returns those passes to the game. Direct game and mod inputs, color transfer and supported estimation remain available.

![Nexus knowledge pipeline](images/releases/v3.0.0/expanded/knowledge-pipeline-en.png)

The shipped v8 catalog has 294 game profiles, 623 rules, 1,163 fields and 42 reports. Per-field confidence and evidence preserve applicability and uncertainty; matching calibration can be reused. Explicit anonymous, redacted contributions are reviewed for shared knowledge updates.

| Step | What Nexus uses |
| --- | --- |
| 1. Check motion and depth separately | For each input, matching data supplied directly by the game or mod takes priority over resources found by Scene Feed. Some games write motion only for certain objects. **Reconstructed** can mean Nexus kept those vectors, including explicit zero motion, and filled gaps using the camera and depth or consecutive game frames. |
| 2. Fill only what the algorithm needs | Missing motion can use optical flow. Choose **Motion estimator** to adjust it. Usable depth stays available. A flat depth plane is used only where the algorithm accepts one. Color-only paths need no extra motion or depth estimation. |
| 3. Check the result | Open the [runtime monitor](#en-capture) in gameplay and look at **Scene data** for the source and validity of each input. Use your assigned key, including **F11** on older bindings. If estimated motion is still unavailable, Nexus keeps a supported fallback or skips that operation. |

NR, SR and FG can use different sources in the same frame. Moving an NR pass leaves source selection automatic. When DX11 provides motion for only part of a scene, Nexus can keep those pixels, including stationary ones, and fill gaps using available scene data.

**Starting the game again.** Scene Feed remembers how to find and read game data. It can use a matching, confirmed reading immediately and continue learning other inputs. A different layout, such as a different anti-aliasing mode, may need its own reading. The included rules work offline. The manager and add-on share rule updates. Updated rules take effect on the next launch and keep your local learning.

**Checking a game.** Open **Diagnostics → Scene Feed rules** to see the data version and which readings are available or still learning. The [runtime monitor](#en-capture) shows the inputs actually used. If **Check game settings** appears during gameplay, check the suggested option in the game, such as TAA. Nexus leaves this choice to you.

**Contributing game results.** In the development plugin, open **You can make Nexus smarter, too!** in Overview or Diagnostics. Open **Compatibility** in NNM for the same cross-game contribution. Select **Contribute my game results** once to authorize the new results already saved on this PC. You can expand contribution details to see which games and observations are included, even when Scene Feed was off. No game selection, account or form is required.

The contribution contains technical game versions, GPU/driver and observed NR, SR, FG and Scene Feed results—not logs, screenshots, textures, file paths, accounts or device IDs. The network provider handles the connection; the private review inbox does not use a network address as contributor identity. Successful receipts mean received for review, not published rules. Pending submissions remain private until reviewed; there is no automatic deletion schedule. Only the project maintainer can approve retention or archive operations. If intake reaches quota, unsent results stay on your PC. Contributions go to the private online inbox. If the service or connection is unavailable, unreceived results stay on your PC. Pending batches can be retried, cancelled or exported; later gameplay requires another contribution click. **Manual report options** retains the older JSON/GitHub draft workflow.

**Keeping the HUD separate.** Nexus gives priority to a matching HUD-free image supplied by the game or a mod. Where the game draws the interface separately, Scene Feed can also capture the scene before the interface is added. With Bridge, this happens in the game. Carrier uses that snapshot. The game can still draw the complete frame when no separate image is available.

**HDR and frame generation.** Leave the game's native HDR enabled. If the selected frame generator needs HDR10, Nexus can convert scRGB to HDR10 for that step and apply the same conversion to the HUD-free image. Compatible formats pass through directly. This works with **SDR to HDR** off.

Two optional controls under **Scene data** start off. Try one at a time in the same scene. Turning off **Scene Feed** suspends both and keeps your choices.

| Control | When to try it |
| --- | --- |
| **Picture motion layers** | When motion is reconstructed from images and foreground objects move differently from the background. Check object edges as you pan. This can cost extra GPU time. |
| **Detect stationary UI** | When fixed HUD elements smear during movement. On paths that can separate the scene and HUD, compare the reticle and menus while turning the camera. |

| Game and API tested in development | Inputs observed during gameplay |
| --- | --- |
| *The Witcher 3* · DX12, native DLSS | Both Max passes used game motion and depth with DLSS Frame Generation on and off. |
| *Resident Evil 4* (2023) · DX12, embedded FSR 2 | With external mods isolated, 4K borderless mode and FSR 2 Performance, NR and XeSS-FG used game motion and depth with unified SR on and off. The DLSS input was 1920 × 1080. |
| *The Bridge Curse* · DX12, FSR 2 replaced with DLSS | NR received game motion and depth before SR and at Present. |
| *The Bridge Curse* · DX11, Scene Feed replacing temporal upsampling | At 2954 × 1662 → 4K, DLSS SR, NR and XeSS-FG used game depth and reconstructed motion. In the sampled hallway, the game left object motion blank, so Nexus filled those pixels using camera motion and depth. |
| *Baldur's Gate 3* · Vulkan, native DLSS | Both Present and Lite's Before SR pass used game motion and depth. |
| *Portal 2* · 32-bit Bridge | With SR off, NR and XeSS-FG used game depth in both tests. DX9Ex used NVIDIA Optical Flow with MSAA off. Vulkan used camera-based motion reconstruction with **Scene Feed** on and 4× MSAA. |
| *Just Cause 2* · 32-bit DX10.1 Bridge | With SR off, NR and XeSS-FG used depth throughout the sample. Motion came from NVIDIA Optical Flow or camera reconstruction. The benchmark did not exit normally. |
| *Tomb Raider* (2013) · 32-bit DX11 Bridge | In the 4K benchmark, **Scene Feed** supplied game depth and motion reconstructed from the camera to NR and XeSS-FG with SR on or off. At 1:1, DLAA used the same inputs. The earlier depth capture also worked with NVIDIA Optical Flow. |
| *Xonotic* · 32-bit OpenGL Bridge | The earlier OpenGL capture supplied depth to NR and XeSS-FG with SR off. The unified switch is pending game verification. |
| *Stray* · DX11 | With Luma's FSR integration, NR used game motion and depth. With Scene Feed, 4K DLAA, NR and XeSS-FG used reconstructed motion and game depth while stationary and turning. At 2954 × 1662 → 4K, DLSS SR, NR and XeSS-FG kept the game's object vectors, including explicit zero motion, while filling gaps. With game HDR and **Detect stationary UI** on, XeSS-FG also received a separate HUD-free HDR10 image. |

These checks cover the listed inputs and paths. Check image quality in motion for your own settings.

<a id="en-estimated-guides-and-fg"></a>
#### Estimate missing inputs or turn on independent frame generation

**v3.0.0.** If the game lacks a compatible upscaler, try **Hook point → Present** for NR. For edge smoothing, enable [DLSS Super Resolution](#en-unified-sr). With a verified 1:1 path, check for DLAA and equal input and output sizes. NR and FG can stay off.

**v2.3.0.** Enable **Optical flow estimation** when needed. For Present NR, select **Depth and motion → Optional**. For same-size antialiasing without another temporal upscaler, use **DLAA (Estimated Motion)**. The separate switches belong to this version.

**Independent FG** works with NR off. In v2.3.0 you need to turn it on. Open [Frame generation](#en-frame-generation) to check the algorithm and output method. Restart when prompted. Check for active game FG first to avoid enabling a second generator.

### Everyday controls

<a id="en-quality"></a>
#### Neural Rendering: model, location and look

![v2.3.0 Quality page: historical interface](images/ui/quality.webp)

*Historical v2.3.0 interface example; in v3.0.0 use Neural Rendering. See [adaptive resolution](#en-resolution) and [x2 edit reuse](#en-edit-reuse).*

Compare off/on with **Neural Rendering/F6**. **Auto** is the base model default before applying a profile. Compatible runtime **310.9.16.0** supports **A (Legacy)/B (Small FP8)** for comparing appearance and cost.

In v3.0.0, Overview contains the six profiles and quick switches; the Neural Rendering page groups per-pass controls. In the historical v2.3.0 Quality layout, the F6 toggle and six quick profiles sat at the top, followed by three sections. **Core quality** orders model, strength, working resolution/scale and upsampling, with current Pass 1 size evidence. **Processing & compatibility** contains **Hook point** (processing location), HUD options for Present, and collapsed low-frequency HDR options. The [Frame generation tab](#en-frame-generation) groups FG controls. **Appearance & result** keeps common model styling controls visible, with the four advanced result groups available to expand as needed.

For an initial look comparison, choose **After SR**. To compare the cost of a smaller input, try **Before SR**. With Ray Reconstruction, NR stays on the compatible After SR path. **Present** processes the finished frame with **Keep the HUD** on by default. If the HUD still changes, try After SR. See [location names in v2.3.0](#en-present).

**Style, Local tone, Model structure and Character/skin** shape generation; **Adjust NR's look** shapes its result. Use both together. See [parameter reference](#en-parameters) for defaults.

<a id="en-frame-generation"></a>
#### Frame generation: algorithm, output method and current window

Use the **Frame Gen** page. It separates saved settings from the engine actually attached to this window. Changing the attached engine, or enabling frame generation for a window that was created without it, requires a game restart. The warning stays on the relevant control until the setting is reverted or the new window adopts it. If a game or OptiScaler already owns presentation, **Provide inputs to external FG** controls only Nexus’s contribution on a supported route. **External frame input submitted** confirms the handoff, while the external generator’s use of the input and actual display remain unconfirmed.

**NVIDIA driver settings.** For in-process installations the frame generation tab changes the current game’s NVIDIA profile. Executables sharing that profile share these changes. **Driver G-SYNC** allows or disables G-SYNC for the game. Enable it on the display first. **Driver V-Sync** offers Global, App controlled, Force off, Force on and Fast Sync. For other engines, **Driver FPS limit** sets the per-game cap.

With **Bridge**, choose **Game PID** for the original game or **Display PID** for the Carrier under **Driver profile**. Each V-Sync or FPS limit change applies to all instances of that executable path after restart. **Global** restores inheritance. Shared or ambiguous profiles are read-only. **VRR policy** reports the driver's mode, override, request and state values. Check actual VRR on the display. Reflex controls apply to Streamline output. Automatic driver limit takeover is reserved for in-process installations.

**Automatic V-Sync**. With **NVIDIA Streamline** output, **Driver V-Sync** shows **On by default** for the driver’s **App controlled** setting. When Streamline supports V-Sync, Nexus enables it even if it’s off in the game. Choose **Force off** and restart the game to disable it. Driver overrides take priority. Opening this page leaves the profile unchanged.

**Streamline FPS limit.** V-Sync and G-SYNC together let Reflex cap just below the display refresh rate (about 116 FPS at 120 Hz). For a different cap, use a VRR preset or **Custom** (20–1000 FPS). Fixed and dynamic multipliers share the same limiter.

| Version | How to manage the cap |
| --- | --- |
| v2.2.0 | Nexus automatically migrates this game's driver cap to Reflex when Nexus Streamline output is active, preserving the tighter existing limit. Restart if the page says the saved driver cap has changed. If another app later changes the profile, Nexus asks you to review it before taking over again. Shared profiles require confirmation. Choose **Stop managing and restore driver cap** before uninstalling or to return to manual driver controls. While the old Streamline output is still active, Nexus retains the Reflex cap until the restored driver limit takes effect after restart. If that output stops, the restart notice stays visible. To retain the current setting instead, choose **Keep current driver cap and stop managing**. |
| v2.1.0 | Choose **NVIDIA Reflex** (default) or **NVIDIA driver**. To clear an active driver cap, choose **Turn off the driver limit** and restart. |

**Off** removes the extra Reflex cap; automatic VRR limiting and latency control remain available. When automatic management is stopped, **Global** restores the game's inherited driver cap. A stricter game or startup limit still applies until it changes or the game restarts.

**Menus and pre-rendered cutscenes.** Nexus independent frame generation can also work in these scenes when estimated optical flow can use the frames the game presents. This was observed in Mafia: Definitive Edition. Open the runtime monitor to check whether frame generation is active in your scene.

**Checking HDR brightness.** Use **Lilium's HDR analysis** (`lilium__hdr_and_sdr_analysis.fx`, in RHI's **Lilium HDR Shaders** pack). Put it after [Present NR](#en-present) and your brightness and black-level adjustments to measure their combined result. To inspect the input to NR, put the meter immediately above **NR Nexus**. NR can then process the meter text too. Lilium measures that point in the ReShade effects list. In games such as Stray, Nexus converts SDR to HDR **after** this list: Lilium correctly shows SDR (Gamma 2.2) even when the display receives HDR10. Use **Diagnostics → HDR signal path** to check the output format; to measure its pixel brightness, use an HDR desktop capture that preserves linear scRGB or HDR10. Changing Lilium’s color-space override does not move its measurement point.

**v3.0.0.** The [official profiles](#en-game-preset) enable FG and request XeSS-FG. Keep **Auto** for input unless you need a specific integration. Check [Scene data](#en-scene-feed) separately for the motion and depth each feature uses.

| Step | Choice |
| --- | --- |
| Input at startup | **Auto** can keep a working game FG path or use independent Nexus FG. To change it, open **Frame generation → FG input (advanced)**, select **Nexus FG** or a detected game protocol and restart. Existing manual selections are kept. |
| Algorithm → output method → multiplier | If you have not chosen an algorithm, review the recommendation on first enable. Choose how extra frames are generated, then how they are paced and how many to generate. Follow restart prompts for the selected path. |
| Verify in gameplay | Open **View this window’s FG diagnostics**. Check the active input, algorithm, output method and measured FPS. Game FG and Nexus FG do not stack. |

A change in scene data does not switch algorithms, inference backends or SDKs every frame or rebuild the swap chain. You can still change supported settings during play. A pending choice stays yours until confirmed.

**v2.3.0** starts with Nexus FG input and XeSS-FG selected. The **Enable frame generation** switch at the top shows your current shortcut. Choose an algorithm to use the recommended output, or select a different **Output method** directly below it. Nexus keeps your algorithm choice while it checks the available output methods. After restarting, open **View this window's FG diagnostics** to see the active method and measured frame rates. The frame generation page keeps its settings and shows action-related feedback, such as a required restart or an unsupported choice. Open the top-level **Diagnostics** page for the current Streamline group multiplier, pending status, 1× limit warnings and Reflex limit refusal. Nexus prefers compatible Streamline output and keeps a method you choose explicitly, even if it’s unavailable.

| FG algorithm | Output method | When to choose it |
| --- | --- | --- |
| NVIDIA VFG | NVIDIA Streamline or Nexus | Both need only color frames. Choose Nexus for software Auto, 7×–8× or FP16 scRGB on a compatible DirectX window. |
| XeSS-FG | NVIDIA Streamline, Intel SDK or Nexus | Streamline uses its reported multiplier range. Independent XeSS-FG uses Nexus at 2×; at 3×–6× it uses the selected higher-rate method where supported. On the tested RTX 5090 D standalone Carrier route, the unmodified native Intel SDK rejected 3× (−4); use the compatible Nexus or Streamline output. |
| DLSS-G | NVIDIA Streamline | Fixed 2×–6× within device capability; native Dynamic requires separate session support. |
| Frayxel-FG | NVIDIA Streamline | Color-only optical flow with three quality levels; no game motion or depth needed. |
| AMD FSR FG | AMD FSR | Fixed 2× on compatible inputs. |

![NVIDIA VFG selected, with NVIDIA Streamline and Nexus pacing shown directly below the algorithm.](images/ui/fg-route.webp)

**NVIDIA VFG with Streamline.** On compatible DX11 Bridge, DX12 or Vulkan windows, turn off the game’s own FG, select **Nexus FG**, then select **NVIDIA VFG** with **NVIDIA Streamline** output. Enable frame generation and restart. The live multiplier range depends on the current output.

VFG needs no separate motion or depth estimation. The quality control applies to both output methods. In older RHI versions, “NVIDIA VFG” means Nexus software output, while “NVIDIA DLSS MFG” with the VFG model means Streamline output. These are distinct: selecting software VFG preserves its 7×/8× and Auto settings.

**Frayxel-FG.** Select **Frayxel-FG** under **FG algorithm**, choose a quality level, enable frame generation and restart the game. Start with **Standard**; try **Balanced** or **Performance** if generation time is high. Restart after changing quality. Frayxel-FG uses two consecutive color frames. It needs no separate motion or depth estimation. Enable **Enhanced HUD protection** during play if you see trails around interaction prompts or menu text. The original Frayxel-FG protection remains active when the enhancement is off. The enhancement defaults to **Off** to prioritize performance; existing saved choices are retained. The 0.9.1 SDK adds upstream SDR border reconstruction improvements. Standard and Balanced also reduce trails around stationary HUD outlines in SDR with this option off. A real separate Nexus/ReShade overlay stays out of motion estimation in either mode. Real game tests confirmed improved Stray prompts and that the reported Mafia menu ghosting is gone with the final standalone SDK.

![Frayxel-FG HUD protection in Stray and Mafia: Definitive Edition](images/releases/v2.2.0/frayxel-hud-quality.png)

*4K, RTX 5090 D, independent development evidence: matched-input Stray comparisons and separate live Mafia menu runs. The latter are not matched A/B. The measured final ten menu phases had zero out-of-envelope text halo pixels.*

![GPU time by quality and multiplier with Frayxel-FG enhanced HUD protection](images/releases/v2.2.0/frayxel-hud-gpu-cost.png)

*Median GPU time per complete generation batch, 20 samples per setting, 4K SDR RTX 5090 D; display and CPU waits excluded. The enhanced path uses more GPU time. [Public evidence and contribution](https://github.com/shiquc/Frayxel-Frame-Generation/pull/1#issuecomment-8070373319).*

| Graphics API | FG input | Tested on an RTX 5090 D at 4K HDR |
|---|---|---|
| DX11 Bridge | Nexus FG | Stray: fixed 3× and native Dynamic 2×. |
| DX12 | Nexus FG or a compatible native game input | The Witcher 3: native DLSS-G fixed 2×–6× and native Dynamic 3×/4×; native XeSS-FG and FSR FG fixed 3×. Like a Dragon: Infinite Wealth: native FSR 3.0 FG fixed 3×. |
| Vulkan Bridge | Nexus FG | Baldur’s Gate 3: fixed 3×; native Dynamic switched between base-only and verified 2× groups in a two-pass NR scene. |

Output is **NVIDIA Streamline**. A compatible game-owned DLSS-G input keeps its existing output session; the other supported inputs use Nexus’s session. Available multipliers depend on that session and GPU. This version uses the upstream Frayxel 0.8.3 GPU shaders. The [CUDA/Tensor Core experiment](../tests/frayxel-cuda-full.md) was slower end to end. RTX 20/30/40 and mixed-GPU configurations await real-hardware testing. See the [0.8.3 quality and performance results](../tests/frayxel-083-update.md) and [HUD improvement and validation](../tests/frayxel-hud.md).

**Testing on your GPU?** Note the game/API, GPU and driver, input, fixed rate or Dynamic cap, and the displayed rate and base FPS in the same scene. If possible, attach the Nexus diagnostic report plus a short FrameView capture while standing still and turning the camera.

**Dynamic MFG.** With **NVIDIA Streamline** output on a compatible device, select **Auto** under **FG multiplier**. New configurations default to Auto (native Dynamic MFG, automatic target and ceiling); existing fixed or explicitly chosen rates are preserved. Streamline and the driver choose the rate for DLSS-G, XeSS-FG, NVIDIA VFG and Frayxel-FG. Switch back to a fixed rate during play where supported. See the [v2.0.0 switch and latency measurements](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v2.0.0#user-content-nr-nexus-v2.0.0-en).

- **Dynamic MFG** targets the current display’s refresh rate by default. You can set a different target in the NVIDIA app or RHI. With V-Sync active, Streamline ignores a custom target and aims near the refresh rate. The FPS limit controls the output ceiling separately.
- **Dynamic MFG maximum** can request a lower ceiling where supported. The driver may deliver base frames alone. When you switch, a few groups can exceed the new maximum. Some Vulkan games read the maximum only at startup. Restart the game if the new value does not take effect.
- The runtime monitor prefers an attributable complete displayed frame group; when unavailable, it can report the last confirmed driver-submitted group with its source. The tooltip identifies the source, including Streamline when used. **View this window's FG diagnostics** can show both counts; the top-level **Diagnostics** page shows the current group's model and pending status. The driver finishes asynchronously, so the counts can refer to adjacent groups. **Base frame only** means 1×. The display can still drop frames.
- A driver override from NVIDIA App or RHI can remain active over a fixed choice. Clear that override and restart to return control to Nexus. If Auto is the unset default and native Dynamic is unavailable, Nexus selects a compatible fixed rate in the same output, usually 3× or 2×; an explicitly selected rate remains saved.

In Dynamic MFG, the matching Reflex preset yields to automatic VRR limiting. A lower requested cap can hold the multiplier at 1× below your target. Check **Current limit setting** and the persistent driver-management status on the frame generation page; the top-level **Diagnostics** page shows the current multiplier and any Reflex limit refusal.

With V-Sync on and VRR off, displayed FPS can follow the refresh rate even with a lower Reflex limit. Compare **Current limit setting** with **Displayed output FPS**.

**NVIDIA Reflex and input latency.** With **Nexus FG** and the bundled Streamline output, Nexus can use Reflex even in games without a built-in Reflex option. When a game polls Windows input on a separate thread, Nexus can automatically move that poll later while rendering is already waiting. Standalone NVIDIA VFG can also use its existing frame pacing wait for this adjustment. When the game controls Streamline output, it keeps its own Reflex timing. When Nexus takes over output, it handles the wait and keeps the game's latency probes separate from its own. Avoid enabling a second Reflex injector or stacking FPS limits.

In compatible games, the NVIDIA **Alt+R** overlay and FrameView can show an estimate of PC latency. Nexus can use a few separate camera movements to refine which frame picked up the input. Depending on the model and the data available, Nexus checks motion vectors or compares a small area in consecutive game frames. The reading can rise by one base frame as the estimate settles, even when the camera responds faster. Generated frames can appear before the corresponding game frame. When both the game and Nexus report latency, the tools can mix their samples. A missing reading or 0 ms means the tool has no usable sample. Compare camera response in the same scene at the same base and output frame rates.

**Recommended starting settings for v2.3.0**

These setups use **NVIDIA Streamline** output. Keep **V-Sync** on. Nexus enables Reflex by default with its own Streamline runtime and respects the game’s Reflex setting when using the game’s runtime. With Reflex, G-SYNC and V-Sync active, FPS normally stays below the refresh rate without an extra limiter.

1. **No built-in upscaling.** Check [community upscalers and installation instructions](COMMUNITY_UPSCALERS.md#english), starting with Luma for DX11. If a compatible mod gives that game DLSS, enable it and try the next setup. Otherwise, in **Quality**, enable **NVIDIA optical flow estimation** and turn on NR with **Hook point** set to **Present**. Use **NVIDIA RTX VSR** to upscale a lower-resolution game image; enable **Deblur only** selectively because 4K deblur is GPU-intensive. In **Frame generation**, set **FG input** to **Nexus FG**, choose **NVIDIA VFG** as the algorithm and **NVIDIA Streamline** as its output method. Optical flow is for NR here, not for VFG.
2. **Upscaling, but no built-in frame generation.** If the game uses a supported FSR or XeSS mode, leave it selected in the game and enable **DLSS Super Resolution** in Nexus. If the game already runs DLSS, keep it. In **Quality**, turn on NR and set **Hook point** to **Present**. In **Frame generation**, select **Nexus FG** for **FG input**, **XeSS-FG** as the algorithm and **NVIDIA Streamline** as the output method.
3. **Compatible built-in frame generation (DX12).** Enable frame generation in the game. In Nexus, turn on NR and set **Hook point** to **Present**. In **Frame generation**, pick the matching game option under **FG input** (for example, **DLSS-G**), choose **XeSS-FG** as the algorithm and **NVIDIA Streamline** as the output method. Leave optical flow estimation off if the game provides the inputs.

Turn on **Frame generation** in Nexus, then restart after changing its input, algorithm, output method or the VSR output mode. Open **View this window's FG diagnostics**, or use the runtime monitor, to see what is active.

**Use the game’s native FG inputs (DX12).** The input selects the game protocol or Nexus FG. The algorithm generates the extra frames, and the output method schedules them. With **Nexus FG** input, leave the game’s own FG off.

1. Enable FG in the game. In v3.0.0, start with **Auto**. For a manual setup, choose **XeSS-FG** or **DLSS-G** under **FG algorithm** first. Then select the matching detected **FG input** from DLSS-G (Streamline 2), FSR FG (FidelityFX API), FSR 3.0 FG (older SDK) or XeSS-FG.
2. Turn on **Frame generation**, set **FG multiplier** and restart to apply the selected engine and input. The two multipliers do not stack. When the game supplies valid motion, Nexus can use it directly. With **NVIDIA Streamline** output and compatible **DLSS-G** input, either algorithm can use the game's own Streamline output and retain game-controlled Reflex. The DLSS-G model keeps the game's original generation and lets Nexus control the multiplier. The XeSS-FG model uses Intel to generate the extra frames. With other supported inputs, Nexus uses its bundled Streamline output. With **standalone Intel XeSS-FG** and DLSS-G input, the game keeps its Streamline session and Nexus uses another pacing mode.
3. Check **This window** for the input and engine in use. If the selected model still lacks a required input after handover, only base frames are shown. To switch back, choose **Nexus FG**, turn off the game's frame generation and restart.

All four game inputs have been tested with Intel XeSS-FG at 3× on DX12. DX11 and Vulkan accept only **Nexus FG** as input. AMD FSR and NVIDIA VFG engines also require **Nexus FG**.

For **DLSS-G → Intel XeSS-FG**, **Use XeLL instead of Reflex (experimental)** is off by default. To try it, enable the option and NVIDIA Reflex in the game, then restart. PC latency reporting still works. In the Witcher 3 comparison, XeLL did not reduce measured latency. XeLL doesn't use Reflex Boost, and games that set their own Reflex FPS cap keep the original Reflex wait.

**The Witcher 3.** If the game’s XeSS-FG produces no extra frames, select **XeSS-FG** under **FG algorithm** in Nexus. In v3.0.0, expand **FG input (advanced)**. If **XeSS-FG** is listed under **FG input**, select it, enable frame generation in Nexus and restart the game.

**Using the game’s motion and depth.** In v3.0.0, **XeSS-FG** and **AMD FSR FG** on DirectX can use matching game inputs. Nexus checks motion and depth separately and can estimate missing motion automatically. Check [Scene data](#en-scene-feed) to see the sources in use. NVIDIA VFG uses two consecutive color frames and needs neither motion nor depth.

On DX12, Nexus checks which scene matches the main view. If post-processing obscures the connection, it can compare the images and briefly reuse the match for the same source. Motion and depth still need to match the current frame.

In **The Bridge Curse: Road to Salvation** on DX12, DLSS replaced FSR 2, NR used the game’s motion and depth, and independent Intel XeSS-FG (XeMFG) displayed generated frames using those inputs. Independent XeSS-FG also displayed generated frames using game motion and depth in **Sword and Fairy 7** on DX12 and **Stray** with Luma on DX11.

If extra frames are missing, check **This window** and **Motion vectors**. Use windowed or borderless mode for XeSS-FG. In exclusive fullscreen, Nexus keeps the base frames. Even with in-game FG off, a game plug-in may still control presentation. For example, The Witcher 3 can keep its DLSS-G plug-in attached. Leave only one frame generator in control.

**FG output FPS limit** sets one ceiling for base and generated frames together on independent AMD FSR, Intel XeSS-FG and NVIDIA VFG. At 4×, delivering 104 FPS takes 26 game frames per second. You can leave the game's limiter off. AMD FSR inserts at most one frame per base frame. Slow rendering or late generated frames can lower the displayed rate. Press Enter to save. Saving **0** clears the Nexus limit. Until you save a value, an older XeLL limit applies only to XeSS-FG. **Current output limit** shows which limiter is active when confirmed. The window’s measured FPS is shown separately.

**XeSS-FG output.** Streamline uses the NVIDIA session. On the independent path, Nexus paces 2× without changing your saved higher-rate preference. NVIDIA Control Panel’s game-profile limit is independent of that preference.

At 3×–6×, explicit **Intel SDK** requires SDK pacing; explicit **Nexus pacing** schedules Intel-generated frames on Nexus. A rejected strict SDK request can leave only base frames. The recommended independent policy tries the SDK first, then Nexus. **Current pacing** identifies the provider that actually handled the latest confirmed group.



**FG multiplier** shows the choices for the selected engine. AMD FSR uses 2×, standalone Intel XeSS-FG uses 2×–6×, and NVIDIA VFG uses 2×–8×, subject to compatibility. NVIDIA Streamline uses the multiplier range supported by the active algorithm and session. With standalone Intel XeSS-FG on DX11 Bridge or DX12, change the rate during play without changing input; Auto can also choose 5× or 6×. DX11 Bridge uses Nexus FG; DX12 also supports the four game inputs listed above. **This window** shows the last confirmed output; the game may briefly show only base frames or resume the earlier rate if the new rate is refused. Restart to change engines.

For independent XeSS-FG, start with V-Sync enabled and a cap 3–4 FPS below the refresh rate (116–117 FPS at 120 Hz).

For VFG with Nexus output, turn off in-game V-Sync. Use **FG output FPS limit** to cap base and generated frames together, or 0 to add no Nexus cap.

In the runtime monitor, the FG cell shows the XeSS-FG multiplier and its latest confirmed pacing owner. For VFG, it shows the mode once the current output has accepted a generated frame in that mode. **Pending confirmation** appears while a new mode is awaiting its first attributable submission.

**DX11 copy ordering (experimental)** is a separate switch, off by default. It changes when generated frames are copied for display. It applies with experimental pacing on DX11 Bridge at independent XeSS-FG 2×, with VSync and the legacy XeLL limit off. It can remove a long copy wait; pacing and camera response vary by game. Restart after changing it.

**XeSS-FG display queue priority** applies to independent XeSS-FG 2× with asynchronous presentation. **Normal priority** is the default. The choice is saved per game and applies after restart. If High is unavailable, Nexus tries Normal. Without a separate display queue, it uses the original XeSS-FG queue. High improved interval consistency in *The Bridge Curse: Road to Salvation* (DX11) and worsened it in *Stray* in testing.

The Intel engine needs compatible camera and motion inputs for the current game frame. When depth alone is missing, it uses a fixed depth plane. The game continues to show its base frames if another required input is unavailable. Opening the ReShade menu or the runtime monitor is supported only when the window can also supply the separate host interface layer. Game compatibility and HDR interface output are still being validated.

**AMD FSR frame pacing** tunes the timing of Nexus’s own FSR output. Vulkan provides **Pacing safety margin** (default **0.1 ms**, range 0–1) and **Pacing variance factor** (default **0.1**, range 0–1). DX11 and DX12 also offer **Allow hybrid sleep** (off), **Hybrid spin** (2 timer units, range 0–10, used with hybrid sleep) and **Use fence event waits** (off). While FSR is running, changes wait until it stops. Turn it off and on, or restart the game if required for the window, then check **Applied to this window**.

The runtime monitor labels FPS by source. **Submitted FPS** counts base and generated frames accepted on the current presentation chain, or uses the current Intel report for external XeFG. A dash means no valid sample yet; zero means a valid interval contained no new submissions. **Game FPS** measures the game's Present cadence. The monitor measures **Displayed output FPS** from attributable PresentMon display events. See [the monitor](#en-diagnostics) for the distinction between the three rates.

With independent XeSS-FG, **Frame generation** shows **Displayed frame intervals** when Windows provides enough feedback while the panel is open. P50 and P95 use adjacent display timestamps from base and generated frames.

If controls feel slow at a high multiplier, try a lower multiplier at the same FPS limit. This gives the game more opportunities to sample input if the GPU can render the extra base frames.

<a id="en-nvidia-vfg"></a>
##### NVIDIA VFG

The standalone NVIDIA VFG engine uses two consecutive color frames to generate intermediate frames in the original game window. It needs no separate optical flow input. On Windows x64, compatible DirectX 12 and DX11 Bridge windows use the same NVIDIA Ada or Blackwell GPU for rendering and presentation. Supported single-sample formats are 8-bit RGBA8 or BGRA8 for SDR, 10-bit RGB10A2 for SDR or HDR10, and FP16 scRGB for HDR.

1. [Install the main ZIP](#en-install) and keep `nvidia-vfg/nvvfx/libs` inside the matching companion folder beside the add-on. The runtime and model are included. VFG needs no separate SDK or manual path.
2. In **Frame generation**, select **NVIDIA VFG**, then select **Nexus pacing** under **Output method**. Enable frame generation and restart.
3. Choose **FG multiplier** (`NRIndependentVFGMultiplier`, default **2×**) and **NVIDIA VFG model** (`NRIndependentVFGModel`), with **Low (0)**, **Medium (1, default)** or **High (2)**. Choose **VFG inference backend** (`NRIndependentVFGInferenceBackend`): **Original CUDA (0, default)** or **Optimized DirectML (1)**. The latter is an available optional backend; selecting it does not change the model or pacing method. **Low** continues to use Original CUDA. For optimized Medium or High, **Optical flow short side (px)** (`NRIndependentVFGFlowShortSide`) controls internal motion estimation, not output resolution. Auto (0) uses 540; Medium offers 540/720/864/1080, High offers 384/416/448/480/540. Check **This window** for the active settings.

**Dynamic multiplier.** Select **Dynamic** in the VFG or XeSS-FG multiplier row. Each backend remembers its own maximum and fixed choice; neither automatically chooses below **2×**. Leave **Target output FPS** at **Auto** or enter a value. The target guides multiplier selection unless you turn on **Use target as Nexus cap**, which defaults to off for each backend. Auto links only to a verified output reference. If a driver limit is already configured or confirmed in use, Nexus does not add a linked limit. The original independent limit is saved and returns when you turn off linkage or select a fixed multiplier. Leave linkage off when limiting FPS in the driver or RTSS. **This window** shows the confirmed multiplier or reports when only game frames are being delivered. XeSS-FG uses its existing 2× route at 2× and the chosen high-multiplier pacing at higher settings. Select a fixed multiplier to exit.

**Nexus output** presents in the original game window and keeps its own limiter. Check the detailed monitor’s FG row for the confirmed pacing provider. A driver FPS limit is independent of frame pacing.

VFG interpolates HDR frames in 10-bit PQ. For scRGB, Nexus converts the inputs to PQ and converts the generated frames back to FP16 scRGB for presentation. The game's base frames retain their original HDR signal and continue to display if VFG components are missing or a frame cannot be generated. HDR10 interpolation has been observed in games on both DirectX 12 and DX11 Bridge. scRGB has been verified in a DirectX 12 test window.

At 4K with multiple NR passes, VFG can display more frames while reducing the game's base frame rate and making base frames reach the screen later. If motion looks uneven or controls feel slower, try a lower multiplier and compare it with independent frame generation off in the same scene.

**Advanced SDK override.** To use a separate SDK installation, set an absolute path to the SDK root or the directory containing `nvvfx`. Nexus checks the `NR_NEXUS_VFG_SDK_DIR` launch environment variable first, then `NRIndependentVFGSdkDirectory` under `[RenoDX.DLSS5]` in the game's `ReShade.ini`. With neither override set, it uses the bundled runtime.

<a id="en-rtx20-30"></a>
##### RTX 20/30/40 Streamline MFG (experimental)

v2.1.0 expands experimental Streamline multi-frame generation compatibility to earlier RTX cards. See the [GPU and feature matrix](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#english).

| GPU | Algorithms | Fixed multiplier | Native Dynamic |
| --- | --- | --- | --- |
| RTX 40 | DLSS-G, XeSS-FG, NVIDIA VFG | Expanded, based on actual session support | Pending GPU validation |
| RTX 30 / 20 | DLSS-G, XeSS-FG | 2×–6× target | Pending GPU validation |

**If MFG is not working on RTX 20–40 or the selected multiplier has no effect:** first update to the latest stable [NVIDIA driver](https://www.nvidia.com/Download/index.aspx). For native game DLSS-G input, use the **DLSS / Streamline** page in [RHI](https://github.com/RankFTW/RHI/releases/latest) to update the game-owned Frame Generation (`nvngx_dlssg.dll`) and Streamline when RHI identifies the game files. Check the detected file paths; leave files under `NR-Nexus/` unchanged. Update Nexus itself to refresh its bundled runtime. If an update causes compatibility issues, restore the original game versions in RHI. See the [RHI guide](https://github.com/RankFTW/RHI/blob/main/docs/DETAILED_GUIDE.md#dlss--streamline).

On RTX 20/30, NVIDIA VFG remains unavailable. Offline checks passed, but these experimental paths need community real-machine validation. If you test them, record actual displayed FPS, base FPS, multiplier, game/API, runtime and driver; [send a compatibility result](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility#submit-your-compatibility-results).

<a id="en-multipass"></a>
#### Multi-Pass: combine up to four passes

![Historical v2.3.0 Multi-Pass page](images/ui/multipass.webp)

The **1–4** pass count includes Pass 1; each result feeds the next:

Input → Pass 1 model + result edits → Pass 2 model + result edits → … → Output

Click a node to edit it. Pass 1 defines the base settings. Passes 2–4 can inherit the main model, while look and result settings independently inherit Pass 1, rather than the previous pass. Working resolution can inherit the base resolution; only Stage's **Same as previous** follows the previous pass. Use the same model with different looks, or different models with shared result edits. More passes add GPU work and accumulate colour/halo changes; start with two.

The Neural Rendering page’s execution-chain editor separates the **Execution chain** overview from a prominent **Editing Pass N** heading, with **Run settings**, **Appearance & inheritance** and result groups. Nodes show the configured stage, resolved model and working-resolution scale. Actual working dimensions appear beside each pass's controls, or show Pending confirmation when current data is unavailable. **Expand all / Collapse all** affects advanced groups on the page or current pass; common settings stay visible, and each pass retains its own disclosure choices. Expand **Temporal stability** to adjust how NR smooths its changes, even while result adjustment is off.

<a id="en-two-pass-example"></a>
##### Example: Natural base plus Cinematic second pass

1. Save your current setup. Enable compatible game DLSS SR/DLAA, set Quality to **After SR** at **100%**, then use **two passes**. Set Pass 2 to **Same as previous** stage and inherit base resolution.
2. Select **Pass 1**, model **A**, **Natural**. Enable its **Adjust NR's look** and tune Highlights.
3. Select **Pass 2**, model **B**; disable **Same as pass 1** look and **inherit Pass 1 result settings**.
4. Choose **Cinematic**, enable this pass's **Adjust NR's look**, then tune detail or halo suppression. Both passes now have their own generated style and output edits.
5. Enable only the inheritance you want. For example, share the look while retaining Pass 2 result edits; **Inherit main model** controls the model separately.
6. Let the image settle. Compare F6 off/on and one/two passes, inspecting faces, foliage, bright edges and movement, then save a custom profile.

A/B requires 310.9.16.0; other compatible runtimes can use two passes of one model. Disabling inheritance reveals that pass's **saved independent values**, without copying current Pass 1 edits. Re-enabling inheritance or reducing passes retains those values.

##### Per-pass location

In v3.0.0, **Before SR** and **After SR** correspond to **Render** and **Upscaled** in v2.3.0. For example, try **Before SR (A) → game DLSS SR/DLAA → After SR (B)** on supported DX11 Bridge or DX12 paths.

1. Enable compatible game DLSS SR/DLAA, set Quality's location to **Before SR** and use **two passes**.
2. Choose A for Pass 1, then **After SR** stage and model B for Pass 2. Set their looks and results as desired.
3. If other passes must change with your selection, review the full-chain preview before confirming. Cancel keeps the old chain; use the offered Undo after applying if needed.
4. Return to gameplay and confirm actual stages, sizes and status in Diagnostics before comparing with F6. This supported chain can work with native DLSS FG/MFG or XeFG, subject to current resources and routing.

Pass 1 uses **Neural Rendering → Execution chain → Hook point**. Passes 2–4 each offer **Same as previous**, **Before SR**, **After SR** or **Present**. You can repeat a stage or move forward. Each pass keeps the same [Scene data](#en-scene-feed) settings. Check the [supported combinations](#en-paths) before mixing stages. Disabled passes retain their settings. If re-enabling a pass creates a conflict, review and confirm the suggested stage changes.

<a id="en-resolution"></a>
##### Independent working resolution

Run a pass at a smaller size and reconstruct to output to trade detail against cost, keeping game DLSS resolution unchanged.

1. In **Quality** or **Pass 1**, set the base to 100/67/58/50%, or fine-tune with **33–100%**.
2. Select Pass 2–4 and choose **Fixed scale** and the desired scale under **Working resolution**; **Follow input** is also available. A Present pair also lets you click a matching scale button on Pass 2 to set fixed mode and scale together.
3. Compare **Pass 1 100% → Pass 2 67%** with both at 100%, holding models, looks and results constant.
4. Read actual size and diagnostic GPU cost; inspect edges, detail and motion.

Inherit base uses Quality/Pass 1, **not the previous pass's scale**. Follow input uses available guides, falling back to saved scale without them. Upsampling is shared. For two Present + FG passes at 67%, set the base scale to 67% and Pass 2 to inherit the base. If an older setup has Pass 2 fixed at 100%, after choosing the base scale or two passes, click **Let other passes inherit base resolution** in the confirmation dialog to apply the changes together. Cancel leaves settings unchanged; Undo/Redo reverses or reapplies the whole action. Alternatively, first set Pass 2 to inherit the base and then change the base scale; the saved independent scale is retained.

DX11/DX12 support separate sizes across Render/Upscaled and two different-sized passes within Render or Upscaled. Ordinary Present pairs with matching actual sizes (for example, both fixed at 50%) can be used with FG; different sizes require an explicit confirmed FG Off declaration, and unknown or enabled FG is rejected. On DX11/DX12, three or more in one stage require equal actual sizes. Pre-FG pairs with different sizes are **not supported yet**. Vulkan supports up to four passes in order: Before SR on native DLSS input, After SR on its output, and Present on the final frame. Stages can be skipped or repeated. For a mixed chain ending at Present, the earlier passes and either direct color delivery or a unique native SR association for that same base frame must be confirmed; see [compatibility and validation](#en-paths).

<a id="en-presets"></a>
#### Profiles: save, switch and share

Quality provides six per-game **Profile Slots**: three official and three custom, plus a shared **profile library**. Slots are saved per game for quick switching. The library is shared across games on this PC: save one or several carefully tuned configurations, then import and apply with one click in another game. It also supports backups and sharing.

| Goal | Action |
| --- | --- |
| Use a profile | Left-click a populated Slot to apply the settings it contains. |
| Save current settings | Left-click an empty custom Slot and save current settings; later edits to that selected profile autosave. Watch save status. |
| Use official starting points | Choose Lite/Balanced/Max or copy an official profile while creating a custom Slot. |
| Name or replace custom content | Right-click to rename, copy an official template, import or clear; also available in Manage profiles. |
| Restore official settings | Right-click and confirm Restore official defaults; each official Slot stores separate personal changes. |
| Undo | Use the offered Undo profile operation; imports have separate Undo last import. |
| Manage more files | Open Manage profiles, search/select a file, then view, rename, copy or delete. |

See the [official profile comparison](#en-game-preset) for pass placement, working scales and FG choices. Switch back to an edited Slot to recall your changes. Restore the official defaults only when you want to replace those changes.

**Save/export:** Select Save profile and enter a name; the default scope is Quality + Multi-Pass. Save profile to library writes locally; Copy share text copies it. For another file, expand Export file, choose a path and select Export profile file. Replacement requires confirmation. Direct Slot export uses its saved content, including official-Slot personal changes.

**Import/apply:** In another game, select a saved library configuration, click Preview selected preset, review the differences and click Confirm and apply preset. For external profiles, use Import profile to choose JSON or paste share text. Alternatively store in a custom Slot and select it later. Confirm replacements and full-backup scope.

![Save profile](images/ui/presets.webp)

*Offscreen production UI examples of profile saving and the runtime monitor. Enter a name to save, export or copy share text; monitor values are synthetic.*

Slot edits autosave; independent library files need explicit saving. Drag/resize the window; X or Esc while focused and not editing closes it. Session drafts remain; closing does not save or apply an import.

For garbled Chinese, use the **keyboard button** by the field title or right-click **Assisted input…**. Apply in the Windows editor, then save normally. The keyboard graphic in area instructions is illustrative. See [advanced reference](#en-profile-details) and [troubleshooting](#en-status) for file scope, save errors and missing glyphs.

<a id="en-diagnostics"></a>
#### Diagnostics and runtime monitor

**Pending confirmation** means Nexus found no matching NR frame for the selected output and settings in the last two seconds. Earlier frames may have used NR. This status does not indicate whether DLSS is running. If no upscaler is running and the NR position is **After SR** (Upscaled in v2.3.0), open **Neural Rendering** and select **Present** instead. If NR is already set to **Present** and remains unconfirmed during gameplay, open **Diagnostics** and compare the support report with `ReShade.log`.

Read NR status, reasons, dimensions, GPU cost and reporting here. The top of **Diagnostics** offers **Report an issue** and the independent **You can make Nexus smarter, too!** invitation. For an issue, enter what happened and the steps to reproduce it, choose the recommended full diagnostics or text-only feedback, and review the selected sanitized files. The full report collects the current game's relevant ReShade logs and INI, effective Nexus configuration, and any applicable Carrier/source or crash logs. Screenshots are off by default and can be reviewed before selecting. Prepare the local ZIP and confirm the selected public details once; choose GitHub or Discord, then drag the file from the opened Explorer location into the platform and submit it yourself. Nexus does not upload your report. GitHub supports ZIPs up to 25 MB; Discord attachments depend on account/server limits (often 10–20 MB). Keep the full local ZIP if a platform limit is reached. If the game will not reach the menu, open the [GitHub issue form](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/new/choose) or the [official Discord section](https://discord.com/channels/1408098019194310818/1571133175827271833), describe the problem, and attach the relevant local ReShade.log and ReShade.ini after reviewing private information.

##### Persistent performance HUD

- The default monitor key is **F10** on a fresh install or after resetting to defaults; rebind under **General → Hotkeys & screenshots**. The monitor title shows the actual binding. It starts hidden on first use, then remembers this game's latest visibility choice across launches. **General → Runtime monitor** controls whether it remains visible after closing the main menu.
- **F8** cycles monitor views; it can also be rebound or unbound. The cycle is Compact, Details, Compact + Trends, Details + Trends, and Minimal. Conflicts are reported without suppressing game or Steam input.
- The gameplay monitor is passive. Open **General → Runtime monitor → Edit monitor layout** to move, resize, choose metrics, save or restore named layouts; close the editor to return input to gameplay.
- **Compact/Details** show NR state, GPU cost, FPS and FG status; Details adds pass costs and issues. **Minimal** shows running status and the three metric groups, without the execution chain; it is the default for fresh installs and monitor/default resets. Existing mode preferences are retained. Use F8 or the Minimal button to change modes; Trends remains an independent option. Changing the view or trends fits content once. Manual resizing retains your size preference; **Fit to content** recalculates it on demand. The pass chain shows stage, configured model and actual size. Each view can show optional **Trends** for the last **10/30/60 seconds**; select FPS, frame interval (ms), NR GPU or individual pass GPU curves. Independently toggle 1% LOW on the FPS chart and PCL on the frame-interval chart.
- Changing hook point, pass count, model or working ratio starts a new trend segment while retaining earlier valid history. Gaps remain empty and old GPU samples are never presented as current for the new configuration.
- Hover over FPS to check the source and, with Bridge, the game and display PIDs. **OS FPS** includes frames with only an operating system timestamp. **Hardware-timed FPS** uses frames with hardware display timestamps and excludes repeats. A difference between these rates can be significant with tearing. When display timing is unavailable, the monitor identifies game or submitted frames. GPU curves use completed samples in **50 ms** buckets that preserve peaks and leave missing data empty.
- **Compact metrics.** Detailed monitor views retain additional base-FPS, NR GPU time, algorithm and pacing information. The v3.0.0 Overview shows FPS, effective FG multiplier and PCL; Minimal shows six default metrics, with 19 choices for DIY layouts. Game-native **DLSS-G** or **FSR 3.0** is identified separately from Nexus frame generation, even when Nexus frame generation is off. FSR 3.1 and native XeSS-FG identification await real-game validation. If displayed base and generated frames cannot be distinguished, the multiplier and base FPS stay blank. DFT means the 95th-percentile displayed frame time: 95% of displayed intervals are at or below it, not an instantaneous or average value. Hover over FG for requested, submitted or window-average multipliers when no output group has been confirmed. Conflicting driver-submission and SDK-presented counts remain separately identified there. Hover over FPS for its source; submitted FPS is distinct from measured display FPS. Missing measurements show a dash. 1% low requires at least 100 measured intervals. PCL combines average input sampling delay and simulation-to-OS-display time across attributable frames, including generated ones; NR measures GPU work only.
- NR Nexus includes the [open-source monitor collector](https://github.com/williamstosh/DLSS5-NR-Nexus/tree/v2.1.0/tools/presentmon), `NR-Nexus/monitor/nexus-presentmon.exe`. It runs only when the monitor requests it; no separate installation or service is needed. If it is missing, quarantined, or denied ETW access, FPS falls back to game/submitted FPS; 1% low, base FPS, PCL and displayed frame time show `—`. NR GPU time, rendering, DLSS super resolution and frame generation remain functional. Check **Diagnostics** for any PresentMon error code (5 means access denied). Keep the complete NR-Nexus directory when updating. If a file is missing, reinstall through RHI or [official Releases](https://github.com/williamstosh/DLSS5-NR-Nexus/releases) and check your security software's quarantine. Do not disable protection.
- **Optional file verification:** Normal installations through RHI or official GitHub Releases require no additional checks or tools. If your security software flags the collector, or you want to verify a copy obtained elsewhere, use [NanaZip from Microsoft Store](https://www.microsoft.com/store/apps/9N8G7TSCL18R) or [7-Zip from its official site](https://www.7-zip.org/). Right-click the EXE and choose SHA-256 in the checksum/CRC SHA menu (Windows 11 may require Show more options). Compare the result with the matching version's official release manifest. For [v2.1.0](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v2.1.0), the [manifest](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/download/v2.1.0/RHI-Nexus-v2.1.0-manifest.json) gives SHA-256 `083ddc5252cecfe8991a221cd44641fc4918b355ea1b868145b04e5a8ddb314e`. Matching means this EXE is identical to the official release, not that every file in a third-party package is trusted. [VirusTotal report](https://www.virustotal.com/gui/file/083ddc5252cecfe8991a221cd44641fc4918b355ea1b868145b04e5a8ddb314e): 1/70 vendors flagged it on 2026-12-25 (SecureAge; Microsoft Defender did not detect it). If your security software flags the verified file, report its detection to the project.
- Under **General → Runtime monitor**, set **background opacity from 0–100%**. New Minimal monitors and monitor/default resets start at 0% (transparent); existing saved opacity is retained, and changing views keeps the current opacity. Only backgrounds fade; text and graphs stay clear. The text uses crisp, unshadowed glyphs. Increase the background opacity if the game makes the readings hard to see. The monitor settings share nine anchors, custom placement, Fit to content and reset in General; General also offers horizontal/vertical offsets in UI pixels. Dragging switches back to a custom position.

Across stages, NR GPU shows a **reference sum** only when every stage group has recent valid samples with matching configuration, device, source, display conditions and queue. Each stage group's total span is counted once, including its shared work. This describes recent cost rather than same-frame end-to-end latency. Otherwise, read individual pass data; missing measurements and passes that did not run are shown separately.

F6 confirms the switch immediately; status then updates to checking, running, submitted to FG or a specific reason. Let gameplay run briefly for waiting/no-data states, then inspect the reason if persistent. With an unknown FG multiplier, read FG activity and NR route separately.

<a id="en-gpu-ab"></a>
##### GPU A/B: compare one pass's resolution cost

1. Keep scene, camera, models, passes, FG and game settings constant; let the picture settle.
2. Select **Capture baseline** in Diagnostics' **Manual GPU comparison** section and wait.
3. Change only one pass's size, such as Pass 2 100% → 67%, then let it settle.
4. Select **Capture comparison**, holding scene and settings constant.
5. Inspect that pass's and stage's cost change alongside picture quality. **Clear comparison** starts again.

**Negative B−A costs less GPU time; positive costs more.** Percentages are relative to baseline. Large variation or small differences yield no clear recommendation. Check detail, motion and overall FPS in gameplay. The tool displays comparisons without changing sizes, saving profiles or uploading.

Each collection has a short settling period and **10-second** limit. Check NR activity after a timeout. Raw timing details are in [advanced GPU diagnostics](#en-gpu-details).

##### Reports and privacy

Select **Report an issue**, type and reproduction steps. Continue with text alone or generate diagnostics, preview files and save a local ZIP. Screenshots are excluded by default. Text preview shows **64 KiB**; open the staged file for full review. Exports are redacted; check personal information and image content before sharing.

Generate and review the redacted local ZIP, then open GitHub or Discord and attach it yourself. Nexus does not upload issue-report files. The independent anonymous compatibility contribution is an explicit opt-in action.

<a id="en-advanced"></a>
#### Advanced: interface, keys and capture

Choose **15 languages** and eight themes—**Cyber Neon, Nexus Dark, Fluent Light, Midnight OLED, Neon Violet, Tactical Amber, Aurora Glass and Obsidian**—as well as keys and capture settings here. Themes affect the add-on interface only.

Settings are grouped into **Hotkeys & screenshots, Runtime monitor, Interface & notifications, Game fixes & compatibility, and Development & maintenance**. Monitor visibility and placement are under Runtime monitor; notification placement and preview are under Interface & notifications.

![Theme examples](images/ui/themes.webp)

*The image shows the base theme examples; use the in-app theme selector for the current theme list.*

The screenshot shortcut (default **F3**) captures NR off/on, normally under **DLSS5 Screenshots** in ReShade's base directory. Mixed-stage chains do not yet support same-frame final-image comparisons; use F6 or model buffers. See [capture reference](#en-capture).

With explicitly identified NR OFF/ON screenshots, the separate [in-game comparison tool](GAME_COMPARISONS.md#english) creates a labeled static image and a local interactive preview. It does not change the game or capture feature.

Keep compatibility defaults for normal picture tuning. For specific HDR, depth, motion or Present issues, read [advanced compatibility](#en-compatibility).

<a id="en-parameters"></a>
### Parameter reference

The tables list individual setting defaults. They match the official Balanced profile. Other profiles and explicitly saved settings take precedence. Model styling changes generation and resets history; result edits shape generated changes in real time.

#### NR strength and models

| Control | Default / options | What it does and when to use it |
| --- | --- | --- |
| Neural Rendering | On; Off / On | Turns NR on or off. Default toggle key: **F6**. Use this for an NR-off comparison; setting a strength to zero is a different operation. |
| Model strength | **1.00**, range **0–2** | Sent to the model before result adjustment. Changes reset NR history. For values above 1, compare the picture; response varies by model/runtime. |

| Choice | Resolution of the request |
| --- | --- |
| **Auto** | On the exactly identified **DLSS NR 310.9.16.0** runtime, resolves to **B**. Other runtimes retain their compatible automatic/runtime default; Auto does not always mean A. |
| **A — Legacy** | Requests preset 1. Its detail, structure and colour may differ from B. |
| **B — Small FP8** (default) | Requests preset 2, enabled only for the identified 310.9.16.0 runtime. Compare its appearance and measured GPU cost with A; neither model is best for all scenes. |

Selection is unavailable before runtime identification. Incompatible saved B falls back to A while retaining the choice. Legacy preset 3 is a Custom compatibility entry and resolves to A on the dual-model runtime.

<a id="en-region-mask"></a>
#### Region mask

Region mask lets you tune NR intensity, tone and structure separately, or gradually reduce NR in the distance to keep the original picture there. It is separate from Character mask, which identifies people. Find it at **Neural Rendering → Model styling → Region mask**. Every pass in the Execution chain has the same controls, after model appearance and before result adjustment. The switch applies to all passes; Pass 1 uses the same first-pass settings, while later passes can inherit or use independent values. Changes apply live without restarting the game; NR keeps running when the mask is off. A compatible NR runtime and processing path are required.

Current builds ignore the old diagnostic setting `NRControlMaskUseCoreContext=1` and fix existing processing history blocking NR when switching back to Upscaled or using stages per pass. There is no need to delete the key; update the addon and restart the game.

**Motion attenuation** is grouped alongside the depth controls inside Region mask settings, with no additional submenu. Enabling it reveals Motion fade start / end; turning it off hides those controls and preserves their values. It uses less NR in faster moving areas, including movement caused by turning the camera. It is off by default, with start / end at **16 / 160 pixels per frame**, measured at the pass's working reference size. Below the start, R is kept; at the end, R reaches 0. Raise the start to keep NR during small movements, or raise the end for a gentler transition. Adaptive sizing keeps each pass's manual upper limit as the motion reference. Adjust to the picture after changing manual working resolution or frame rate.

Motion and depth fades can run together; overlapping areas use the stronger fade. G, B, Character mask and Blend mode keep their own settings. Each pass can inherit Pass 1 or set its own motion switch and range. Turning motion attenuation off restores that pass's other region settings. If motion or depth input is unavailable, only that automatic rule is skipped. Selection follows motion vectors and includes both camera and object movement.

| Control | Default / options | What it does |
| --- | --- | --- |
| Mask mode | **Uniform control** | Uses the RGB settings across the picture. Full-frame mask fixes all three channels at 1. Depth fade gradually reduces red in the distance; G and B remain independently adjustable. |
| Blend mode | **Replace** / Average / Minimum / Maximum | Replace (0) uses the control mask instead of the automatic Character mask. Modes 1 / 2 / 3 combine the blue structure value with the Character mask by average / minimum / maximum. With Character mask off, these three modes usually look the same. Red intensity and green tone remain separate. |
| R / G / B | **1 / 1 / 1**, each **0–1** | R is red: how much of the NR result is used. G is green: scales the local tone input. B is blue: scales the structure input. G at 0 can retain style colour grading; B also depends on Character mask and blend mode. |
| Fade start / Fade end | Exact depth **0.999900 / 0.999950** | Keeps the selected NR intensity before the start, fades smoothly between start and end, and keeps the original picture beyond the end. A fixed 0–100 range scale makes depths close to 1 easier to adjust; this is not a distance percentage or metres. |

Start with **Far scenery**. If nearby ground loses NR, move Fade start right. Move Fade end right to widen the soft transition. Editing one endpoint never moves the other, and start remains below end. Click Far scenery again to restore only the depth range while keeping RGB and blend choices. **Sky / far plane** uses `0.999990 / 1.000000` to fade only near the game's far depth limit; this selects depth rather than detecting semantic sky.

Expand **Exact depth values** to see six decimal places, and **Ctrl-click a number** to enter normalized game depth. Near / Far depth edit the same two endpoints as Fade start / Fade end. All four changed rows have a reset button on the right that restores that endpoint. If the other endpoint prevents an individual reset, use Far scenery to restore the pair.

Without usable game depth, the depth fade leaves NR strength unchanged.

New defaults initialize missing values and migrate the exact old `0.7 / 0.9` defaults. Startup, profile selection and imports use the same migration rule; other valid custom ranges are preserved. If a saved custom range fades NR too early, select Far scenery explicitly. Games have different depth distributions, so adjust the starting point to the picture. Rectangle test patterns have been removed from the player menu.

#### Model styling

| Control | Default / range or choices | Meaning and dependency |
| --- | --- | --- |
| Style | **Default** / Natural / Cinematic | Default leaves the style choice to the runtime. Natural and Cinematic explicitly request those looks. Names are not quality rankings. |
| Local tone | **1**, **0–2** | How strongly the model changes local brightness and contrast. |
| Model structure | **1**, **0–2** | Structure synthesized by the model. With Character mask and Independent skin both on, the value actually sent is capped at **1**, while the stored value remains unchanged. |
| Character / skin | **stock**, displayed as **1** with Independent skin; editable **0–1** | Only effective with Character mask on. Zero requests the least skin reworking; it is not a neutral midpoint. |
| Character mask | **Off** | Asks the runtime to identify people so skin steering can apply. It can also affect other parts of the image. |
| Independent skin | **On**, global | With Character mask, sends stock skin as 1 and caps sent structure at 1 in all passes. With it off, stock skin follows Structure. Even with it on, reducing Structure can still affect faces through the model itself. |
| UI correction | **Off** | Runtime model UI correction. Try it when HUD elements are affected. Present's Keep the HUD is a separate, default-on setting. |

<a id="en-present"></a>
#### Location and Present

| Choice | Input / applicability |
| --- | --- |
| **Before SR** (Render in v2.3.0) | NR processes the game image at render resolution before DLSS upscaling. This can reduce cost. With Ray Reconstruction, NR stays on the compatible After SR path because the input before reconstruction is still noisy. |
| **After SR** (Upscaled in v2.3.0) | NR processes the game's DLSS output, before later game processing and HUD. Requires usable intercepted DLSS resources. |
| **Present** (default) | Processes the game frame after game post-processing and HUD. Check the active route in Diagnostics. |

**ReShade effect order.** On compatible direct outputs, ordinary Present NR runs before the first ReShade effect by default. Independent frame generation keeps the same order.

1. Enable NR and select **Present** in the add-on. For the default order, leave **NR Nexus (Drag to Set NR Position)** unchecked in ReShade's **Home** effects list. The default also works without `NR Nexus.fx`.
2. To choose a position, [install the marker](#en-install), reload effects, drag the marker to the desired position on **Home**, then check it. Effects above it feed NR. Effects below it receive the result of the entire Present group. Unchecking the marker restores the default order and leaves NR enabled.
3. Keep effects that share data together. For example, try **iMMERSE Launchpad → MXAO → the NR marker → HDR adjustments → Lilium's HDR analysis**. Leave Launchpad above effects that use its normals or motion. Nexus keeps its own depth and motion sources.

The marker only moves NR in the ordinary ReShade list. Game shaders and other add-ons such as RenoDX and Luma keep their own callbacks. If another add-on runs the whole list early and then replaces the image, an analyzer in that list will miss the final edit. For HDR tuning, put Lilium after the ReShade color effects you want to measure. Effects outside that list require a capture taken further downstream.

Native Pre-FG, a separately scaled VSR output and Vulkan VSR use their own processing stages. Same-size DX11/DX12 VSR can move with NR when the companion can write the result back to the game buffer.

Compatible Pre-FG enhances game frames before FG. When it succeeds, it takes precedence over the ordinary Present frame policy.

The add-on reports locations available through the actual input path. Standalone Streamline fallback runs after DLSS; Render requires a native pre-SR entry. Ray Reconstruction retains compatible Upscaled processing.

| Control | Default / options or range | Use |
| --- | --- | --- |
| Enable frame generation | **On** in v3.0.0 official profiles, **Off** in v2.3.0 | Nexus can insert frames between game frames in a compatible window, even with NR off. Turn it on and restart the game. An existing FG provider stays in control. Interpolation can add input lag. |
| [Scene Feed](#en-scene-feed) (v3.0.0) | **On** / Off | Finds game resources for motion reconstruction and replacement of compatible TAA or embedded FSR 2 passes. Direct inputs and optical flow remain available when off. |
| [Render resolution](#en-unified-sr) (v3.0.0) | **Follows the game** / **Auto** / quality mode / custom ratio | Available on controllable paths. Check both axes of the actual ratio in gameplay. |
| [FG input](#en-frame-generation) | **Auto** in v3.0.0 / **Nexus FG** in v2.3.0 | Advanced overrides include Nexus FG and supported game protocols (DLSS-G, FSR FG, FSR 3.0 FG and XeSS-FG). Restart after changing the input. |
| FG algorithm / Output method | NVIDIA VFG, XeSS-FG, DLSS-G, Frayxel-FG or AMD FSR FG | Choose an algorithm. If needed, change the output method directly below it, then restart to apply. Older releases use separate engine and model menus. |
| XeSS-FG: Tensor Core acceleration | **On** on compatible hardware | Shown below the output settings. Accelerates supported operations on compatible NVIDIA RTX hardware with the matching runtime. Existing settings switch on once when upgraded; you can turn it off and keep it off. Restart to apply. |
| Motion estimator | **NVIDIA Optical Flow** / AMD FidelityFX | Select the estimator if game motion is unavailable. AMD works across compatible GPUs. Settings are kept for both estimators. **Motion vectors** shows the confirmed source separately for NR and independent FG. |
| NVOF analysis size | **Compatible (960 pixels)** / Half source / Original source / Custom source scale / Fixed width | Nexus may scale both axes to fit device limits. Actual grid and size appear in Motion settings. Preset (**Quality** / Balanced / Performance), supported output grids (**4 × 4** by default), and temporal hints (**on**) are separate. |
| AMD analysis detail | Standard / **Fine** | Selects the grid when analysis size is **Use preset**: 960 × 544 Standard or 1280 × 720 Fine for full 4K. Larger grids can cost more GPU time and do not improve every scene. Diagnostics shows the actual grid. |
| AMD analysis size / width | Use preset / Half source / **Original source** / Custom source scale / Fixed width | Use preset follows the selected Standard or Fine grid. Half and Original analyze the active source area at half or original dimensions, aligned to 8 pixels. The custom percentage slider previews locally and applies once released or confirmed; each axis is at least 64 pixels. Fixed width accepts 64–16384 pixels, or 0 for the selected preset; the source is never deliberately enlarged. These are Nexus sampling policies, not AMD SDK quality modes. A failed custom allocation falls back to the compatible Standard grid. After AMD motion delivery, Motion settings shows the actual grid and Diagnostics also shows the source crop. Changing size rebuilds only the estimator when safe; output and NR resolution stay unchanged. |
| AMD flow refinement | **Standard refinement** / High quality | With **AMD FidelityFX** selected, choose **High quality** to search for more motion matches at the same analysis size. It may take more GPU time. Frames use **Standard refinement** at the same size while high-quality shaders are being prepared or when the enhanced search cannot start. Once the search starts, the frame keeps verified refinements in eligible areas and the base result everywhere else. An old Full backup with motion settings but no refinement uses **Standard refinement**. In v3.0.0, a profile can restore its saved refinement setting. The status shows whether high quality is active, preparing, or using standard refinement. Hover over the status to see the reason for a fallback in refinement or analysis size. **Motion vectors** reports what NR, independent FG and DLAA use when confirmed, and what was submitted to external FFX. Local work counts are available in **Diagnostics**. |
| Keep the HUD | **On** | Uses model UI correction for the presented frame. If HUD elements still change, compare Upscaled instead. |
| Frame encoding | **Auto** / SDR / HDR10 / scRGB | Auto uses swapchain colour-space evidence. Override only for incorrect declarations. |
| HDR paper white | **0**, **0–1000 nits** | Zero follows a loaded, tone-mapping RenoDX HDR mod's game brightness, otherwise Windows SDR content brightness. A positive value overrides it. |
| FG frame processing policy | **Game frames** in v3.0.0 official profiles / Every frame | Game frames skips recognized repeats. Every frame processes each frame reaching ordinary Present. See [frame generation](#en-estimated-guides-and-fg). |
| Frame generation detection | **Auto** / Stable timing / Legacy timing | Auto uses the declared multiplier when available, otherwise stable cadence. Stable timing ignores declarations. Legacy timing is a compatibility fallback. |

In **v2.3.0**, turning off **Optical flow estimation** hides the estimator and **DLAA (Estimated Motion)** controls. v3.0.0 estimates motion on demand. See [how each engine uses game inputs](#en-frame-generation).

In v3.0.0, motion estimation runs when an enabled feature needs it. Turning off Scene Feed keeps matching game inputs and the existing estimators. Only compatible algorithms can use a fixed depth plane.

Motion settings list **NVIDIA Optical Flow** first. **NVOF** is the short label for its analysis size, source scale, input width, output grid, temporal hints and quality preset. Saved selections and device compatibility rules still apply.


Valid game depth takes priority. When depth is the only missing input, eligible frames use a fixed plane over the whole active area. Older saved depth-estimator settings have no effect.

The v3.0.0 official profiles request Game frames. Upgrades preserve the existing policy. When a usable Render/Upscaled or Pre-FG entry exists, NR can enhance the game frame before the normal downstream handoff. Scenes served only at final presentation retain every-present compatibility. Game frames and x2 are separate choices; selecting Game frames does not enable edit reuse. Old INIs without `NRPresentFrames` still load `0`, and explicit `0/1` keep their meanings. Partial shared presets without this key keep the current choice; an explicit `0` in a Full preset restores Every frame. Older versions use the same key and values on rollback.

#### Base resolution and upsampling

| Preset | Per-axis scale | Meaning |
| --- | --- | --- |
| **100%** | **100%** | Uses the full reference size. Does not enable DLAA or change the game's DLSS setting. |
| **67%** (Balanced) | **67%** | Reduced NR working size, including compatible Vulkan. |
| 58% | **58%** | Further reduced NR working size. |
| 50% | **50%** | Half width and height: roughly one quarter of the reference pixel count. Read GPU cost separately. |
| Follow input | Per-axis minimum of valid guides and reference size | Without valid guides, uses the saved scale. Selecting Follow input preserves that scale and does not change the game's DLSS mode. |

Scale applies to width and height; 50% is about one quarter of the pixels. Render uses the available render region, Upscaled the DLSS output region and Present the presented frame. Follow input disables the slider while retaining its value. Read current actual size in settings and history in Diagnostics.

<a id="en-vulkan-manual-resolution"></a>

**Vulkan manual working resolution.** Choose 33–100% for each of up to four NR passes. Balanced uses 67%, matching DirectX. For the 3840×2160 stage, a 75% pass processes at 2880×1620 and a 50% pass at 1920×1080, while the final output remains 4K.

| Stage | Resolution reference |
| --- | --- |
| Render (before SR) | Game's native DLSS input region |
| After SR | Upscaled output |
| Present | Final window output |

Stages can be combined in render order. Inherit uses Pass 1; new Follow input is unavailable on Vulkan. When DLSS Ray Reconstruction is enabled, Render runs after SR. Mixed-stage chains ending in Present require the earlier NR stages and game frame association to succeed; FG-owned inputs do not support these mixed chains. [Vulkan compatibility and tested combinations](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#graphics-api-compatibility).

**GPU cost in Baldur’s Gate 3:** same 3840×2160 HDR scene, one Present NR pass using Model B, median of five separate GPU timing samples at each setting. Vulkan Balanced now uses 67%.

| Working scale | Actual model size | Whole NR pass GPU time | Model GPU time | Whole pass reduction vs 100% |
| --- | --- | ---: | ---: | ---: |
| 100% | 3840×2160 | 4.654 ms | 4.285 ms | — |
| 75% | 2880×1620 | 2.854 ms | 2.514 ms | 38.7% |
| 67% | 2573×1447 | 2.543 ms | 2.217 ms | 45.4% |

These figures measure NR processing in this scene, not total game frame time or FPS. The in-game After SR timing did not return a new measurement in this run; the previous real-hardware native NGX relative-HDR test remains separate.

**Foveated NR** is available from v1.0.0 and off by default. Enable it to preserve more detail in a chosen area and reduce NR work toward the edges. The spatial controls are separate from working resolution.

- **Center position X / Y** moves the high-detail area. The default position is **56%** from the left and **43%** from the top.
- **Center area size** uses the default width and height at **100%**. Making it larger preserves detail over more of the image and increases NR GPU time.
- **Transition width** controls how gradually sampling density drops toward the edges. It defaults to **11%** of each image dimension.
- **Peripheral sampling density** adjusts the outside area separately. **100%** keeps the default density. Lower values trade edge detail for less NR GPU work.

The available ranges for position, size and transition width adjust to keep the layout inside the image. Changing one leaves the other values in place. **Restore default spatial layout** resets all layout values and leaves Foveated NR enabled.

Select Classic upsampling. It uses native motion and depth on eligible paths and can be combined with fixed or adaptive resolution on DX12 and the DX11 bridge. After SR on DX12 and the DX11 bridge is eligible for one SDR pass or two consecutive SDR passes at the same working resolution. Compatible HDR uses one pass with Display and Feed v1. DX12 covers relative linear FP16, scRGB and HDR10 (PQ); choose Display explicitly for scRGB or HDR10. Vulkan After SR uses one compatible SDR pass. Direct DX12 frame-generation inputs use one compatible SDR pass; external XeFG also supports a single HDR10 backbuffer with native guides, Display and Feed v1. Other configurations use the regular layout. The detailed monitor view shows the completed layout beside its actual model size.

Game testing verified Foveated NR at a fixed 67% scale in The Witcher 3 (DX12) and Stray (DX11 bridge) with one relative-linear FP16 After SR pass. The Witcher 3's native DLSS-G consumed the edited HDR10 scene at full output resolution after NR's After SR pass. A separate run verified a single HDR10 backbuffer feeding external XeFG at 4×. Same-resolution SDR two-pass passed offline software checks. The real AMD FSR SDK also received the full edited SDR base frames in a separate off-screen test. Vulkan SDR After SR passed an off-screen GPU test with the NVIDIA NR runtime. Human review of motion and HDR appearance is still pending.

<a id="en-adaptive-resolution"></a>

**Adaptive resolution**: Enable it in Core quality, then set **Target output FPS** and **Minimum relative scale**. Defaults are **60 FPS / 67%**, with ranges of **30–360 FPS / 33–100%**. The target includes generated frames. Each pass's manual resolution is its upper limit, and the minimum is relative to that limit. For example, a 2560×1440 upper limit at 67% gives approximately 1715×965, subject to existing stage limits. Drag the slider or enter an exact target, such as **116**, in the number box. While automatic sizing is on, working resolution and scale show read-only actual values; hover for the saved manual upper limit. Turning it off restores manual editing.

Current working ratio and size are in Neural Rendering → Execution chain. See [Runtime monitor](#en-diagnostics) for status metrics. Frame caps and other workloads can prevent reaching the adaptive-resolution target.

Adaptive sizing supports one processing stage on native DX12, including compatible same-size XeFG / native FG chains. Cross-stage chains, FG chains with different sizes retain manual resolution; Vulkan uses the saved manual scale where supported, without automatic sizing. Automatic sizing pauses without a reliable output-rate source and keeps a legal size. Dynamic FG also needs matching game-frame counts; while those are unavailable, it pauses quality trials and collects samples, and estimated output FPS can still be shown. Editing settings and GPU A/B comparisons pause it. Compare detail and transitions while moving the camera, and check the displayed FPS when using frame caps.

Eligible native DX11 Bridge post-SR outputs use the same adaptive switch. Third-party D3D12 SR outputs continue through the D3D12 path. Existing configurations with automatic sizing enabled start adjusting once a reliable output and ready levels are available. Turning it off restores the saved manual upper limit. Bridge Render and ordinary DX11 Present retain manual sizing. Experimental features work in ordinary builds without a diagnostic control channel.

**How adaptive resolution changes levels.** When reliable FPS for the current output stays below target, NR lowers its resolution by one available level at a time. After the new level delivers a complete result and warms up, fresh FPS samples guide the next decision. Reaching the target stops the descent. At exactly the target, NR holds its current level. If FPS stays below target at the minimum, NR holds that level and reports that FPS is below target.

NR tries one level higher only when output FPS stays far enough above target. It keeps the higher level if FPS consistently meets the target after warmup and returns to the previous lower level if FPS stays below target. Under the same conditions, retrying that step also requires the lower level's stable FPS to be clearly higher than before the failed raise. If the target, actual workload or output measurement changes, NR collects fresh stable samples before deciding whether to raise. Output FPS drives level changes. NR GPU timing is diagnostic. Dynamic image quality and smoothness during level changes still await manual in-game review.

FPS samples belong to the current output. The ordinary path reports an Application Present submission estimate, while FG paths prefer the matching SDK's output counts. Sampling waits if output ownership is unknown. Unrelated outputs or FG requests leave valid comparisons running when the measurement and its conditions stay the same. The last confirmed healthy level stays in use while a new level is being prepared or awaiting delivery. Changing a bound mask's blend mode retains compatible prepared levels and starts fresh sampling. Without reliable game-frame tags, native FG pauses fixed-multiplier estimates or dynamic trials. Measured SDK output FPS for the same output remains visible. Vulkan retains the automatic-size selection and reports that its current path does not support it.

**Level count and preparation**: Choose Default or 2–15 levels, including the manual upper limit. Default retains the original cache capacity: up to four levels for one color and one output, usually two for two colors; rotating outputs consume corresponding capacity. An explicit count prepares the complete collection for the required colors and outputs, subject to available video memory. The number of distinct sizes depends on the minimum scale and rounding: a 67% minimum allows up to eight levels, while 33% allows up to fifteen. A higher selection never duplicates identical sizes. More levels give smaller steps and increase initial preparation time and video-memory use.

Initial preparation proceeds in several steps; frames that NR cannot process yet keep the game's image. Enabling automatic sizing or changing the count or size range reuses compatible levels and prepares missing sizes before automatic adjustment begins. Individual preparation steps can still briefly stall. If capacity is insufficient, the selection is kept and adjustment pauses; reduce the count to prepare again. Target FPS, style, blend strength and existing mask thresholds retain compatible allocations. A temporary pause no longer discards admitted levels merely because they have been idle for five seconds. A genuinely replaced source or changed resource contract can still require preparation.

**Preparation mode**: Preparation mode offers Prepare all levels (the default) and On-demand (experimental). Preparing all levels uses more VRAM for smooth switching once ready. On-demand retains the levels needed for current output, the requested target and recovery, reducing simultaneous residency; preparing a cold level can still cause a pause. Both modes retain your selected level count and minimum scale. Changing preparation mode retries the budget check after a capacity pause. While a target is being prepared, a legal ready size remains in use.

**Resource strategy** is saved with quality settings, shared presets and profile slots. The default follows your preparation mode. The other three experimental choices apply where supported; the UI shows the effective strategy and fallback reason while keeping your level count and minimum scale.

| Resource strategy | Purpose and tradeoff |
| --- | --- |
| Follow preparation mode | Use the saved Prepare all levels or ordinary On-demand mode. This is the upgrade default. |
| Retain compatible model | Try to keep a healthy model with enough capacity when retargeting a standby level, reducing model creation while still preparing new work surfaces. |
| Upper-capacity reuse | Create standby models at the manual upper capacity and process the actual selected grid. This may reduce recreation and use more VRAM. |
| Upper-capacity on-demand | Prepare an upper-capacity standby model only for a cold request, reducing unused allocations at the cost of a possible first-switch pause. Saved separately from ordinary On-demand. |

Alternate strategies currently target Runtime 310.9.16.0, FP16 Upscaled and a single model B pass. Capacity reuse also requires one output and a supported complete level set. Other groups fall back to their saved preparation mode. Choosing the default restores ordinary resource management. Older versions ignore the new shared-preset extension; reverting to v0.6.0 keeps existing profile-slot contents and leaves the new strategy inactive.

An allocation failure during preparation stops new levels, retains a safe available image and reclaims unused standby resources. Re-enabling waits until resources left by that failed preparation can be safely released before preparing again. The option to retain resources when NR is turned off still controls normal shutdown behavior.

| Upsampling choice | Behaviour below output size |
| --- | --- |
| **Auto** (default) | Automatic edge-aware reconstruction of NR's change, preserving full-resolution detail underneath. |
| Edge-aware | Reconstructs the NR edit along image edges. |
| Classic | Shows the lower-resolution NR pixels more directly; they may look blocky. |
| Edge-aware (area input) | Averages input pixels before NR and reconstructs the edit afterward. Can change the model's look; entering or leaving this mode resets NR history. |

Upsampling is shared, reconstructing NR below output size. Inspect detail and stability after lowering scale.

<a id="en-results"></a>
#### Result edits and temporal stability

**Adjust NR's look** defaults off. Enable it to control the model's light, colour and detail changes. It edits **model-introduced changes**, rather than global game brightness/saturation. Usually 1 retains a component and 0 removes it; 0 in brightness/colour limits instead means unlimited.

![Result editor](images/ui/results.webp)

*NR temporal stabilization can stay on when Adjust NR’s look is off. It uses the motion data already available for the frame.*

| Group / control | Default | Range | Meaning |
| --- | --- | --- | --- |
| Result adjustment strength | **1** | **0–2** | Overall scale of the NR edit before limits; 0 removes that edit, 1 keeps its scale, 2 doubles its scale. |
| Basic: Brightening | **1** | **0–2** | Amount of the model's brightening retained. |
| Basic: Darkening | **1** | **0–2** | Amount of darkening retained, including unwanted dark halos. |
| Basic: Colour | **1** | **0–2** | Scale of the model's saturation change; 0 keeps game saturation. |
| Basic: Hue shift | **1** | **0–2** | Scale of the model's tint change; 0 keeps game hues. |
| Basic: Shadows / Midtones / Highlights | **1 each** | **0–2 each** | Scale of the change in each tonal range of the image fed to the model. |
| Limits: Max brightening / Max darkening | **0 each** | **0–4 stops each** | Soft ceiling/floor on brightness changes. **0 means no limit**, not no effect. |
| Limits: Max colour change | **0** | **0–2 stops** | Soft colour-change limit; **0 means no limit**. |
| Detail: Large-scale tone / Fine detail | **1 each** | **0–2 each** | Scale broad lighting changes or small-scale changes separately. Fine detail reshapes output; Model structure changes synthesis. |
| Detail radius | **1%** | **0.25–4%** | Boundary between broad and fine change, relative to image height. A larger radius can reach wider halos. |
| Halo suppression | **0** | **0–1** | Reduces dark halos next to bright objects while retaining broad surface darkening and intended shadows. |
| Halo next to dark objects | **0** | **0–1** | Reduces the dark skirt on the brighter side of dark objects, which can accumulate with extra passes. |

To reduce NR's effect in dark areas, enable **Adjust NR's look**, start with **Shadows at 0.5**, and leave Midtones and Highlights at 1. Lower Shadows toward 0 as needed. It reduces both brightness and colour changes in that range; very dark areas can retain model changes even at 0, so this does not fully disable NR there. The model still runs as usual.

Expand **Temporal stability** in the result editor. It smooths the changes made by NR, even when **Adjust NR's look** is off. Older builds show separate **Detail stability** and **Stabilize** controls instead.

| Temporal control | Default / options | Use |
| --- | --- | --- |
| NR temporal stabilization | **Auto**, **Optical flow accumulation**, **Optical flow accumulation+**, **Off** (default) | **Auto** uses regular accumulation when the current frame has valid game motion or ready AMD/NVIDIA estimated optical flow. It skips history for frames without matching motion. **+** favors consistent changes over weak, short-lived ones. Saved choices are kept. |
| Response time | **80 ms** on fresh installs; **10–250 ms** | Higher values keep the changes steadier but react more slowly to new lighting. |
| Also before upscaling | **Off** on fresh installs | When stabilization is enabled, it applies by default to compatible Upscaled and Present paths. Turn this on to use it at Render too. |

NR uses the game's motion for the current frame when available, or reuses AMD or NVIDIA optical flow already prepared for that frame. While temporal stability waits for motion or builds history after a cut or a change to the setup, NR still uses the current frame. An amber notice means a previously working history has lost matching motion for more than two seconds. Ordinary optical-flow confidence controls how much history is used. Unmatched areas use the current NR result, and newly revealed areas keep their own protection.

Upgrading converts saved settings to the new controls without selecting **+** automatically. The old **Static** mode now follows usable motion and uses the current result when motion is missing. Partial presets that lack enough information keep the current mode; the preview shows why.

#### Inheritance and history

| Passes 2–4 control | Default | What is inherited |
| --- | --- | --- |
| Stage | **Same as previous** | The preceding pass's requested stage; independent of model, styling and results. |
| Working resolution | **Inherit base resolution**; local scale **100%** | Base values (not the preceding pass) / Follow input / fixed scale **33–100%**. Independent of Stage, model, styling and result inheritance. |
| NR model: Inherit Main Model / A / B | **Inherit Main Model** | The main model selection, including Auto resolution and fallback. Independent of the other inheritance switches. |
| Use Pass 1 mask settings | **On** | Uses Pass 1's mask mode, blend mode, RGB and depth thresholds by default. Turn it off to tune these values for this pass. |
| Same as pass 1 | **On** | Model steering only: Style, Local tone, Model structure, Character / skin, Character mask, UI correction. It does not inherit model choice, model strength, HDR transfer, Color or result settings. Independent skin remains a chain-wide setting. |
| Use Pass 1 look & stability | **On** | Inherits result adjustments and temporal settings from Pass 1. Turn it off to edit this pass's stored values. Stabilization follows the stage where this pass actually runs. Upsampling remains shared. |

Passes 2–4 retain model strength (1, 0–2), HDR transfer (1, 0–1) and Color strength (1, 0–1), even with look inheritance. HDR controls depend on source; Independent skin is shared. Chained history defaults on; off resets extra passes every frame and can flicker, for diagnosis only.

#### Interface and general settings

| Setting | Default / options | Scope |
| --- | --- | --- |
| Interface theme | Fresh installation: **Cyber Neon**; also Nexus Dark / Fluent Light / Midnight OLED / Neon Violet / Tactical Amber / Aurora Glass / Obsidian | Changes NR Nexus interface colours only, saved for this game. Does not grade the game image or change NR quality. Existing configurations without a theme retain Nexus Dark. |
| Restore default theme | Cyber Neon | Restores only the theme. A full reset also restores Cyber Neon; resetting Neural Rendering keeps the theme. |
| Language | **Auto**, or one of 15 languages | English, German, French, Spanish, Italian, Portuguese (Brazil), Russian, Bulgarian, Slovenian, Turkish, Thai, Japanese, Korean, Chinese (Simplified), Chinese (Traditional). Auto follows ReShade's language, which follows Windows unless selected there; an unmatched language falls back to English. Choices remain readable in English. ReShade loads fonts for its own language; if the add-on detects missing glyphs, it stays in English and warns in `ReShade.log`. Select the corresponding language in ReShade too, and check any custom font override. |
| Notifications | **On** | Controls gameplay activation/failure/health notices. Turning it off retains the overlay status and Diagnostics. |
| On-screen notification position | Nine anchors, horizontal/vertical offsets, preview and reset | Adjust under **Interface & notifications**. Existing percentage-based custom placement is preserved; choosing an anchor enables pixel offsets. |
| Developer view | **Off** (modern view) | Switches to the classic flat layout, with technical/raw English controls. Same underlying settings. Use the same button to return. |
| Restore all defaults | Confirm restore / Cancel | Restores this game's managed NR, compatibility, hotkey, interface and diagnostic settings. The confirmation dialog can also restore all official profiles or clear all custom profiles; both options start off. |
| Version & about (Diagnostics) | Readout | Shows the add-on version, loaded NR runtime version and game executable name. Runtime and add-on versions are independent. |

<a id="en-capture"></a>
#### Keys and capture

Click a binding and press the key you want. For a combination, hold one or more of **Ctrl**, **Shift** and **Alt**, then press the main key (for example, **Ctrl+Shift+F6**). The seven gameplay actions also accept separate controller combinations; a separate menu binding opens/closes the floating window (eight actions in total). Record controller combinations in General → Hotkeys or Controller as applicable. To bind a modifier by itself, tap and release it without pressing another key. **Esc** or a second click cancels. **Clear** leaves that action unbound, including after a restart. Shortcut hints in Overview, General and the monitor update immediately when you rebind or clear a key. If a shortcut is already assigned to another Nexus action or to the ReShade menu, the recorder identifies the conflict and keeps your original binding. Nexus distinguishes **F6** from **Ctrl+F6**; games and other overlays may still handle the same input. In Red Dead Redemption 2, **F6**, **Ctrl+F6** and **Alt+Shift+F6** all opened Photo Mode in testing. The Bridge Curse likewise toggled fullscreen with **F11**, **Ctrl+F11** and **Alt+Shift+F11**. Choose a different base key for the affected game.

| Control | Default / choices or range | Use |
| --- | --- | --- |
| Open/close Nexus floating window | **Ctrl+F12** / controller **Menu+View** | Same shortcut for native and Bridge; press again to return input to the game. |
| Toggle NR | **F6** | Turn neural rendering on or off. |
| Toggle Nexus frame generation | **F7**; rebind or clear | Changes the same Nexus setting as the switch on the Frame Generation page. It does not switch the game’s own or another mod’s frame generation. If the page calls for a restart, the change takes effect after restarting the game. |
| Show / hide runtime monitor | **F10** | Open or hide the monitor. |
| Cycle runtime monitor mode | **F8** | Switch between monitor views. |
| Cycle official profiles | **Unbound** | Assign a shortcut to cycle Lite, Balanced and Max. Clear it to stop cycling. |
| Cycle custom profiles | **Unbound** | Assign a shortcut to cycle available custom slots. Empty slots are skipped. |
| Screenshot | **F3** | Capture a comparison. |
| Capture source | **Auto** / Final presentation / Evaluated model buffers | Auto captures final presentation unless a separate helper window is explicitly identified. Model buffers show the last evaluated pass's input/output **before** result shaping, transfer, game tone mapping and UI; they are not the displayed game frame. |
| File format | **PNG** / JPEG / PNG + JPEG | PNG is lossless; JPEG is sized for sharing. HDR captures retain HDR and need an appropriate viewer. |
| Comparison layout | **Pair** / Pair + side by side | Optional extra side-by-side file: off left, on right. |
| JPEG quality | **95**, **80–100** | Only shown for JPEG output. The size-fitting process may reduce quality; it does not reduce resolution. |
| JPEG size limit | **10 MB**, **0–50 MB** | Only shown for JPEG output. Zero disables the limit; check export status for oversized images. |
| Take a screenshot now | Action + status | Same capture request as the screenshot key; wait for completion/status. |

The table shows fresh-install and reset defaults. Upgrading keeps saved bindings, including cleared keys. If your game used **F11** for the monitor and **F5** for screenshots, those bindings stay in place. Previously disabled profile shortcuts stay unbound. If your configuration has no FG shortcut entry, it uses **F7** unless another Nexus action or the ReShade overlay already uses it. A saved zero stays unbound; select **Toggle frame generation** to assign a key.

Final presentation captures the same frame before and after Present NR, without the ReShade overlay, then restores location; **mixed-stage chains do not yet support it**. Model buffers show the last evaluated pass before result edits, game tone mapping and UI, useful for model inspection. Compare motion by moving in gameplay.

<a id="en-status"></a>
### Troubleshooting and recovery

| Problem | Action |
| --- | --- |
| NR Nexus missing from Add-ons | Follow [installation](#en-install) to confirm full Add-on/API 18 support, then check the actual EXE, `AddonPath` and `ReShade.log`. Move old or duplicate NR Add-ons out of active directories. |
| No visible change after enabling | Compare the same gameplay scene with F6. Check that NR is running and model strength and any enabled result-adjustment strength are not zero; Render/Upscaled also need compatible DLSS SR/DLAA. Follow [Quick start](#en-start) to check a single pass before restoring your combination. |
| NR off | Enable Neural Rendering or press F6. |
| Starting/waiting for DLSS | Return to gameplay briefly. Render/Upscaled need compatible DLSS SR/DLAA; read persistent reasons. |
| Missing runtime/unsupported GPU | Check DLL search locations and runtime in [installation](#en-install), then [GPU compatibility](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#en-gpu). |
| Partly active/skipping/failure | Expand the reason; after fixing it, Reset NR feature and clear failure latch rebuilds runtime state. |
| B unavailable | Check for loaded 310.9.16.0; use Auto/A with other compatible versions. |
| Grey result sliders | Enable result edits, disable extra-pass result inheritance or read the unavailable reason. |
| Skin/structure limited | Enable Character mask; Independent skin limits the Structure value sent. See reference. |
| Size combination unavailable | Use compatible pass count/location or restore base-size inheritance. |
| No/expired GPU time | Check NR activity and timer controls, then wait. Missing means no current measurement. |
| SDR to HDR inactive / too bright | [Check the HDR output state](#en-sdr-hdr), enable Windows HDR, turn off competing converters and restart the game. |
| Unknown FG multiplier/fallback | Read FG activity and NR route separately; check resources/fallback reasons. |
| Independent FG in *The Bridge Curse* (DX12) hides the RTSS overlay and the game crashes shortly after launch | Close the game and update the active ReShade DLL to the full Add-on ReShade 6.9.1 included in the main ZIP. The [ReShade 6.9.0 fix](https://reshade.me/releases/10394-6-9) is included. Check the version and loaded path in the first line of `ReShade.log`. In the ReShade 6.9.0 test with RTSS 7.3.7, the overlay worked in DX12 without a game profile. If it is missing in DX11 even with FG off, use DX12. If you must stay on 6.8.0, add `TBC-Win64-Shipping.exe` in RTSS and set `D3D11on12=0` under `[RendererDirect3D12]` in `Profiles\tbc-win64-shipping.exe.cfg`. Leave Global unchanged. |
| Profile save failure | Resolve permissions/storage and retry; switching waits for saving. Stop concurrent editing and exit/reload for conflicts. |
| Garbled Chinese/boxes | Use assisted input for garbling; check ReShade language/custom font for boxes. |
| Capture busy/failed | Wait, then read status, path and log; mixed-stage chains use F6 or buffers. |
| XeFG highlight flicker | Classified as a XeFG-side issue, not an NR Nexus add-on defect. Compare with XeFG off and report reproduction steps to the XeFG provider. |

<a id="en-reset"></a>
#### Restoring safe defaults

Save favourites and export a backup if needed. Use a page's **Restore defaults** to retune it, or confirm **General → Development & maintenance → Restore all defaults** for a fresh start.

**Restore defaults** in Neural Rendering restores one Balanced NR pass at 67% working resolution with Model B and the Default style. It detaches the current Slot and preserves all six saved profiles. In v2.3.0 this also resets SR and HDR. v3.0.0 preserves SR, Scene Feed, FG and HDR during this NR reset. General contains compatibility, keys and interface settings. Select **Restore all official profiles** or **Clear all custom profiles** only if you want to change stored profiles. A full reset restores Cyber Neon while preserving library files and other games. See [retained support exceptions](#en-reset-details).

Reset NR feature rebuilds runtime state; Restore defaults resets saved settings; Restore official defaults affects the selected official profile.

<a id="en-compatibility"></a>
### Advanced diagnostics and special compatibility

Use this for specific issues. Record old values and compare one change at a time; follow unavailable reasons.

<a id="en-edit-reuse"></a>
#### x2 edit reuse (experimental)

When reuse is available, NR generates a new edit every two base frames and reprojects it onto the current image between refreshes to reduce GPU work. Pixels keep their current color where occlusion, color changes or image boundaries invalidate reprojection. **x2 is the NR edit refresh interval, separate from the FG output multiplier.** This feature is off by default.

Under the working-resolution controls in **Neural Rendering → Execution chain**, enable **x2 edit reuse (experimental)** without restarting. Turn it off to restore regular NR. Present follows the selected frame policy. The toggle is saved with quality profiles and shared presets. The existing `NREditReuse` key under `[RenoDX.DLSS5]` remains supported.

Under **Processing & compatibility → Hook point**, choose **After SR** or **Before SR** for eligible single-pass and same-hook multi-pass D3D12 configurations. Reuse follows the actual model request, which may be A, B or Auto resolving to a supported model. With Before SR, the game's SR still runs on every base frame. Ray Reconstruction uses the compatible After SR path.

Reuse requires NR Runtime 310.9.16.0, writable HDR color for the current frame, matching depth and motion vectors, and both jitter offsets. Each offset may be up to half a render pixel. Motion vectors must exclude jitter. Compatible full-resolution passes at the same hook point can use temporal stabilization while keeping the x2 refresh interval. When a lower working size or a group that can reuse only its final result still meets the x2 requirements, x2 takes priority and pauses accumulation for that group or tier. Single-pass Upscaled can reuse at a lower resolution with standard bilinear upsampling and neutral spatial shaping. It runs every frame when it needs lower-resolution Look transport. Mixed hook points and bound Region masks also run every frame. Adaptive resolution keeps its usual preparation and tier changes.

The same reuse rules cover eligible DX11 post-SR outputs, including third-party D3D12 outputs and shared native DX11 Bridge outputs. The native Bridge copies back after GPU processing completes. Missing jitter retains regular per-frame NR; incomplete delivery keeps the game image, with a refresh on recovery.

Enable **Adaptive resolution** and **x2** together to request the combination. Compatible upper sizes can keep reusing, and a real level change starts with a refresh. Lower-tier reuse in native D3D12 Upscaled requires a ready working size, one model B pass, full-frame FP16, bilinear upsampling, neutral spatial result adjustments, and FG-off evidence for the same output. If FPS data goes stale, a valid active lower size keeps its size and reuse cadence while automatic sizing waits for fresh samples. Lower tiers can fall back to per-frame processing when reuse conditions are missing. Native Bridge adaptive lower tiers use per-frame NR.

Native DLSS FG **Pre-FG Present x2** uses the same switch. Select Present and enable Pre-FG processing. Paths that identify the game frame, receive all required inputs, and use a compatible upper working size can refresh and reuse edits. Later MFG outputs for that frame can use a complete, still-valid result, including one produced by per-frame NR. Missing input evidence keeps the existing Pre-FG fallback. The Witcher 3 still has blocked early color handoff and late content-version paths. Ordinary Present keeps its default Every present policy. Dynamic quality and subjective smoothness in these combinations still need in-game review.

**Ordinary D3D12 Present x2** uses one NR pass at a fixed full-frame working resolution. With FG off, choose **Present** under **Processing & compatibility → Hook point** and **Game frames** (`NRPresentFrames=1`) under **FG advanced settings → FG frame processing policy**. The game must copy the complete SR image from the verified source for that frame to the current FP16 scRGB backbuffer. If the source cannot be verified, the game image is kept. Ordinary HDR10/PQ also keeps the game image. Select **Every frame** (`NRPresentFrames=0`) to restore processing on each present.

Render and Upscaled use FP16 scRGB. Eligible fixed-resolution Upscaled x2 works with native DLSS Frame Generation and uses the same Neural Rendering switch. NR writes back to the game's SR output, and the game feeds FG through its usual path. XeFG Present x2 uses one pass and a single backbuffer, with FP16 scRGB or HDR10/PQ under its existing conditions. Open the runtime monitor to see the x2 request, its effective state, and why NR is running every frame or keeping the original image.

In The Witcher 3, x2 edit reuse has been tested on selected 4K Upscaled and HDR10/PQ configurations. It is experimental; if you see ghosting, brightness jumps or stutter, disable x2 and compare per-frame NR.

<a id="en-paths"></a>
#### Compatible combinations

| Combination | Current scope |
| --- | --- |
| DX11/DX12 Render → Upscaled | Supports per-pass model/look/results with native DLSS FG/MFG or XeFG; requires compatible DLSS SR/DLAA. Stage hand-offs add synchronisation cost. |
| Independent sizes | DirectX supports across Render/Upscaled and two passes within Render or Upscaled; three or more in one stage need equal actual sizes. |
| Ordinary Present different-sized pair | Requires confirmed FG off; excludes Pre-FG, mixed Present and unknown/enabled FG. DX11 adds synchronisation cost. |
| Native Pre-FG different-sized pair | **Not supported yet.** Use equal sizes or supported Render/Upscaled chains. |
| DirectX: Upscaled → Present | **Experimental**, off by default: native DX12 with DLSS SR/DLAA, exactly two Upscaled → Present passes, RR and FG off. Requires current-frame source, submission and queue proof; excludes Pre-FG, XeFG and automatic FG fallback. Prefer supported combinations for normal use. |
| DirectX: Upscaled → Pre-FG, Render → Present, three-stage chain | **Not supported yet.** DX11 mixed Present chains are unavailable too. |
| Ray Reconstruction | Render automatically uses compatible Upscaled routing. |
| Vulkan | Native DLSS Render, After SR, and compatible Present; up to four passes in stage order, each 33–100%. See [tested combinations](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#graphics-api-compatibility). |

<a id="en-native-prefg-resolution"></a>
For native Pre-FG, use equal working sizes; for different sizes, choose a supported Render → Upscaled chain.

See the [GPU and API compatibility matrix](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility) and [game results](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility) for tested paths.

#### NR inputs at Present and before frame generation

NR can use the inputs available at Present or before frame generation. Check **Diagnostics** for the active route and [Scene data](#en-scene-feed) in v3.0.0 for the inputs used. Configure an existing frame generator in the game or its own tool.

**Shared dual-pass processing (experimental).** With native DLSS Frame Generation on DX12 HDR10, set both passes to **Present** and leave **Pre-FG** on **Auto**. When NR Nexus identifies the same scene and verifies how the game blends its HUD, it runs both passes once on the HUD-free image. It uses that result for frame generation and restores the HUD, including translucent elements, on the displayed game frame. This reduces four model calls per game frame to two. During the initial check or if the images cannot be matched, processing stays separate.

<a id="en-xefg-colors"></a>
#### XeFG: single backbuffer and dual-chain selection

**Diagnostics → FG input (advanced) → XeFG single-color processing** is enabled by default. With **XeFG + Present, AUTO UI Mode and UI Composition off**, NR processes only the backbuffer including its HUD: 1 Pass makes one model call and 2 Pass makes two. The model, working resolution and selected pass count stay unchanged. This avoids one full NR chain compared with processing both HUD-less and backbuffer colors; actual FPS depends on the game and settings.

The upgrade switches this option on once for existing configurations, retaining other quality settings. If single-color processing introduces a HUD or frame-generation compatibility issue in a game, disable it and **restart the game** to restore the previous dual-chain processing of available HUD-less and backbuffer inputs. Your later manual selection is saved. Toggling NR itself needs no restart.

UI Composition and other UI Modes retain their existing compatibility routes without forced HUD-less omission. Enabling UI Composition in OptiScaler uses the dual chain when XeFG actually consumes HUD-less input, supplying two NR-processed scene colors; XeFG still performs UI composition. The add-on does not automatically edit `OptiScaler.ini`, and routing follows the state actually enabled in the SDK. To prioritize single-backbuffer performance, you can disable UI Composition in the game or OptiScaler XeFG settings and restart the game. Render/Upscaled and native DLSS FG policies are unchanged. Single-backbuffer NR still processes the HUD; it does not reconstruct UI after a single NR evaluation.

**Check the actual route:** In the game directory’s `ReShade.log`, `last_nr_route` in a `DLSS5 FG interval` entry describes the last frame actually processed: `single_backbuffer` means one color chain; `dual_chain` means two. `last_nr_route_reason=ui_composition` identifies the UI Composition compatibility route, `manual_dual` a manual dual-chain selection, `ui_mode` the current UI Mode route, and `single_color_default` the default single-color policy. `not_processed` means that frame was not processed; check its reason. `single_hudless_composed` is the existing HUD-less processing and composition route. The HUD-less/backbuffer and model-call counters under `nr_service` total the whole log interval; color-chain and Pass counts are separate.

<a id="en-gpu-details"></a>
#### Deeper GPU cost readings

**NR cost meter** defaults on; **GPU stage profiling** defaults off in Detailed diagnostics. DX12/DX11 Bridge show per-pass location, configured model, working/output size and GPU cost, plus Encode, model evaluation (NGX), Resolve and stage total.

GPU time describes NR work; hover over monitor FPS for its current source. Attributable PresentMon display measurements take priority. See the [performance HUD](#en-diagnostics) above for the cross-stage **reference sum** and individual pass data. FG, CPU limits and caps affect overall FPS; compare smoothness in gameplay. Without reliable bottleneck evidence, a without-NR FPS estimate stays hidden. Look is included in Resolve, and NGX includes boundary operations. Readings must be fresh, completed and match settings. Model labels reflect compatibility-resolved configuration; internal runtime networks offer no readback.

GPU A/B collects 16 valid samples, with a 1-second settling period at start/rebuild and 10-second timeout. It shows median, variation and B−A, accepting one pass's actual size change. Keep scene, location, models, FG, HDR and other settings constant; recapture after changes during collection or a scene change.

Use the **measured GPU A/B comparison** above to compare configuration cost. The old fixed-pixel Faster predictor has been removed. **NR edit trace** defaults off, D3D12-only, logging changes to logs/CSV for diagnosis.

<a id="en-profile-details"></a>
#### Profile files and text input

- Shared library: `%LOCALAPPDATA%\NR Nexus\Presets\`; per-game Slots: `%LOCALAPPDATA%\NR Nexus\Profiles\<32hex-id>\slots.json`. Exit normally before backup/migration.
- **Quality** includes the base model, look, results, Pass 1 location and size, and upsampling. **Quality + Multi-Pass** adds enabled passes. **Full backup** also includes inactive passes and eligible compatibility and general settings. Prefer Quality when sharing across games. Review compatibility fields before importing a backup and restart after changing startup hooks.
- **v3.0.0.** [Six pipeline profiles](#en-game-preset) can store NR passes, SR, Scene Feed, motion estimation and FG together. Older partial files leave missing settings unchanged. Archived `NRPresentGuides` values (0, 1 or 2) round-trip without affecting processing. Direct Slot export with **Quality + Multi-Pass** preserves inactive passes too.
- When restoring a Full backup, select **Include game compatibility settings** to apply saved game choices. Missing fields normally leave current settings unchanged. An active legacy optical-flow DLAA setup migrates to **DLSS Super Resolution → Native AA / DLAA**. A dormant DLAA request alone does not enable SR. [Field and migration details](PRESET_FORMAT.md)
- Only allowed settings/metadata are exported, excluding logs, screenshots, saves, report-upload settings and other add-ons. Files are validated/applied locally. Use ordinary local directories; network paths, reparse points and hard links are rejected.
- Clearing Slots keeps running settings and library files; library deletion requires confirmation. Damaged, read-only or future-format data is protected; back up and resolve reported issues.
- Name/author/source game each allow 128 UTF-8 bytes; description 2048. Chinese reaches limits sooner. Apply assisted text back to the form, then save; Enter in single-line editors does not apply, Esc first cancels composition.

Format tools: [PRESET_FORMAT](PRESET_FORMAT.md).

#### SDR/HDR, depth and motion reference

Change these for wrong encoding, HDR brightness or motion direction. Usually keep **HDR/encoding Auto, game depth flag, motion X/Y=1 and chained history on**. Reset Advanced defaults to rule out custom values, then test individually.

| Control | Default; choices / range | Applies to |
| --- | --- | --- |
| HDR mode | **Auto**; Classic (manual), Anchored (manual), Display (fixed) | Source preparation and transfer back to HDR. Auto is the normal starting point. |
| Proxy anchor | **4 nits**; **0.5–32** | Shown for Anchored/Display; calibrated absolute HDR. Relative HDR uses its source's scaling path. |
| Source encoding | **Auto** · SDR / relative, Linear, PQ / 10,000 nits | Override an incorrect source declaration. Vulkan Present Auto recognizes declared HDR10 (PQ, BT.2020) and scRGB even with HDR brightness protection off. |
| Linear unit | **0** · **0–10000 nits** | Nits per linear unit. At **0**, Auto uses known units such as 80 nits for scRGB. Uncalibrated linear sources use relative scaling. Enter a positive value to specify the unit manually. |
| Primaries | **Auto**; BT.709, BT.2020, AP1 (ACEScg) | Advisory label only; this setting does not perform gamut conversion. |
| PQ calibration | **1**; **0.005–16** | PQ source gain. Existing migrated configurations can retain a different value. |
| Paper white | **203 nits**; **80–1000** | PQ HDR bridge anchor; ignored by SDR. |
| Scene white scale | **2.5375**; **0.005–16** | Float-HDR/classic source scaling; PQ uses its paper white/calibration controls. |
| Dark pedestal removal | **Auto**; Always, Smooth Auto | Float HDR: Auto avoids removal on relative brightness sources; Always forces it; Smooth Auto tapers the Auto boundary. |
| HDR transfer | **1**; **0–1** | Float-HDR dark-pedestal removal amount, or transfer amount on other HDR paths. Disabled on SDR and when relative-HDR Auto leaves nothing to remove; the tooltip gives the reason. |
| Color | **1**; **0–1** | Fraction of the neural change on float HDR. Separate from the result Colour control. |
| Chroma clamp | **1 stop**; **0.25–2** | Bounds chroma transfer around the luma gain. |
| Neural transfer | **Bounded ratio**; Consistent (curve-aware) | Display-codec HDR transfer. Both feed the same model input; Consistent compensates for the proxy curve. |
| HDR brightness protection | **1** · **0–1** | Uses the HDR image before each group’s first pass to protect highlights and near-black tones. Mid-tones retain each pass’s full NR edit. Lower it for weaker protection; set it to **0** to turn protection off. SDR is unaffected. |
| Style highlight guard | **0** · **0–2 stops** | Separately limits how much Natural and Cinematic can darken highlights on the Display codec. **0** and **2** leave this extra limit off. |
| Near-black colour guard | **On** | Divisor-family HDR transfer; prevents near-black neural colour noise from being amplified. |
| Brightness source | **Auto**; v1 (frame meter), v2 (game exposure) | Relative HDR only. Auto uses game exposure when usable evidence exists, otherwise frame metering. |
| Normalization | **Stable**; Off (raw per-frame), Slew | Relative autoscaled sources; calibrated absolute sources use fixed units. |
| Brighten / Darken speed | **4 / 0.5 stops/s**; **0.1–64 / 0.05–16** | Stable normalization; faster attack, slower relaxation. |
| Hold through black, re-prime on cuts | **On** | Stable normalization only. Holds scaling through black/loading frames and re-primes on usable scene-cut evidence. |
| Slew | **0.020 stops/frame**; **0–0.5** | Shown for Slew mode; zero behaves as Off. |
| Depth | **Use game NGX flag**; Force normal, Force inverted | Override only incorrect depth convention declarations. |
| Motion scale X / Y | **1 each**; **−2 to 2 each** | Multiplies game motion vectors; negative flips an axis. |
| Chained history | **On** | Separate temporal history per pass. Off resets extra passes every frame; diagnostic use only. |

#### Specialist Present diagnostics

P0 Present diagnostics reproduces specific defects. Normally retain **SDR restore Off, HDR pedestal Off, bypasses off, model UI/guides Inherit and extra captures off**. For dark bands/text boxes, restore SDR restore Off first.

| Control | Options / normal starting value | Boundary |
| --- | --- | --- |
| Present restore scope | Confirmed fresh configuration: **Final Present and pre-FG**; or Final Present only | Existing configurations without scope keys can show inherited behaviour: existing SDR routing and HDR final Present only. The owner/service readout identifies the effective domain. Future/read-only configurations disable edits. |
| Present SDR restore | **Off (recommended)** for new/migrated normal configurations; Legacy (inherit), Legacy Auto, Legacy Every block, Legacy Smooth | SDR Present only, when its policy is active and writable. Explicit diagnostic selections can be retained. Off avoids legacy block subtraction that can produce dark bands/text boxes. |
| Present HDR pedestal | **Off (recommended)**; Legacy, Legacy Smooth | Only when the HDR policy and domain are active; observe the reason/read-only status. |
| Bypass HDR pedestal | **Off**, session only | Bypasses application while retaining measurement/history; not saved. |
| Bypass SDR restore / Bypass host look | **Off** | Isolate restoration or host result adjustments and temporal stabilization. Host-look bypass retains model input sampling. |
| Present model UI | **Inherit**; Force off, Force on | Overrides final model UI flag in Present passes; changes reset history. |
| Present diagnostic guides | **Inherit**; Require real, Neutral | Require real declines without matching guides. |
| Capture stage planes | **Off** | Extra same-frame diagnostic data per capture, including raw float planes. |
| HDR capture mode | **CommitCore**; ModelTrace (ROI) | Raw diagnostic capture rather than a normal screenshot. Default ROI is x/y **0/0**, width/height **256/128**. |

ROI, single HDR, 120 HDR Present and P0 capture produce extra data and can drop frames; use when needed. Coordinates must be nonnegative and sizes positive; HDR needs an active HDR route. Wait for completion; HDR sequences can be cancelled.

<a id="en-reset-details"></a>
For troubleshooting, close the game and set `EnableHooks=0` under `[RenoDX.DLSS5]` in `ReShade.ini`, then restart in **safe mode**. The Nexus menu remains available, while the game uses its own rendering and upscaler, including FSR 2 on DX11. Normal startup is unchanged.

Full reset retains support policies EnableHooks/DX11Source/ForeignNr, exception NRSdrBlackRestore and unknown keys; check these separately for a specific issue. Review [privacy](#en-diagnostics) before sharing reports.

[English contents](#contents) · [中文目录](#zh-contents) · [Wiki Home](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki)

## 简体中文

[玩家 Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki) 是现行在线手册。本文件是其版本化发布来源。

**本指南适用于 v3.0.0。** 从[新版设置中心](#zh-uiux)、[DLSS 超分](#zh-unified-sr)、[场景感知](#zh-scene-feed)及[自动选择补帧入口](#zh-frame-generation)开始。旧菜单名称及截图标明 v2.3.0。请配套使用同版本 [Bridge 和 Carrier](#zh-bridge-preview)。上一版见 [v2.3.0 手册](https://github.com/williamstosh/DLSS5-NR-Nexus/blob/v2.3.0/docs/USER_GUIDE.md)。实验性能力及待社区实机验证硬件在相应章节标注。

从安装、选方案和比较画面开始，再按需组合最多四层 NR、独立尺寸和结果编辑。**实验性**表示有特殊条件的试用路径，**暂不支持**表示不可用组合。[最新正式版下载及版本说明](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest)

配图来自已审核的开发界面离屏预览，状态和数字为界面示例；各功能的安装包支持范围见正文。

<a id="zh-contents"></a>
### 目录

- [新版设置中心（v3.0.0）](#zh-uiux) · [安装、升级与卸载](#zh-install) · [快速上手与常用场景](#zh-start) · [SDR 转 HDR](#zh-sdr-hdr) · [输入估算与独立补帧](#zh-estimated-guides-and-fg)
- [神经渲染](#zh-quality) · [补帧设置](#zh-frame-generation) · [叠层与两层实例](#zh-multipass) · [方案管理](#zh-presets) · [诊断与监视器](#zh-diagnostics) · [通用与高级参考](#zh-advanced)
- [参数参考](#zh-parameters)
- [常见问题与恢复默认](#zh-status)
- [高级诊断与特殊兼容性](#zh-compatibility)
- [English contents](#contents) · [返回 Wiki 首页](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki)

<a id="zh-install"></a>
### 安装、升级与卸载

需要 Windows x64。请核对[显卡与驱动要求](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#zh-gpu)。完整 Add-on ReShade 仅用于允许模组的单机游戏。同一游戏只保留一套生效的 NR 插件。

#### 1. 通过 RHI 安装和更新（首选）

1. 在 Windows 10／11 x64 打开 [RHI 官方发行页](https://github.com/RankFTW/RHI/releases/latest)，下载并运行 `RHI-Setup.exe`。推荐最新测试版渠道：打开**设置 → 常规 → 更新 → 接收测试版更新 → 开启**，收到更新提示后确认安装。开启会立即检查测试版，测试版转为正式版后仍保持订阅。参见 [RHI 测试版发布页](https://github.com/RankFTW/rhi-beta/releases)。稳定版 2.9.7.7 或更新版本支持原生及适用 Bridge 路线；推荐测试版渠道，但并非必须。若提示缺少组件，安装 [.NET 10 桌面运行时（x64）](https://dotnet.microsoft.com/download/dotnet/10.0)或 Windows App Runtime 2.5。
2. 退出游戏，在 RHI 选中该游戏。如果游戏提供多种渲染器，核对实际图形 API。安装 NR Nexus 时，缺少完整 Add-on 版 ReShade 会由 RHI 自动安装；自行维护兼容的完整 Add-on 版 ReShade 则可保留。
3. 在**神经渲染 → 方案**中选择 **NR Nexus**，将 **NR Nexus 版本**保持为 **Latest**，点击**安装神经渲染**。如要替换其他 NR 方案或原有手动安装，先备份并移除旧插件。
4. 自动更新：保持 **Latest**，在 RHI 设置开启**自动更新 → 组件**。手动换版：退出游戏，在 **NR Nexus 版本**选择目标版本，RHI 会一并替换插件和配套文件夹。手选具体版本会锁定，直到切回 **Latest**。需要卸载或回退时，用同一游戏的 RHI 管理选项。[RHI 官方指南](https://github.com/RankFTW/RHI/blob/main/docs/DETAILED_GUIDE.md)

RHI 2.9.7.2 或更新版本冷安装使用完整包，后续更新可复用匹配运行库并下载较小 Core 包，也支持安装 `NR Nexus.fx`。如果 RHI 保留了已有的玩家管理着色器文件夹，可按下方手动步骤安装该效果。Vulkan 游戏使用 RHI 安装时，无需运行主包里的 Vulkan 脚本。

#### 2. 使用 NR Nexus Manager 安装与设置（v3.0.0 起）

首选 RHI；NNM 是第二种正式安装方式。从包含 Manager 的对应发行版本下载 EXE 并打开。选中游戏（或实际游戏 EXE），只在需要时选择渲染接口，核对组件及下载体积。游戏库利用可选的 RHI 公开提示帮助寻找游戏 EXE 和可能使用的图形 API，以本机实际 EXE 和渲染器为准。点击**安装**并确认；若检测到插件目录可能与其他游戏共用，再核对具体路径并单独确认。NNM 准备正确的官方宿主、Nexus 运行库，按需安装兼容层和 Bridge。点击**启动游戏**可使用正常或私有 Vulkan 层启动方式；具体能力取决于已安装版本和实际验证路线。

通过**设置与预设**在游戏启动前编辑适用参数。保存后下次启动生效；未安装游戏的草稿在核对实际版本和配置归属后等待应用。游戏内同一参数发生变化时，比较当前值和本轮设置后再保存。

v3.0.0 中，NNM 和游戏菜单共用[六个方案槽](#zh-game-preset)。在顶部选择方案，再按编号调整每个 NR Pass。通常保留**补帧输入（高级）**的自动设置，需要匹配特定游戏协议时再改动。**场景感知（Scene Feed）**控制场景发现。底部下拉框指定**重置**和**导出**的范围，**保存**会写入所有待应用的改动。

打开**兼容性**即可贡献本机各款游戏已保存的成果，无需选择游戏。选择游戏后还可查看其设置建议和按日期记录的报告；对比结果前，核对版本、硬件和启用的功能。参见[社区贡献](#zh-scene-feed)。

NNM 不接管 RHI 管理的安装。退出游戏后，可管理本次安装的**更新／卸载／恢复**；借用、共享和外部修改的组件按实际归属保留。**设置**支持匹配的官方离线资产，按版本保留已核验的 Release 元数据，断网重启后不会将已安装游戏退回旧版本；卸载和恢复依据实际安装记录。**问题反馈**提供可编辑的脱敏预览，可保存脱敏本地 ZIP，并打开 GitHub 或 Discord 手动提交；不会自动上传。已有 v2.3.0 及手动 ZIP 方法仍见下文。

NNM 打开时会检查 GitHub 官方稳定版本中是否有新版管理器。出现**更新管理器**后核对版本及下载大小，确认即可；NNM 核验发布资产的 SHA-256，仅更新管理器 EXE 并重新启动。下载或替换失败时保留原管理器，同时保留游戏文件和设置。也可在**设置**中手动检查管理器更新。

从官方发布页下载独立便携管理器 EXE 即可。管理器会按 GitHub 公布的 SHA-256 自动校验下载内容。管理器底部的 Wiki 与 Discord 图标可打开官方帮助与社区。选择**反馈**，编辑报告，并逐个预览、勾选需要的日志或配置附件；点击**保存 ZIP**只在本地导出脱敏包，手动在 GitHub 或 Discord 附加提交。不会自动上传。

#### 3. 手动安装、升级或卸载（高级）

1. 退出游戏，备份已有插件、设置和 DLL，下载并解压 [Windows x64 主包](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets)。找到游戏实际运行的 EXE，可能在 `Binaries/Win64`。
2. **DX11／DX12。** 游戏没有 DXGI 加载器时，将随包的 ReShade 6.9.1 完整 Add-on 版（`dxgi.dll`）放在游戏 EXE 旁；自编 DLL 启动时可能显示 `UNOFFICIAL`。如已有旧版 ReShade，或所用版本不支持完整 Add-on，只更新实际加载的 ReShade DLL，保留原文件名。保留 OptiScaler、其他加载器和游戏自带 DLL。将 `renodx-dlss5.addon64` 和整个 `NR-Nexus/` 一起复制到 ReShade 实际使用的插件目录（通常在游戏 EXE 旁；设了 `AddonPath` 时以该路径为准）。升级时一起替换两者；卸载或回退时，仅移除已安装的插件或恢复匹配的备份。保留其他模组、设置、方案和许可。
3. **Vulkan x64。** 双击解压后主包里的 `Vulkan/Install.cmd`，选游戏的 Vulkan 版 EXE 后确认。例如《博德之门 3》选 `bg3.exe`，不要选启动器或 DX11 版。

   **只有脚本提示缺少兼容的 ReShade Vulkan 层时**，才需要运行 [ReShade 官方完整 Add-on 安装器](https://reshade.me/)，选同一个 EXE，图形 API 选 **Vulkan**。装好后重新运行 `Vulkan/Install.cmd`。Vulkan 不使用主包根目录的 `dxgi.dll`。

   **升级或卸载：** 脚本会列出路径和哈希匹配 v0.9.0、v1.7.0 或 v1.8.0 正式包的文件，输入 `UPGRADE` 后才备份并替换。脚本不会覆盖无法识别的文件。要卸载 Nexus 或恢复备份，为同一游戏运行 `Vulkan/Uninstall.cmd`，共享的 ReShade Vulkan 层和玩家后续改动会保留。
4. 手动安装可用 Nexus 内的**通用 → 更新**检查更新并下载最新正式 ZIP。它不会直接替换文件，下载后请退出游戏并按上述步骤升级。清理方案或方案库前先看[存储位置](#zh-profile-details)。

**可选：[自定义特效顺序](#zh-present)。** 将主包的 `reshade-shaders/` 文件夹原样复制到游戏 EXE 所在目录，已有同名文件夹就合并。`NR Nexus.fx` 留在 `reshade-shaders/Shaders/` 里，只保留一份。如果列表里没出现该特效，在 ReShade 的**设置 → 特效搜索路径**加入这个 `Shaders` 文件夹，再重新加载特效。 在**主页**把 **NR Nexus (Drag to Set NR Position)** 拖到所需位置，再勾选。保持未勾选即使用默认顺序。

**安装完成后：** 原生及 Bridge 游戏中，按 **Ctrl+F12** 或手柄 **Menu+View**（其他手柄对应按键）打开 Nexus 独立悬浮窗，再按一次关闭并将输入归还游戏。内嵌界面可按 **Home** 打开 ReShade，再进 **Add-ons → NR Nexus**。**Ctrl+Shift+Home** 仍是 Bridge 兼容快捷键。 在通用和诊断核对加载版本及 NR/SR/FG 实际状态，默认 **F10** 打开监视器。v3.0.0 自动调度场景感知及适用估算，详见[当前快捷键](#zh-capture)。

#### 手动安装的内置更新检查

1. 打开**诊断 → 版本与关于**核对加载的插件与运行库版本。在**通用 → 更新**检查更新、最新版本和发布说明。
2. 默认在启动时自动检查，成功后间隔 24 小时，失败后间隔 1 小时。禁用自动检查后仍可手动检查。
   **v3.0.0：** 入口改为**通用 → 更新**。插件自动检查、数据库自动更新和更新提示各自独立，默认开启；旧版明确关闭自动检查的设置保留为插件与数据库关闭，之后可分别开启。数据库在后台更新，共用 6 小时启动检查间隔（失败后 1 小时），下载的规则在下次启动生效；可以分别手动检查。新版提示不抢焦点；关闭提示后仍可静默更新。 在**当前版本新功能**可离线重看本版速览，**更新历史**打开官方发布页。已有用户升级到有正式速览内容的版本后，主动打开 Nexus 时显示一次；首装只自动显示欢迎引导，并可从引导手动查看本版新功能。检查到新版本时优先展示简短速览，可按需展开完整发布说明。
3. 下载保留 ZIP 的原始名称，默认存到当前插件目录，也可另选路径。下载失败可重试；强制退出后可清理残余 `.nr-nexus.part` 文件。应用下载的 ZIP 前先退出游戏。


![内置更新检查与下载](images/ui/updates-zh.webp)

*0.7.0-dev.1 开发界面示例；远端版本、目录和发布说明为演示内容。下载目录与已完成文件的保存位置可分别打开。*

<a id="zh-bridge-preview"></a>
#### Bridge 与全屏模式 · v2.3.0

64 位 DX11、DX12 和 Vulkan 游戏继续按上面的常规方式安装。独立 Bridge 包面向 64 位 Windows 上的 **32／64 位 DX9／9Ex、DX10／10.1、OpenGL（WGL）游戏**，以及 **32 位 DX11、DX12、Vulkan 游戏**。v2.2.0 原有的 DX11 Bridge 仍在游戏进程内运行。

**按游戏实际使用的渲染接口选择，不看 Windows 安装的 DirectX 版本。**

```mermaid
flowchart TB
    A["64 位 DX11、DX12 或 Vulkan"] --> D["常规安装：在游戏进程内处理"]
    B["DX9、DX10、OpenGL 或 32 位 DX11、DX12、Vulkan"] -->|"最终画面和可用的场景数据"| E["Bridge · 同一张显卡上的独立 64 位 Carrier"]
    C["更早的 Direct3D、DirectDraw 或 Glide"] --> W["兼容层"]
    W -->|"转换成已支持的接口后"| E
    D --> F["显示器"]
    E --> F
```

Bridge 保留游戏 EXE，把最终画面交给 Carrier 处理。HUD 包含在画面中。v3.0.0 还可随帧传送运动、深度和相机数据。请配套使用同一次构建的 Bridge 和 Carrier。

| 目的 | Bridge 设置 |
| --- | --- |
| NR | 选择**呈现**来处理最终画面。v3.0.0 可按需调整[场景数据](#zh-scene-feed)。 |
| Present 阶段的 DLSS 超分 | 开启**DLSS 超分**，关闭 VSR。v3.0.0 中，游戏和输出尺寸相同时可用 DLAA。要放大画面，游戏的**宽和高**都要小于输出。v2.3.0 需用较小尺寸，开启光流估算并关闭独立 DLAA。到 **Present 阶段的 DLSS 超分**核对实际尺寸和处理顺序。 |
| 调整 NR 顺序 | **DLSS 超分前的 NR 次数**和 **VSR 前的 NR 次数**共用同一设置。使用两次 Present NR 时，选 **0** 在超分后执行两次，选 **1** 在超分前后各执行一次，选 **2** 在超分前执行两次。 |
| 补帧 | Bridge 接收最终画面。选择 **Nexus FG**，v3.0.0 可保留**自动**。v2.3.0 的运动模型需开启光流估算。VFG 和 Frayxel-FG 可只用颜色帧。 |

**Carrier 场景数据。** v3.0.0 可在**通用 → 场景数据 → [场景感知](#zh-scene-feed)**中控制，默认开启。即使关闭超分，NR 和需要深度的补帧算法也能使用游戏深度。Carrier 可以把它与其他来源的运动组合。

| 场景感知 | v3.0.0 行为 |
| --- | --- |
| **开** | 按需请求缺失的场景数据。兼容的 DX9Ex、9On12、DX10/10.1、DX11、DX12、Vulkan 和 OpenGL 路径可传输游戏深度。运动和相机数据取决于游戏提供的资源。 |
| **关** | Bridge 停止搜索游戏深度和运动，仍可传输颜色，使用 SDK 直接输入和受支持的运动估算。 |

DX9 和 DX9Ex 共用场景发现。游戏使用 9On12 时，Bridge 可沿 DX12 通道传输兼容纹理。普通 DX9 读回路径保留颜色兜底，不逐帧向 CPU 额外复制全分辨率图像。进入关卡后可在**场景数据**中查看各功能实际使用的输入。旧 API 的覆盖范围仍在实测。

使用 DX9Ex、DX10/10.1、DX11 和 OpenGL 时，可在**通用 → 源端兼容选项（实验性）→ 深度精度**调整下次启动时的传输格式。**自动**优先 FP16，也可用 FP32。**FP32** 请求 32 位深度。旧版的**关闭**会迁移为自动精度，是否采集统一由**场景感知**控制。

v2.3.0 可在**画质 → 源端兼容选项（实验性）→ 游戏深度**选择**自动**后重启游戏。该版本默认**关闭**，只为呈现阶段的 DLSS 超分提供深度。


这些路径仍在实验中，兼容性因游戏而异。打开[运行监视器](#zh-capture)，查看各项功能实际使用的运动和深度。解析多重采样深度可能增加 GPU 负载。

DX9 需要 9Ex 加速路径和可读的单采样深度图。DX10 需要共用设备上下文，功能级别 10.1 及以上还支持质量级别为 0 的 2×、4×、8× MSAA。DX11 可在游戏清除单采样深度图前保留匹配数据。v3.0.0 还支持在兼容的 DX9Ex 路径上自动保留。

**RHI 安装。** [RHI 2.9.7.7](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7) 及更新版本已在同一游戏的**神经渲染 → 方案**安装流程自动匹配受支持的 Bridge 路线，按需提示安装兼容层，可复用已有兼容组件。稳定版 2.9.7.7 已包含该集成；也可使用 NNM 或下方手动步骤。核对实际游戏 EXE，匹配路线无需另外打开 API Upgrades。**显示**下的 **DPI awareness**（DPI 感知）仅在 RHI 直接启动该 EXE 时生效。DX9 游戏可尝试开启 **D3D9Ex acceleration**（D3D9Ex 加速）来共享资源，画面异常时关闭。

**手动安装。** 退出游戏和 Carrier，备份现有文件。将同一构建的 **Full** 和 **Bridge-Nexus** 两个 ZIP 解压到游戏目录外的同一文件夹。仅有 Core 包会缺少运行库。在该文件夹打开 PowerShell 7.1 或更高版本，按提示输入实际游戏 EXE 的完整路径。

~~~powershell
$game = Read-Host "Game EXE"
~~~

**一键兼容层安装（v3.0.0）。** 使用 v3.0.0 对应安装包时，按下方命令操作。脚本检查游戏原始 API、位数，据此推荐适用路线，并一次安装所需官方兼容层、Bridge 和 Carrier。已有完整且校验通过的兼容层会被复用。已发布的 v2.3.0 仍按下方现有手动命令操作。

~~~powershell
pwsh -File Bridge/Manage.ps1 Inspect $game
pwsh -File Bridge/Manage.ps1 Install $game -WhatIf
pwsh -File Bridge/Manage.ps1 Install $game
~~~

Inspect 和 WhatIf 都是只读预览。核对原始／实际接入 API、位数、所需组件、下载大小和游戏启动方式，如需安装新兼容层，仅确认一次即可。原生 64 位 DX11／DX12／Vulkan 游戏采用常规安装。若存在多种渲染方式，按实际所用接口指定 `-Api D3D9`、`D3D10`（含 DX10.1）、`D3D11`、`D3D12`、`OpenGL` 或 `Vulkan`。

| 游戏渲染接口 | 全新安装推荐路线 | 高级备选 |
| --- | --- | --- |
| DirectDraw／早期 Direct3D，32 位 | dgVoodoo2 → DX11 | dgVoodoo2 → DX12 |
| DX8，32 位 | dgVoodoo2 → DX11 | d3d8to9 → DX9、DXVK → Vulkan、dgVoodoo2 → DX12 |
| DX8，64 位 | DXVK → Vulkan | 已校验可用的既有路线 |
| Glide，32／64 位 | dgVoodoo2 → DX11 | dgVoodoo2 → DX12 |
| DX9／DX10／OpenGL；32 位 DX11／DX12／Vulkan | 原生 API 经 Bridge | 已校验可用的既有兼容层 |

需要高级备选时，DX8／DirectDraw 可指定 `-GraphicsRoute dgvoodoo-dx11` 或 `dgvoodoo-dx12`；Glide 选 `dgvoodoo-glide-dx11` 或 `dgvoodoo-glide-dx12`；DX8 还可根据位数选 `d3d8to9` 或 `dxvk-dx8`。DX9 默认原生接入，确需兼容层时可显式选 `dgvoodoo-dx9-dx11` 或 `dgvoodoo-dx9-dx12`。自动选择高级路线时单独使用 `-GraphicsRoute`，不要与 `-Api` 或旧的 `-LegacyApi`／`-Adapter`／`-Api` 三参数混用。已有且校验通过的兼容层优先复用，更换路线前通过原安装工具卸载。

**缓存、离线输入与自动化。** 使用 `-ConverterCache "X:\NexusCache"` 或 `-ConverterArchive "X:\Downloads\dgVoodoo2_87_8.zip"` 复用游戏目录外的官方原包。安装器会校验固定版本、归档与内部文件哈希。无人值守安装时先核对方案，再用 `-AcceptDependencies` 确认；`-Json` 下未确认时返回待确认方案，不弹出交互提示。

**已发布 v2.3.0 的手动 Bridge 安装（无需另装兼容层）。** 游戏已经使用 Bridge 可直接接入的 API 时，仍可使用以下命令：

~~~powershell
./Bridge/Manage.ps1 Inspect $game
./Bridge/Manage.ps1 Install $game -Api D3D9 -WhatIf
~~~

将 D3D9 换成实际使用的渲染接口。核对拟安装文件及 ReShade 来源（`hostSource`）后，去掉 `-WhatIf` 再执行安装命令。
<a id="zh-source-renderers"></a>
**Source 引擎游戏。** 按实际启动的渲染方式选择。例如《传送门 2》可选原生 DX9 或内置 Vulkan。手动安装 Bridge 后如需切换，退出游戏和 Carrier，把 `Install` 换成 `Update` 并指定新的 `-Api`，同时在游戏或启动参数中选择对应的渲染方式。

| 渲染方式 | 如何识别 | 安装参数与启动方式 |
| --- | --- | --- |
| 原生 DX9 | `Inspect` 识别到使用 `d3d9.dll` 的 `shaderapidx9.dll`，建议将 `d3d9.dll` 放在渲染器旁。 | 指定 `-Api D3D9`，正常启动游戏，去掉 `-vulkan`。 |
| 原生 DX11 | `Inspect` 根据 `shaderapidx11.dll` 或 `rendersystemdx11.dll` 实际导入的库，推荐 `dxgi.dll` 或 `d3d11.dll`。 | 32 位游戏指定 `-Api D3D11`。64 位 DX11 优先使用常规安装方式。 |
| 游戏内置 Vulkan | 运行 `./Bridge/Manage.ps1 Inspect $game -Api Vulkan`。若 `shaderapivk.dll` 和 `dxvk_d3d9.dll` 通过配对检查，`builtInDxvk` 会显示 `True`。 | 指定 `-Api Vulkan`，无需另加转换层参数。游戏需要 `-vulkan` 时，运行 `./Bridge/Manage.ps1 LaunchVulkan $game -GameArguments '-vulkan'`。 |

如果 `Inspect` 列出无法确认的渲染模块，请核对游戏实际使用的渲染方式，再指定 `-Api`。仅凭模块文件名无法确定代理位置。`bridgeDisabled` 为 `True` 时，安装和更新都会保留停用设置。如需重新使用 Bridge，请在启动前将游戏 `ReShade.ini` 中 `[NR-Nexus-Bridge]` 下的 `Enabled` 改为 `1`。

**Vulkan 和 DXVK。** 手动安装 Bridge 后，每次使用 Vulkan 都以普通权限运行 `./Bridge/Manage.ps1 LaunchVulkan $game`，按需追加游戏支持的渲染参数。RHI 用户可从 RHI 直接启动游戏 EXE。专用层仅对本次启动生效，通过商店快捷方式启动可能无法加载。

**另行安装的转换层（含 v2.3.0）。** 使用不含一键安装功能的已发布包时，先装兼容层并显式核对路线，例如 `./Bridge/Manage.ps1 Install $game -LegacyApi dx8 -Adapter DXVK -Api Vulkan -WhatIf`，确认后去掉 `-WhatIf` 执行。DX8 经 DXVK 转换需要同版同位数的 `d3d8.dll` 和 `d3d9.dll`。其他路线包括 DX8 经 d3d8to9、DirectDraw 或 Glide 经 dgVoodoo。三个显式参数只借用已经安装且校验通过的兼容层，不自动下载。更换兼容层前先卸载 Bridge。

**全屏模式**位于 Nexus **画质**或 RHI **显示**中，可选**跟随游戏**（默认）或在当前显示器上**强制无边框全屏**。手动 `Install` 和 `Update` 支持 `-FullscreenMode Follow` 或 `-FullscreenMode Borderless`。分辨率和刷新率单独设置。游戏目录的 `ReShade.ini` 保存全屏模式，`NR-Nexus-Carrier/ReShade.ini` 保存画面处理设置，备份时请保留两份文件。

**保留游戏的较低分辨率（实验性）。** 对于使用 Bridge 的 DX10、DX11 或 DX12 游戏，打开**通用 → 保留游戏渲染分辨率**，再重启游戏。游戏选与桌面宽高比相同的较低分辨率，然后强制无边框全屏。Bridge 可以在铺满屏幕时保留该渲染尺寸。如果菜单或鼠标点击位置偏移，请恢复为关（默认）并重启。

同一菜单还按当前游戏显示**游戏队列上限（帧）**（DX10/11）、**游戏垂直同步**（DX9–12）或**优先使用 Direct3D 9Ex**（DX9）。没有明确问题时，队列和垂直同步保持游戏默认。它们作用于下次启动时的游戏端，与 Carrier 排帧、补帧及驱动全局设置分开。若开启 9Ex 后无法启动，请退出游戏，在游戏目录 `ReShade.ini` 的 `[NR-Nexus-Bridge]` 下设 `UpgradeD3D9=0`。

**游戏中调整 Bridge 设置：** 原生及 Bridge 游戏中，按 **Ctrl+F12** 或手柄 **Menu+View**（其他手柄对应按键）打开 Nexus 独立悬浮窗，再按一次关闭并将输入归还游戏。内嵌界面可按 **Home** 打开 ReShade，再进 **Add-ons → NR Nexus**。**Ctrl+Shift+Home** 仍是 Bridge 兼容快捷键。

**Carrier 排队上限（帧）**位于**画质**页。优先用默认的 **1** 降低延迟。开启垂直同步后，如果高负载下的实显帧率降到刷新率的一半，可试用 **2**。这样可能多出一帧延迟并增加显卡功耗。可在游戏中直接切换。此项控制 Carrier 的应用交换链，游戏和补帧后端还有各自的队列。

Bridge 会在 EXE 旁、`bin` 和 64 位游戏的 `bin/win64` 中查找同位数渲染模块。代理位于子目录时，脚本会把 `[INSTALL] BasePath` 设为 `..` 或 `../..`，将配置保留在 EXE 旁。对于 Source 的 DX9 和内置 DXVK，脚本会按位数将 `nexus-wgl32.dll` 或 `nexus-wgl64.dll` 加入 `[ADDON] LoadFromDllMain`，以处理游戏早期的显示模式切换。选择“跟随游戏”时也请保留该条目。

**ReShade 版本。** 如果代理位置已有匹配的官方 ReShade 6.9.1 完整 Add-on 版 DLL，脚本会复用它并在卸载时保留。RHI 还会检查自身缓存。手动 `Install` 或 `Update` 时，可用 `-OfficialSetupPath` 指定[官方完整 Add-on 安装器](https://reshade.me/)（`ReShade_Setup_6.9.1_Addon.exe`）的完整路径。脚本核对哈希后直接提取文件，不运行安装器。也可改用 `-OfficialInputDirectory` 指定包含 ReShade32、ReShade64 两套 DLL 和 JSON 的目录。随包备用版由项目自行编译，使用未修改的 ReShade 源码，显示 `UNOFFICIAL`。Bridge 功能由独立的 Nexus 文件提供，请勿混用旧版 Bridge 定制 DLL。

**更新与恢复。** 退出游戏和 Carrier，在新的配套 Full + Bridge 文件夹运行 `./Bridge/Manage.ps1 Update $game`，更新保留原有路线和玩家设置。将 `Update` 换成 `Uninstall` 可移除本次管理且哈希匹配的文件，安装事务意外中断后换成 `Recover` 恢复。v3.0.0 的一键安装中，独占安装且仍校验通过的兼容层会随 Bridge 卸载；借用、共享或外部修改的兼容层文件会保留。更换安装方式前通过原工具卸载受管文件，按提示处理冲突。

<a id="zh-uiux"></a>
### 新版设置中心 · v3.0.0

下一版 NR Nexus 收敛为六个页签。ReShade 内嵌面板和新游戏内悬浮窗口使用同一套已保存的设置，任何一个入口都可以调整。

| 页签 | 主要内容 |
| --- | --- |
| **概览** | 轻量／均衡／极致、自定义 1–3、功能快捷启停及实际状态 |
| **神经渲染** | 模型、Pass、介入位置、工作分辨率和画质调整 |
| **超分** | 统一 DLSS SR / DLAA、实际与请求渲染比例、模型预设、RTX VSR |
| **帧生成** | 算法、倍率、送显、HUD 保护、限帧及低延迟 |
| **通用** | 场景感知、运动估算、HDR、显示模式、驱动、界面、快捷键、监视器及更新 |
| **诊断** | 实际输入来源、处理链、兼容回退、图层查看及问题反馈 |



![正式 3.0.0《迷失》实机概览](images/releases/v3.0.0/expanded/overview-f10-en.webp)

![八主题](images/releases/v3.0.0/expanded/themes-zh.png)

![八套主题实际界面渲染预览（合成场景）](images/releases/v3.0.0/expanded/themes-rendered.webp)

- **打开：** Ctrl+F12 打开悬浮窗口，Home → Add-ons → NR Nexus 打开 ReShade 内嵌界面；手柄默认 Menu+View（其他设备对应按键）。Bridge 同样使用这一悬浮窗口和手柄绑定，再按一次关闭窗口并将控制归还游戏。Ctrl+Shift+Home 仍作为兼容快捷键。这项 Bridge 统一焦点行为已在 Vulkan 转 DX12 Carrier 游戏中实测。ReShade 内嵌概览页会提示当前用于打开独立窗的键盘和手柄快捷键。通用页可调整快捷键、手柄图标、窗口尺寸及界面设置（可关闭短动效，同时遵循 Windows 动画偏好），窄版自动将相同的六个页签重排为两行。
- **首次使用：** 概览页介绍 NR、SR、FG、场景感知和 SDR 转 HDR，推荐均衡方案并显示当前实际快捷键。点击**开始体验**后跨游戏不再重复显示，也不会改变渲染设置。可在**通用 → 快速入门**重新查看。此前已关闭过引导的用户无需再次确认。
- **手柄：** LB/RB 切换页签，方向键或左摇杆导航与调值，默认下方动作键确认、右侧动作键返回或关闭，右摇杆滚动时焦点同步。焦点短暂停留后显示操作说明。Nexus 菜单取得焦点时，XInput 操作留在界面内，关闭后将控制归还游戏。菜单关闭时，游戏也可能收到打开菜单的按键组合，建议选择与游戏不冲突的绑定。在通用页的手柄设置，可录制 LT/RT（L2/R2 或 ZL/ZR）组合或与普通按键混合组合；扳机按到约一半，松开组合即保存，默认仍为 Menu+View。其他七项快捷动作可在通用 → 快捷键中分别绑定手柄组合，提示随最近输入设备变化；通用 → 手柄展示匹配的 Kenney 整手柄示意图，可切换 Kenney／Nexus 键帽外观及交换确认／返回，不改变游戏按键。Switch 2 Pro 为独立图标布局。GameInput 4.1 支持可识别的设备及其实际暴露的命名扩展按键，XInput 仍作为常规回退；实体扩展键及多手柄验收待完成。手柄可使用同一宿主内的屏幕编辑器录入预设名称、反馈报告及路径；键鼠仍使用原生输入法及文件对话框。非 XInput 原生手柄路线仍待兼容性验证。


![手柄布局工程预览](images/releases/v3.0.0/expanded/controller-layouts-preview.png)

- **运行监视器：** 新安装默认 F10，已保存的自定义快捷键保持不变。游戏时默认被动显示。在通用页选择精简、紧凑、详情或趋势。精简默认显示帧率、实际补帧倍率、延迟（PCL）、1% Low、P99 实显帧时间及可用的实测整卡功耗，正常宽度下两行三列。通过**编辑监视器布局**选择指标、拖动卡片或边缘、修改或隐藏名称，并调整窗口位置、尺寸及透明度。手柄聚焦卡片时按 X 调整大小、Y 移动（其他布局对应物理按键），用配置的确认／返回键提交或取消。保存命名布局可跨游戏选择；恢复默认布局只重置卡片，不改变渲染设置。精简模式的 NR/SR/FG 图标表示实际状态（绿勾：已确认运行，灰横：已关闭，问号：待确认，黄三角：需关注，红叉：失败）；具体原因见诊断页。概览显示帧率、已观测补帧倍率和**延迟（PCL）**，帧率提示注明实际计量来源；基础帧率可在其他监视器布局中查看，也可加入自定义卡片。概览顶部文字链接同时显示有效的键盘和手柄绑定。鼠标悬停指标或手柄聚焦该链接可查看各自口径。— 表示无有效读数。PCL 合计游戏输入到模拟及模拟到系统显示的平均时间，不含显示器面板响应；Reflex／XeLL 实际模式在帧生成页另外显示。私有 Streamline 送显默认 Reflex On，可选 Boost，保留游戏自身的模式。


![实际独立 F10](images/releases/v3.0.0/expanded/monitor-f10-en.webp)

![自定义监视器布局工程预览](images/releases/v3.0.0/expanded/monitor-diy-edit-wide.png)

- **全屏：** 新安装默认自动，仅将检测到的独占全屏转换为无边框；普通窗口和已经无边框的游戏保持原状。仍可选择跟随游戏或强制无边框，旧版明确保存的选择不变。旧 OpenGL 游戏从独占热切到自动可能已恢复无边框并保留原游戏画面；若当前 OpenGL 上下文为交换型像素格式，要重启游戏或等游戏正常重建上下文，才可启用 Carrier 的复制型送显路线。
- **图层查看：** 在诊断选择 NR、SR 或 FG，再选择深度、运动、矢量检查或全部。「运动」显示所选功能实际使用的运动矢量；如果用的是光流估算，这里全屏显示的就是那份光流，不会为预览再算一遍。NR 以第一个逻辑 Pass 为参考，输出预览绑定该 Pass 的实际预览资源；未绑定消费者时，界面标记当前会话中最近的记录，不将其标作当前帧输入。深度暖色为近、冷色为远，条纹为缺失；运动颜色和亮度表示方向和大小。矢量检查在获得匹配的连续颜色画面时对比当前帧和上一帧。仅使用颜色的模型没有 M/D 输入。展开**实际输入详情**可核对来源、尺寸、缩放、Jitter；选择关闭停止诊断图层。

新版设置中心、手柄交互、自动全屏和图层查看已随 v3.0.0 正式发布，已在实机核验双宿主菜单、虚拟 XInput 手柄交互及游戏归还、实际原生／重建／光流图层和同条件 4K120 显示帧时间。实体手柄、人工视觉、部分送显路径及直接 UI GPU 计时仍待验。已发布的 v2.3.0 请仍参照下文对应菜单及全屏选项。

<a id="zh-start"></a>
### 快速上手

1. 按 **Ctrl+F12** 或手柄 **Menu+View** 打开 Nexus，使用**概览**的神经渲染开关。按 **F6** 对比 NR 开关效果。
2. 全新安装默认使用**均衡：Present、B 模型、1 层**。兼容 DirectX 和 Vulkan 路径均为 67%；已有设置保留。先查看选中的方案和实际参数，直接比较画面。需要手动排查时，再保存当前方案并改用 **1 层、Auto 模型、超分后**（v2.3.0 中为 **Upscaled**），保留外观和高级兼容默认值；这条排查路径需要兼容的 DLSS SR 或 DLAA 输出。
3. 回到正常游玩画面，查看顶部状态；若提示等待、缺少运行时或资源，点击状态进入**诊断**，按提示处理。
4. 比较同一场景的静止和移动画面。想改变生成风格，调整**模型风格**；想控制生成后的亮暗、颜色和细节，开启**调整 NR 的外观**。
5. 将喜欢的配置存入**自定义方案**；打开运行监视器，边玩边看 NR GPU 开销。

v2.3.0 现代布局有**画质、叠层、补帧、诊断、高级**五个页签，经典布局可找同名分区。**管理方案**从画质页打开。全部展开／收起作用于本页或当前 Pass 的高级分组。一般参数会自动保存。更换模型、层数、位置或尺寸后，等画面稳定再比较。

**v3.0.0：** 六个页签为**概览**（全局预设与快捷启停）、**神经渲染**（唯一的 Pass 编辑器）、**超分**（DLSS SR/DLAA 与 RTX VSR）、**帧生成**（补帧与低延迟）、**通用**（场景数据、Auto HDR、全屏、驱动配置、界面及更新）和**诊断**（运行回执与反馈）。帧生成页的驱动快捷入口可跳转通用并返回。本页恢复默认保留已保存的预设槽；全屏及源端偏好仍可逐项恢复。

<a id="zh-game-preset"></a>
#### 选择一套全链路方案

**v3.0.0。** 打开**概览 → 全链路方案**，也可点击任一现代页面右上角的当前方案直接切换。建议先试**均衡**，想降低 NR 开销时选**轻量**。兼容的新安装在没有现有设置时采用均衡。升级保留已有设置，也保留玩家关闭的功能。

| 方案 | NR 模型／工作比例 | NR 风格 | DLSS 超分建议 | FG 首选 |
|---|---|---|---|---|
| **轻量** | B 单层，超分前 75% | 默认 | 均衡 | XeSS-FG |
| **均衡** | B 单层，呈现 67% | 默认 | 画质 | XeSS-FG |
| **极致** | A+B 双层，呈现各 100% | 电影感＋默认 | 画质 | XeSS-FG |
| **自定义 1–3** | 逐层自定义 | 自定义 | 自定义 | 自定义 |

| 共通规则 | 策略 |
|---|---|
| 轻量方案 | 超分前未实际交付有效结果时，在支持的路径回退至呈现 50%，避免同帧重复 NR。 |
| DLSS 超分 | 手动值或游戏有效渲染比例优先，表中档位仅为建议。推荐模型：DLAA／画质／均衡 K，性能 M，超高性能 L。 |
| 补帧 | 优先保留有效原生补帧；独立补帧首选 XeSS-FG，支持时使用动态倍率，否则按能力使用 3× 或 2×。 |
| 场景数据 | 有效原生数据 → Scene Feed → 光流等估算兜底，运动与深度独立选择。 |
| 官方方案 | 请求 NR、SR、FG、Scene Feed 及自动 HUD 保护。 |

手选 VFG 时，轻量／均衡／极致分别建议中／中／高模型。极致两层角色保护参数为 0.80／0.50。百分比仅指 NR 工作尺寸。额外时域稳定和 NR 自适应分辨率默认关闭；支持时优先 Streamline，按 **F10** 在[运行监视器](#zh-capture)核对实际路径。

可以用**自定义 1–3**[保存自己的搭配](#zh-presets)。每层 NR 可独立选择支持的超分前、超分后或呈现。手动指定轻量方案的位置、层数或工作尺寸后，可恢复该槽官方默认值，重新启用自动安排。显示、HDR、RTX VSR、目标帧率、限帧、语言和快捷键独立保留。

<a id="zh-scenarios"></a>
#### 从你的目标开始

| 想做什么 | 从哪里开始 |
| --- | --- |
| 混搭两种独立外观 | 按[两层实例](#zh-two-pass-example)分别设置模型、外观和结果。 |
| 降低 NR 开销 | 先减少层数，再比较[工作分辨率](#zh-resolution)；使用 [GPU A/B](#zh-gpu-ab)。 |
| 保留并切换喜欢的设置 | 创建[自定义方案](#zh-presets)，需要分享时导出文件或复制分享文本。 |
| 将 FSR／XeSS 换成 DLSS，或调整原生 DLSS | [开启DLSS 超分](#zh-unified-sr)。 |
| 给没有自带超分的游戏放大画面，或在原分辨率下去模糊 | [设置 NVIDIA RTX VSR](#zh-video-sr)。 |
| 将 SDR 转为 HDR | [设置 SDR 转 HDR](#zh-sdr-hdr)。 |
| 给没有启用补帧的游戏加补帧 | [开启独立帧生成](#zh-estimated-guides-and-fg)。 |
| 在当前输出分辨率平滑边缘 | [使用 Nexus DLAA](#zh-estimated-guides-and-fg)。 |
| 沿用游戏或其他工具的补帧 | 保留原有设置，在[诊断](#zh-diagnostics)查看 NR 路径和补帧状态。 |
| 游戏没有可用的运动矢量或深度，仍想使用 NR | [选择「呈现」并检查可用输入](#zh-estimated-guides-and-fg)。 |
| 画面过暗、过艳或有光晕 | 调[结果编辑](#zh-results)的压暗、颜色、限制或光晕抑制。 |
| 调乱后重新开始 | 使用[恢复默认](#zh-reset)，再逐项启用需要的效果。 |

<a id="zh-unified-sr"></a>
#### 选择 DLSS 超分或 DLAA 并确认生效位置

按[相应版本的安装说明](#zh-install)放好配套文件，v3.0.0 打开**超分 → DLSS 超分**；v2.3.0 打开**画质 → 处理与兼容性 → 统一 DLSS 超分**。NR 可以保持关闭。v2.3.0 的超分默认关闭。v3.0.0 用这一个开关管理下表三类路径，包括 DLAA。已在用游戏超分时，保留游戏里的超分设置。

| 可用入口 | 操作 | 如何判断实际效果 |
| --- | --- | --- |
| 游戏或[模组](COMMUNITY_UPSCALERS.md#简体中文)提供 DLSS、FSR 或 XeSS | 保留游戏内超分选项。Nexus 可复用 DLSS 或替换兼容的 FSR／XeSS 调用。 | 核对成功调用及游戏输入 → 输出。确认游戏内超分已生效时，Nexus 不再于呈现阶段追加时域处理。 |
| DX12 内嵌 FSR 2，实验性 | 在游戏中开启 FSR 2，保持[场景感知](#zh-scene-feed)开启。用游戏内的画质档位调节渲染分辨率。 | 即使游戏没有单独的 FSR 2 DLL，Nexus 也可以取得游戏运动与深度。开启 DLSS 超分后，DLSS 评估成功才会在游戏后处理前替换 FSR 2 的最终输出，否则保留游戏原有输出。 |
| 已验证的 DX11 TAA 阶段，实验性 | 保持[场景感知](#zh-scene-feed)开启。v3.0.0 可将《迷失》（Stray）的游戏渲染比例保持在 100%，在 Nexus 手动指定 67%，进档后查看**实际渲染比例**。也可直接在游戏中调整比例。 | 场景和输出等尺寸时为引擎内 DLAA。场景较小时可做游戏内超分。渲染阶段或输入无法确认时，保留游戏原有 TAA。 |
| 只有最终画面 | 支持的路径在输入与输出尺寸相同时可用 DLAA。[Bridge](#zh-bridge-preview) 需关闭 VSR。要放大画面，游戏的宽和高都要小于输出。 | 呈现阶段按实际尺寸处理画面。无法分离界面时，HUD 也会一起处理。此步骤无法降低游戏的内部渲染分辨率。 |

```mermaid
flowchart TD
  A{"游戏或模组已为当前画面输出超分或 DLAA 结果？"} -->|是| B["使用游戏或兼容替换的结果"]
  A -->|否| C{"场景感知已成功接管并输出游戏内 DLAA 或超分结果？"}
  C -->|是| D["保留游戏后处理前的结果"]
  C -->|否| E{"设置和实际尺寸允许在呈现阶段处理？"}
  E -->|是| F["根据可用输出尺寸在呈现阶段执行 DLAA 或超分"]
  E -->|否| G["保留游戏原有画面"]
```
**游戏保留原有 TAA 时**，呈现阶段仍可执行 DLAA 或超分。关闭场景感知会停止阶段识别与接管，游戏和模组直接调用的超分仍可工作。Bridge 按实际输入和输出尺寸处理。如只想使用游戏自带的抗锯齿，请关闭DLSS 超分。

**进入游戏核对结果。** 对照接入路径、实际尺寸和所选设置。若不一致，先查看状态或回退原因，再调整比例。[RTX VSR](#zh-video-sr) 独立开关，同一输出由 VSR 优先处理。[NR 工作分辨率](#zh-resolution)独立调节 NR 开销。

**在 v3.0.0 中选择渲染尺寸**

- 先用**跟随游戏**或**自动**。看到**自动 · 画质**，表示方案建议的画质档已获接受。出现**渲染分辨率**时，展开后选画质档，或拖动**自定义比例**到精确百分比。最后一次操作替换当前尺寸请求，旧版分档值仍保留。游戏缓存了查询结果时，可在游戏里重新选择超分或重启。
- 游戏自行控制尺寸时，**实际渲染比例**只读。使用 [Bridge](#zh-bridge-preview) 时，若比例只读，请在游戏里调整源分辨率。动态分辨率要看游玩时的两个百分比，分别是输入宽、高与对应输出尺寸之比。例如 1920×1080 → 3840×2160 的两轴均为 50%。
- **上次调用渲染比例**只供查看。输入和输出尺寸来自上次成功的 DLSS 超分调用，尚未确认该次输出对应当前窗口。
- **手动指定**显示已保存的请求，实测比例请看**实际渲染比例**。**等待首个有效帧**表示尺寸尚未确认，**等待运动与深度**表示所需输入尚未就绪。尺寸不匹配时，游戏可能继续使用自己的 TAA。

**实验性引擎控制。** 有些游戏会先按原尺寸运行，等 Nexus 确认游戏内接入路径。请在关卡中查看实际尺寸。支持的原生 DX11 路径显式选择较低渲染比例时，可能需要重启游戏才能接入独立输出；100% DLAA 冷启动不需要该输出。低分辨率场景一直未能交给超分时，Nexus 会重新请求原尺寸。关闭场景感知也会交还尺寸控制权。《森林》在 4K 输出、2560 × 1440 内部渲染的实测中，菜单点击位置与屏幕光标一致，退出后保留原显示设置。

**核对模型反馈**

| 设置或状态 | 查看方法 |
| --- | --- |
| **DLSS 超分模型 → 推荐** | DLAA、画质、均衡及其他支持的档位用 K，性能用 M，超级性能用 L。没有可靠的档位信息时，可参考稳定的实际比例。 |
| **自动**或 **J／K／L／M** | 自动保留原有模型选择。选字母表示请求该模型。在 RTX 20／30 系显卡上，M 和 L 的开销可能更高。 |
| **上次超分**与**创建时的设置** | 核对来源、实际尺寸和提交的档位与模型。标注上次调用时，显示的是最近一次评估，可以早于当前送显。 |
| **NGX 报告的预设**与**驱动已覆盖** | NGX 可报告某个实例的模型。驱动报告针对整个游戏进程，可能覆盖请求。缺少实例回执时，实际模型仍未确认。 |
| **DLSS 光线重建** | 这条路径使用独立模型。《巫师 3》开启光线重建时，可能只看到成功的光线重建调用。 |

![DLSS 超分设置和模型反馈](images/ui/dlss-sr-zh.webp)

- **DLSS 超分版本**显示上次成功执行超分时使用的运行库版本。接管 FSR／XeSS 或在呈现阶段运行 DLAA 时，Nexus 自行初始化 NGX 会优先在 `NR-Nexus/` 中查找。游戏已初始化 NGX 时可能沿用游戏的运行库，NVIDIA 驱动也可能优先使用在线更新（OTA）的版本。显示**未报告**表示 Nexus 无法确认实际运行版本。

**FSR 2 兼容范围。** 支持独立版 FSR 2.0、2.1 和 2.2 已适配的公开 DX11、DX12 接口。v1.4.1 移除了虚幻引擎专用的 DX11 接法。《女鬼桥：开魂路》要用 DLSS 替换 FSR 2，请选 DX12。

**游戏实际采用的渲染分辨率。** 以下实测均保持 3840×2160 输出。表中的 DX12 场景使用新的比例设置验证，Vulkan 和 DX11 列出此前开发版实测的建议尺寸采纳情况。

| 游戏与接口 | 开启DLSS 超分后的效果 |
| --- | --- |
| 《巫师 3》DX12 | 游戏内选 XeSS 平衡档，只把平衡调至 66.67%，DLSS 实际输入从 1920×1080 变为 2560×1440。原生 DLSS 平衡档设为 50% 时输入 1920×1080，开启 66.67% 的统一比例后为 2560×1440。 |
| 《女鬼桥：开魂路》DX12 | 只把 FSR 2 画质档设为 50%，输入从 2560×1440 改为 1920×1080。DLSS、NR 和独立 XeSS-FG 同时运行。 |
| 《博德之门 3》Vulkan | 性能档将原生 DLSS 的输入从 2560×1440 改为 1920×1080。游戏内选择 XeSS 时，DLSS 接管超分，但请求画质档后游戏仍以 1280×720 渲染。 |
| 《Luto》DX12 | 标题场景的原生 DLSS 默认输入 2562×1441。把画质档设为 50% 或 75% 时，实际输入分别为 1920×1080 和 2880×1620。游戏内选 FidelityFX Upscale 时，DLSS 接管了超分，但游戏收到 50% 的建议后仍以 2560×1440 渲染。 |
| 使用 Luma 的《迷失》DX11 | DLSS 接管了 FSR 3.1.2 超分。请求性能档后，这条路径和原生 DLSS 均收到完整的 4K 输入。 |

Nexus 适配了 DX11 下特定的 FSR 3.1.2 和 3.1.4 SDK 接口。Vulkan 下的 FidelityFX Upscale 和独立版 FSR 2 仍待游戏实测。DX11 暂不支持接管 XeSS。

游戏启动期间、遇到未适配的变体或缺少深度等必要输入时，游戏可继续使用原超分。光线重建和补帧各有独立设置。

<a id="zh-video-sr"></a>
#### 用 RTX VSR 放大游戏最终画面或去模糊

**默认关闭。** 官方主包已附带 NVIDIA RTX 视频超分辨率（VSR）。在兼容的 RTX 显卡上可单独使用 VSR，无需 NR、DLSS 超分、补帧或光流估算。VSR 会处理最终画面，包括文字、菜单和游戏 HUD。

1. 核对 [VSR 可选组件](#zh-install)，打开**超分 → NVIDIA RTX VSR**。
2. 选择**适配窗口或全屏**，按原宽高比放大画面。窗口或屏幕的宽和高都要大于游戏输出尺寸，否则 VSR 会在原分辨率下去模糊。选择**仅去模糊**则始终保持原分辨率。
3. 要实现 **1920×1080 → 3840×2160**，在游戏里选择 1080p，并使用 4K 窗口或屏幕。开启 VSR 或切换输出模式后重启游戏，在 **VSR 输出**查看实际尺寸。有些游戏降低内部渲染比例后仍输出 4K，这时 VSR 处理的就是 **4K → 4K**。

**Vulkan 窗口（实验性）。** 如果游戏仍输出 4K，可在**适配窗口或全屏**下调整 **Vulkan 输入比例**。默认 **100%** 保留游戏的选择，**50%** 则为 4K 窗口请求 1080p 画面。重启后查看实际尺寸。要减少游戏本身的渲染开销，游戏内的分辨率也要设为 1080p。这个选项会影响完整画面，文字和 HUD 可能损失细节。若游戏忽略请求或菜单点击错位，请恢复 **100%**。

![Vulkan 输入比例为 50%，VSR 在两层 Present NR 之间将 1080p 放大到 4K](images/ui/video-sr-zh.webp)

以下选项可在游戏中随时调整。

| 选项 | 调整建议 |
| --- | --- |
| **VSR 画质** | 默认 **2 档**。4K 原分辨率去模糊开销较高。RTX 5090 D 开发候选测试中，2 档／50% 的 4K 去模糊约 2.82 ms，1080p 放大至 4K 约 0.61 ms（不同输入，仅模型耗时）。GPU 余量不足时可先试 **1 档**或关闭去模糊。四档在放大时对应标准超分 1–4，在同分辨率下对应 Deblur 去模糊 12–15。 |
| **VSR 强度** | 默认 **50%**。想让轮廓更清晰可调高。细纹闪烁、文字过锐或颗粒明显时可调低。设为 **0%** 时模型仍会运行。要降低 GPU 负载，请调低 VSR 画质档位。 |
| **VSR 前的 NR 次数** | 将所有 NR 层设为 **Present**。默认 **0** 表示先执行 VSR。以两层为例，选 **1** 时依次运行 NR → VSR → NR，选 **2** 时最后执行 VSR。最多可设为 **4**，保存的值超过实际层数时按当前层数执行。 |

**VSR 输出**会显示 VSR 前后实际执行的 NR 次数。将鼠标悬停在结果上，可查看当前输出已接收的基础帧数。该计数不含生成帧，也不衡量屏幕实际刷新次数。关闭 VSR 可与普通缩放对比。保持关闭并重启游戏，可恢复游戏原有的输出路径。

在 DX11 或 DX12 游戏中使用 NVIDIA 补帧时，可以保留运行监视器和 ReShade 帧率计数器，在监视器中查看实际补帧倍率。这些叠层会与游戏画面一起处理，转动镜头时小字可能闪烁。

部分游戏在独占全屏下放大画面后，菜单点击位置可能与光标错开。可用键盘或手柄操作，或选择**仅去模糊**并重启游戏，保留原始尺寸。

**兼容性。** VSR 可用于 DX11 Bridge、DX12 和通过 DXGI 输出的 Vulkan，具体游戏与补帧组合仍在验证。Vulkan 原生 AMD FSR 补帧会接管输出，无法同时使用 VSR。重启后仍提示未接入时，可先关闭补帧再试。若提示组件不可用，请检查配套文件。VSR 正在准备、暂时繁忙、处理失败或不支持当前格式时，Nexus 会尝试普通缩放。

<a id="zh-sdr-hdr"></a>
#### 将 SDR 游戏转换为 HDR

此功能将游戏最终 SDR 画面转换为 HDR 输出，可独立使用，也可与神经渲染、超分及补帧组合。游戏支持原生 HDR 时，优先使用原生 HDR。

1. 在 Windows 中为游戏实际显示器启用 HDR。对比 Nexus 前，关闭 Windows 自动 HDR、RTX HDR 或 ReShade 逆色调映射等其他 SDR 转 HDR 方案。
2. 打开**通用 → SDR 转 HDR**并选择算法。兼容设备可从 RenoFX + HAnS 起步，偏好较低处理成本则选 RenoFX。 v3.0.0 将 SDR 转 HDR 与 HAnS 强度集中到**通用（General）**页。
3. 首次启用 HDR 后重启游戏。Nexus 根据实际渲染与补帧路径自动选择兼容的 HDR10 或 scRGB。即使最终送显为 HDR10，内部 HDR 处理也可以使用线性浮点画面。
4. 在路径生效后，于 **HDR 输出**查看实际算法、实际送显格式和当前峰值亮度。在同一场景对比开／关，再根据显示器调整高光与参考白。本功能默认关闭。如需查看实际信号，请打开**诊断 → HDR 信号链**。例如，SDR 输入可以经过线性 scRGB 中间图像（RGBA16F），最终仍送显为 HDR10；直接输出时不显示中间图像行。

![SDR 转 HDR 算法、输出状态与亮度设置](images/ui/sdr-hdr-zh.webp)

*界面预览：RenoFX + HAnS 和自动峰值亮度。图中 Windows 峰值为示例数据。*

| 算法 | 适合的场景 |
| --- | --- |
| RenoFX | 基于着色器扩展高光，处理开销相对较低。 |
| RenoFX + HAnS | 突出灯点等局部高光，大面积白墙、雪地更接近 SDR 参考白，通常比 RenoFX 柔和。 |
| NVIDIA TrueHDR | 使用 AI 从 SDR 重建 HDR，需要兼容的 NVIDIA RTX 显卡及运行库；本版使用 TrueHDR 1.2.3.0。准备期间或算法不可用时，Nexus 使用 RenoFX 并显示原因。 |

| 设置 | 默认；范围／用途 |
| --- | --- |
| 亮度来源／峰值亮度 | **自动**（默认）：优先使用 RHI 明确设置的有效峰值，否则读取 Windows 报告的游戏窗口实际所在显示器的有效峰值。两者均不可用时采用 1000 尼特。**自定义**：400–4000 尼特（TrueHDR 上限 2000 尼特）。 |
| SDR 参考白 | 203 尼特；80–400 尼特。先调普通白色及界面亮度，再调高光。 |
| 高光增强 | 100%；0–100%。控制参考白之上的扩展幅度。 |
| HAnS 强度 | 选中 HAnS 后，在**通用 → SDR 转 HDR**中调节。100%（默认）优先提亮局部高光；调低可让大片亮区更亮。0% 时画面与 RenoFX 相同。 |
| 饱和度／对比度 | 各 100%；0–200%。默认是中性起点。 |
| HUD 保护 | 50%；0–100%。限制文字及类似 UI 边缘的增亮，也可能影响相似的场景细节。 |

**RHI 峰值亮度联动：** 在 RHI 选择**自动**并应用亮度设置，Nexus 将跟随游戏实际送显的显示器，RenoDX 和 Luma 则继续使用 RHI 检测到的数值。RHI 手动输入的全局数值或单游戏显示模式的明确设置可覆盖显示器检测值，Nexus 内的**自定义**值始终优先。旧版 RHI 保存的数值无法区分来源，选择一次自动即可恢复跟随显示器。配置上，`NRHdrPeakNits=0` 表示自动选择，`NRHdrRhiPeakNits=0` 清除 RHI 覆盖；Windows 无有效读数时使用 1000 尼特。Windows 报告的有效峰值包含可用的校准信息，实际范围受算法支持约束。Nexus 无需 RHI 即可自动检测游戏显示器。RHI 同步需要支持该配置的版本。

**恢复：** 画面过亮时先降低参考白和高光，也可选择关闭后重启游戏。若已建立 HDR 输出表面，关闭后 SDR 会暂时按所选参考白显示，直至重启。识别到原生 HDR 或外部 HDR 转换器时直接传递，不再次扩展亮度；部分外部滤镜没有明确标记输出，识别不确定时请手动关闭重复转换器，并重启核对实际输出状态。SDR 转 HDR 的设置与神经渲染的 HDR 来源、亮度保护设置相互独立。

实机验证：RTX 5090 D 已测 DX11 HDR10、DX12 HDR10／scRGB 和 Vulkan HDR10。Vulkan 游戏 vkQuake/LibreQuake 关闭补帧时三种算法均已通过，HAnS 搭配 Frayxel-FG 和 Streamline 也已实测 3×。AMD Radeon 集显已在同一游戏验证 RenoFX 和 HAnS。游戏原生 HDR、PumboAutoHDR 的 PQ、《迷失》Luma 的 scRGB 均已验证直通。《女鬼桥》使用外部 RenoDX Upgrade + RenoFX 可分别调节场景与 HUD 亮度；使用这套工具转换时请关闭 Nexus SDR 转 HDR。《赛博朋克 2077》开启游戏自带的 4× DLSS 帧生成时，RenoFX 和 HAnS 对实际送显的每张基础及生成帧分别执行 8 位 SDR 转 HDR10；Nexus 自建补帧则在插值前转换基础帧。该游戏此前 TrueHDR 回退到 RenoFX，启动修正已通过独立测试，尚待游戏复验。NVIDIA TrueHDR、VFG 和 VSR 为专有组件，适用随包提供的原版 NVIDIA 许可条款；详见[第三方声明](../THIRD_PARTY_NOTICES.md)。

<a id="zh-scene-feed"></a>
#### 使用场景感知获取游戏运动与深度

**v3.0.0。** 打开**通用 → 场景数据**。**场景感知（Scene Feed）**默认开启，负责搜索可用游戏资源、重建运动，并允许[接管兼容的 TAA 或内嵌 FSR 2](#zh-unified-sr)。关闭后停止发现和重建，包括 [Bridge 游戏深度](#zh-bridge-preview)采集，释放当前的场景数据，将对应的处理交回游戏。游戏和模组直接提供的输入、颜色传输及受支持的估算仍可用。

![Nexus 自研知识流水线](images/releases/v3.0.0/expanded/knowledge-pipeline-zh.png)

随包 v8 知识库含 294 游戏档案、623 条规则、1,163 个字段、42 份报告。逐字段证据与置信度保留适用范围和不确定性，匹配的校准结果可复用；玩家主动匿名贡献脱敏数据，经审核更新共享知识库。

| 步骤 | Nexus 如何处理 |
| --- | --- |
| 1. 分别检查运动与深度 | 每项都优先用游戏或模组直接提供的当帧有效数据，再用场景感知找到的匹配资源。有些游戏只为部分物体写入运动。显示**已重建**时，Nexus 可能保留了游戏写入的运动，包括明确写入的零运动，再利用相机与深度或连续游戏帧补齐空白区域。 |
| 2. 只补足算法所需的数据 | 缺少运动时可用光流估算，参数在**运动估算器**中调整。已有可用深度会保留，仅当算法允许时才用固定深度平面兜底。只用颜色帧的路径不会额外估算运动或深度。 |
| 3. 检查实际结果 | 进入游玩场景，按[运行监视器快捷键](#zh-capture)查看**场景数据**中各项来源及有效性。沿用旧绑定时可按 **F11**。估算运动尚未就绪时，Nexus 会沿用可用的回退路径或跳过该项处理。 |

同一帧中，NR、超分和补帧使用的数据来源可以不同。改变 NR 的介入点后仍会自动选源。DX11 游戏只提供局部运动时，Nexus 可保留这些像素的运动信息，包括真实静止的像素，再根据可用的场景数据补全空缺。

**再次启动游戏。** 场景感知会记住如何定位和读取游戏数据。匹配到已确认的读法后可直接使用，其他输入继续学习。切换抗锯齿模式等操作可能改变资源布局，需要学习对应读法。随包规则可离线使用。管理器与插件共用规则更新，下次启动游戏时生效，保留本机学习结果。

**查看游戏状态。** 打开**诊断 → 场景感知规则**，查看数据版本、可直接读取的项目和仍在学习的项目。要了解功能实际用了哪些输入，请查看[性能监视器](#zh-capture)。若在游玩时看到**检查游戏设置**，可按提示核对游戏内的选项，例如 TAA。是否调整由你决定。

**贡献游戏成果。** v3.0.0 插件可从**概览**或**诊断**的**你也能让 Nexus 更聪明！**进入；NNM 的**兼容性**也提供同一个跨游戏入口。点击一次**贡献我的游戏成果**，即可提交本机已保存且尚未接收的本次成果。展开详情可查看所含游戏及实测结果，场景感知关闭时的有效结果同样可以贡献。无需选游戏、账号或填写表单。

贡献数据包含游戏版本、显卡和驱动、NR、超分、补帧及场景感知的实测技术成果，不含日志、截图、纹理、文件路径、账号或设备标识。网络服务商会处理连接，私有待审核区不以网络地址标识贡献者。收到回执表示等待审核，不代表规则已发布。待审数据私有保留至处理，不设自动删除期限；只有项目维护者能批准保留或归档事项。接收容量耗尽时，未发送成果保留在本机。成果提交至在线私有待审核区；若服务或网络不可用，未收到回执的成果仍保留在本机。待提交成果可重试、取消或导出，之后的新成果需要另行点击贡献。**手工报告选项**仍保留原 JSON／GitHub 草稿流程。

**分开处理游戏画面和界面。** Nexus 优先使用游戏或模组直接提供的匹配无 HUD 画面。游戏单独绘制界面时，场景感知也可取得叠加前的场景。使用 Bridge 时由游戏端采集，Carrier 直接使用对应画面。无法分离时，游戏仍可正常绘制完整画面。

**原生 HDR 与补帧。** 保持游戏原生 HDR 开启即可。如果所选补帧算法需要 HDR10，Nexus 可在交付时将 scRGB 转成 HDR10，对无 HUD 画面应用相同转换。兼容的格式直接使用，无需开启 **SDR 转 HDR**。

**场景数据**下的两项可选功能默认关闭。建议在同一场景中每次只开启一项做对照。关闭**场景感知**会暂停两项功能，并保留你的选择。

| 设置 | 何时尝试 |
| --- | --- |
| **画面运动分层** | 通过画面重建运动时，如果前景物体与背景运动不同，可开启后转动镜头，观察物体边缘。这会增加一些 GPU 开销。 |
| **检测静止界面元素** | 如果转镜时固定的 HUD 出现拖影，可在支持分离场景和 HUD 的路径下试用，对比准星和菜单的稳定性。 |

| 开发版实测游戏与 API | 游玩时实际使用的数据 |
| --- | --- |
| 《巫师 3》· DX12，原生 DLSS | 开启和关闭 DLSS 帧生成时，Max 的两次处理都使用了游戏运动与深度。 |
| 《生化危机 4 重制版》· DX12，内嵌 FSR 2 | 隔离外部模组，在 4K 无边框模式使用 FSR 2 性能档。开启和关闭 DLSS 超分时，NR 和 XeSS-FG 都使用了游戏运动与深度。DLSS 的实际输入为 1920 × 1080。 |
| 《女鬼桥》· DX12，用 DLSS 替换 FSR 2 | NR 在超分前和呈现阶段都收到了游戏运动与深度。 |
| 《女鬼桥》· DX11，场景感知接管时域上采样 | 从 2954 × 1662 超分到 4K 时，DLSS SR、NR 和 XeSS-FG 都使用了游戏深度和重建运动。走廊采样区域没有物体运动写入，Nexus 用相机运动和深度补齐了这些像素。 |
| 《博德之门 3》· Vulkan，原生 DLSS | 呈现阶段和 Lite 的超分前处理都使用了游戏运动与深度。 |
| 《传送门 2》· 32 位 Bridge | 关闭超分后，两次测试中 NR 和 XeSS-FG 都用到了游戏深度。DX9Ex 关闭 MSAA，运动来自 NVIDIA 光流。Vulkan 开启**场景感知**、使用 4× MSAA，运动由相机和深度重建。 |
| 《正当防卫 2》· 32 位 DX10.1 Bridge | 关闭超分后，采样期间 NR 和 XeSS-FG 全程使用游戏深度，运动来自 NVIDIA 光流或相机重建。基准测试未能正常退出。 |
| 《古墓丽影》（2013）· 32 位 DX11 Bridge | 4K 基准中，无论超分是否开启，NR 和 XeSS-FG 都能使用**场景感知**取得的游戏深度和根据相机重建的运动。1:1 DLAA 也使用了这组输入。原有深度采集也可与 NVIDIA 光流配合。 |
| Xonotic · 32 位 OpenGL Bridge | 早期 OpenGL 采集路径在关闭超分后仍能为 NR 和 XeSS-FG 提供深度。统一开关待实机复验。 |
| 《迷失》· DX11 | 使用 Luma 的 FSR 入口时，NR 使用了游戏运动与深度。场景感知接管后，镜头静止和转动时，4K 引擎内 DLAA、NR 和 XeSS-FG 均使用了重建运动与游戏深度。从 2954 × 1662 超分到 4K 时，DLSS SR、NR 和 XeSS-FG 在补全空白区域时保留了游戏写入的物体运动，包括明确写入的零运动。开启游戏原生 HDR 和**检测静止界面元素**后，XeSS-FG 也收到了独立的 HDR10 无 HUD 画面。 |

上述实测覆盖表中的输入和路径。建议用自己的设置转动视角，检查实际画质。

<a id="zh-estimated-guides-and-fg"></a>
#### 使用估算输入或开启独立帧生成

**v3.0.0。** 游戏没有兼容超分时，NR 可使用**介入点 → 呈现**。想平滑边缘时，开启[DLSS 超分](#zh-unified-sr)。在支持 1:1 的路径上，核对状态是否为 DLAA 及输入与输出尺寸是否相同。NR 和补帧都可以保持关闭。

**v2.3.0。** 按需开启**光流估算**。呈现阶段使用 NR 时选择**深度与运动 → 可选**。没有其他时域超分时，可用 **DLAA（估算运动）**做等尺寸抗锯齿。独立开关适用于这个版本。

**独立补帧**可以在 NR 关闭时工作。v2.3.0 需手动开启。到[补帧页](#zh-frame-generation)核对算法和输出方式，按提示重启。先检查游戏补帧是否已生效，避免重复开启。

### 日常操作

<a id="zh-quality"></a>
#### 画质：模型、位置与外观

![v2.3.0 历史画质页：核心画质与处理设置](images/ui/quality-zh.webp)

*v2.3.0 历史界面示例；v3.0.0 使用神经渲染页。参见[自适应分辨率](#zh-resolution)和[隔帧编辑复用](#zh-edit-reuse)。*

用 **Neural Rendering／F6** 比较关／开。**Auto** 是未应用方案时的基础模型默认值；兼容的 **310.9.16.0** 运行时支持 **A（Legacy）／B（Small FP8）**，可比较两者外观和成本。

v3.0.0 的概览页提供六个全链路方案及 NR 快捷开关。神经渲染页的执行链按层管理模型、介入位置、工作比例、模型风格和结果调整。上图的三组常开区属于 v2.3.0 历史界面。

想先比较 NR 外观，可选**超分后**。想比较较小输入的开销，可试**超分前**。开启光线重建时，NR 仍使用兼容的超分后路径。**呈现**处理最终画面，默认开启**保留 HUD**。HUD 仍受影响时可改用超分后。参见 [v2.3.0 位置名称对照](#zh-present)。

**风格、局部色调、模型结构、人物／皮肤**决定模型生成的外观；**调整 NR 的外观**塑造它生成的结果，两组控件可配合使用。各项默认值见[参数参考](#zh-parameters)。

<a id="zh-frame-generation"></a>
#### 补帧：选择算法、输出方式并查看本局状态

使用独立**补帧**页签，分开显示已保存的设置与当前窗口实际接入的引擎。更换引擎，或窗口创建时未装配补帧而现在开启，需要重启游戏。对应控件会持续提示，改回当前值或新窗口采用设置后才撤下。若游戏或 OptiScaler 已经负责出画，**向外部补帧提供输入**只控制 Nexus 在可用路径上的供帧。**已向外部补帧提交输入**表示 Nexus 已经提交，外部补帧方是否使用、生成画面是否实际显示仍未确认。

**NVIDIA 驱动设置。** 进程内安装时，补帧页修改当前游戏的 NVIDIA 配置，共用此配置的程序也会受影响。**驱动 G-SYNC** 可允许或禁止游戏使用 G-SYNC，请先在显示器上启用该功能。**驱动垂直同步**可选继承全局、由应用程序控制、强制关闭、强制开启或快速同步。其他引擎可用**驱动帧率限制**设置当前游戏的上限。

使用 **Bridge** 时，在**驱动配置**中选择**游戏进程 PID** 修改原游戏，或选择**送显进程 PID** 修改 Carrier。垂直同步和帧率限制在重启后生效，适用于同一可执行文件路径的所有实例。选**继承全局**可恢复继承。共用配置或归属不明确时只读。**VRR 策略**依次显示驱动的模式、覆盖、请求和状态值，实际 VRR 请在显示器上核对。Reflex 控制作用于 Streamline 输出，只有进程内安装才会自动接管驱动限帧。

**自动垂直同步**。使用 **NVIDIA Streamline** 输出时，驱动的**由应用程序控制**在**驱动垂直同步**中显示为**默认开启**。只要 Streamline 支持，游戏内关掉垂直同步后 Nexus 也会请求开启。要关闭，请选**强制关闭**并重启游戏。驱动强制设置优先。仅打开此页面不会改写驱动配置。

**Streamline 帧率上限。** 垂直同步与 G-SYNC 同时生效时，Reflex 自动限至略低于刷新率（如 120 Hz 约 116 FPS）。需要其他上限时，选择 VRR 预设或**自定义**（20–1000 FPS）。固定倍率和动态倍率共用限帧方式。

| 版本 | 限帧操作 |
| --- | --- |
| v2.2.0 | Nexus 的 Streamline 输出生效后，自动将当前游戏的驱动限帧迁移至 Reflex，保留较低的现有上限。补帧页提示驱动限帧已变更时，重启游戏生效。其他程序后来更改驱动配置时，先确认再重新接管；共享配置需要确认。卸载前或需要返回手动驱动设置时，选**停止接管并恢复驱动限帧**。旧 Streamline 输出仍在运行时，Nexus 保留 Reflex 限帧，直至重启后驱动限帧生效；旧输出停止后仍持续提示重启。若希望保留当前驱动设置，选**保留当前驱动限帧并停止接管**。 |
| v2.1.0 | 选择 **NVIDIA Reflex**（默认）或 **NVIDIA 驱动**。要移除现有驱动限帧，选**关闭驱动限帧**并重启。 |

**关闭**只撤销 Reflex 额外上限，自动 VRR 限帧和低延迟功能仍可用。退出自动接管后，**继承全局**恢复驱动继承。游戏自身或启动时已有的较低上限，仍持续到设置变更或重启。

**菜单和预渲染过场。** 在兼容的呈现路径中，独立补帧可用估算光流处理菜单和预渲染过场。《Mafia: Definitive Edition》的菜单和预渲染过场已实测可补帧；可打开运行监视器查看当前场景的补帧状态。

**核对 HDR 亮度。** 使用 **Lilium's HDR analysis**（`lilium__hdr_and_sdr_analysis.fx`，属于 RHI 的 **Lilium HDR Shaders** 特效包）。把它放在 [Present NR](#zh-present) 和亮度、黑位调整之后，可以测量这些处理叠加后的结果。要看 NR 的输入，把仪表移到 **NR Nexus** 正上方，此时 NR 也可能处理仪表文字。Lilium 测的是 ReShade 特效列表中该位置的画面。例如《迷失》在这张列表**之后**才由 Nexus 转换 HDR；即便显示器收到 HDR10，Lilium 正常也会显示 SDR（Gamma 2.2）。在**诊断 → HDR 信号链**核对最终输出格式；要测输出像素亮度，请使用保留线性 scRGB 或 HDR10 的桌面 HDR 采集。手动更改 Lilium 色彩空间不会改变测量位置。

**v3.0.0。** [官方方案](#zh-game-preset)开启补帧并首选 XeSS-FG。没有特殊适配需要时，补帧入口保留**自动**。在[场景数据](#zh-scene-feed)中单独核对各功能实际使用的运动和深度。

| 步骤 | 操作 |
| --- | --- |
| 启动时选择入口 | **自动**可沿用已工作的游戏补帧路径，或使用 Nexus 独立补帧。需要指定时，展开**补帧 → 补帧输入（高级）**，选择 **Nexus FG** 或检测到的游戏协议并重启。已有手动选择会保留。 |
| 算法 → 输出方式 → 倍率 | 如果没有手选算法，首次启用时可查看推荐。先选如何生成中间帧，再选如何排帧、生成多少帧。按当前路径的提示重启。 |
| 进入游戏确认 | 打开**查看本窗补帧诊断**，核对实际入口、算法、输出方式和实测帧率。游戏补帧和 Nexus 补帧不会叠加。 |

场景数据变化不会触发逐帧切换算法、推理后端、SDK 或重建交换链。支持运行中调整的选项仍可手动更改，待确认的选择也会保留。

**v2.3.0** 默认选中 Nexus FG 输入和 XeSS-FG。页首「帧生成」开关旁会显示当前绑定的快捷键。选好算法即可使用推荐的输出方式，也可以直接在算法下方改选。Nexus 会保留所选算法，同时检测可用的输出方式。重启后展开「查看本窗补帧诊断」，即可看到实际输出方式和实测帧率。补帧页保留设置，并直接提示需要重启、所选设置不受支持等操作反馈。要查看当前 Streamline 帧组倍率、待确认状态、1× 限帧警告或 Reflex 限帧被拒绝，请打开顶级「诊断」页。兼容时优先推荐 Streamline；手动指定的方式即使暂不可用也会保留。

| 补帧算法 | 输出方式 | 适用场景 |
| --- | --- | --- |
| NVIDIA VFG | NVIDIA Streamline 或 Nexus | 都只需要颜色帧。兼容的 DirectX 窗口需要软件 Auto、7×–8× 或 FP16 scRGB 时，选择 Nexus。 |
| XeSS-FG | NVIDIA Streamline、Intel SDK 或 Nexus | Streamline 按会话报告的倍率范围工作。独立路径固定 2× 由 Nexus 排帧；支持的 3×–6× 遵循高倍率输出偏好。本机 RTX 5090 D 独立 Carrier 路径的未修改原厂 Intel SDK 拒绝 3×（−4）；可选择兼容的 Nexus 或 Streamline 输出。 |
| DLSS-G | NVIDIA Streamline | 支持的设备可选固定 2×–6×；原生动态还需当前会话支持。 |
| Frayxel-FG | NVIDIA Streamline | 纯颜色帧光流补帧，三个画质档位，不需要游戏的运动与深度数据。 |
| AMD FSR FG | AMD FSR | 在兼容输入上以固定 2× 补帧。 |

![选择 NVIDIA VFG 后，可直接在算法下方选择 NVIDIA Streamline 或 Nexus 排帧。](images/ui/fg-route-zh.webp)

**使用 Streamline 输出 NVIDIA VFG。** 在兼容的 DX11 Bridge、DX12 或 Vulkan 窗口，关闭游戏自身补帧，输入选择 **Nexus FG**，算法选择 **NVIDIA VFG**，输出方式选择 **NVIDIA Streamline**。开启补帧并重启。游戏内可调倍率取决于当前输出能力。

VFG 无需额外估算运动或深度，两种输出方式共用 VFG 画质选项。旧版 RHI 的「NVIDIA VFG」是 Nexus 软件排帧；「NVIDIA DLSS MFG」中的 VFG 模型是 Streamline 排帧。两者不会相互替换，选软件 VFG 时保留 7×、8× 和 Auto 设置。

**Frayxel-FG。** 在「补帧算法」中选 **Frayxel-FG**，选好画质、开启补帧并重启游戏。建议先用**标准**，补帧耗时较高时再试**平衡**或**性能**；更换档位后重启生效。Frayxel-FG 只用两张连续颜色帧，无需额外估算运动或深度。若交互提示或菜单文字出现拖影，可在游戏中即时开启 **增强 HUD 保护**。关闭时仍保留 Frayxel-FG 原有保护。默认关闭增强保护以优先保证性能，保留已有玩家设置；0.9.1 SDK 新增上游 SDR 画面边缘重建改进；SDR 标准档与平衡档在关闭增强时也改进了固定 HUD 轮廓的拖影。两种选择下，真实独立的 Nexus/ReShade 宿主叠层均与运动估计分离。玩家已实机确认独立 SDK 改善《迷失》提示图标，且《四海兄弟：最终版》所反馈的菜单拖影已经消失。

![Frayxel-FG 在迷失和四海兄弟最终版的 HUD 保护对照](images/releases/v2.2.0/frayxel-hud-quality.png)

*4K，RTX 5090 D，独立开发证据：《迷失》同源对照与《四海兄弟》分别实录的菜单测试，后者并非同输入 A/B；最终十个菜单插帧相位的文字轮廓外鬼影像素均为零。*

![不同画质与倍率下 Frayxel-FG 增强 HUD 保护的 GPU 耗时](images/releases/v2.2.0/frayxel-hud-gpu-cost.png)

*完整插帧批次 GPU 耗时中位数，每项 20 组样本，4K SDR、RTX 5090 D，不含送显及 CPU 等待。增强保护增加 GPU 开销。[公开证据与上游贡献](https://github.com/shiquc/Frayxel-Frame-Generation/pull/1#issuecomment-8070373319)。*

| 图形 API | 补帧输入 | RTX 5090 D 的 4K HDR 实测 |
|---|---|---|
| DX11 Bridge | Nexus FG | 《迷失》固定 3×、原生动态 2×。 |
| DX12 | Nexus FG 或兼容的游戏原生输入 | 《巫师3》原生 DLSS-G：固定 2×–6×、原生动态 3×/4×；原生 XeSS-FG、FSR FG：固定 3×。《如龙8》原生 FSR 3.0 FG：固定 3×。 |
| Vulkan Bridge | Nexus FG | 《博德之门3》固定 3×；双 Pass NR 场景下，原生动态在仅基础帧和完整 2× 帧组之间切换。 |

送显方式为 **NVIDIA Streamline**。兼容的原生 DLSS-G 输入沿用游戏自己的送显会话，其他受支持输入使用 Nexus 会话。可选倍率取决于当前会话和显卡。本版采用上游 Frayxel 0.8.3 GPU 着色器实现，[CUDA/Tensor Core 实验](../tests/frayxel-cuda-full.md) 的完整生成耗时更高。RTX 20/30/40 系列及混合显卡配置待实机验证。参见 [0.8.3 画质与性能实测](../tests/frayxel-083-update.md) 与 [HUD 改进及验证](../tests/frayxel-hud.md)。

**想反馈实测结果？** 请写明游戏与 API、显卡和驱动、补帧输入、固定倍率或动态上限，以及同场景的实显帧率和基础帧率。方便的话，附上 Nexus 诊断报告和一小段先静止、再转镜的 FrameView 记录。

**动态多帧生成。** 使用兼容设备的 **NVIDIA Streamline** 输出时，在**补帧倍率**中选择**自动**。新配置默认使用原生动态倍率、自动目标及自动上限，原固定档和玩家明确设置会保留。Streamline 和驱动为 DLSS-G、XeSS-FG、NVIDIA VFG、Frayxel-FG 选档。支持的路径可在游戏中切回固定档。参见 [v2.0.0 切档及延迟实测](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v2.0.0#user-content-nr-nexus-v2.0.0-zh)。

- **动态多帧生成**默认以当前显示器刷新率为目标。可在 NVIDIA App 或 RHI 中另设目标。垂直同步生效时，Streamline 会忽略自定义动态目标，改用接近刷新率的目标。帧率上限单独限制输出。
- **动态多帧生成倍率上限**可在支持时收紧最高倍率。驱动可以只送出基础帧。切换时，少数组可能短暂超过新上限。部分 Vulkan 游戏只在启动时读取上限，调整后若未生效，请重启游戏。
- 监视器优先显示可归属的实测完整显示帧组；缺少实显帧组时，也可报告最近确认的驱动提交帧组，并标明数据来源。提示会标明读数来源，包括回退到 Streamline 的情况。**查看本窗补帧诊断**可同时显示两种读数；顶级**诊断**页显示当前帧组的模型及待确认状态。驱动异步提交，两者可能相隔一组。**仅基础帧**即 1×。提交后，显示环节仍可能丢帧。
- NVIDIA App 或 RHI 的驱动覆盖在选回固定档后仍可能生效。要交回 Nexus 控制，请清除该覆盖并重启游戏。默认自动且原生动态不支持时，采用同一输出的兼容固定档（通常3×或2×）；玩家明确选择的倍率意图会保留。

使用动态倍率时，匹配屏幕的 Reflex 预设会交给 VRR 自动限帧。更低的上限可能使倍率停在 1×，达不到目标帧率。请查看补帧页的**本局限帧设置**与持续显示的驱动接管状态；顶级**诊断**页显示实际倍率及 Reflex 限帧被拒绝的提示。

开启垂直同步但未启用 VRR 时，即使 Reflex 设了更低的上限，实际帧率仍可能跟随刷新率。请对照**本局限帧设置**和**输出实显帧率**。

**NVIDIA Reflex 与输入延迟。** 选择 **Nexus FG** 并使用内置 Streamline 输出时，即使游戏没有自带的 Reflex 选项，Nexus 也可以使用 Reflex。若游戏在独立线程上读取 Windows 输入，Nexus 可利用渲染本来就要等待的时间，自动让游戏稍晚采样。独立 NVIDIA VFG 也可利用排帧时已有的等待进行这项调整。由游戏控制 Streamline 输出时，保留游戏的 Reflex 调度。由 Nexus 接管输出时，等待也交给 Nexus，游戏和 Nexus 各自处理延迟探针。请避免同时开启其他 Reflex 注入工具或叠加多处限帧。

在兼容游戏中，可通过 NVIDIA **Alt+R** 叠层或 FrameView 查看 PC 延迟估计值。Nexus 可以根据几次间隔开的镜头移动校准输入对应的帧。根据模型和可用数据，Nexus 会参考运动矢量，或对比相邻游戏帧中一小块画面的变化。即使转镜响应更快，校准后的读数也可能增加一个基础帧的时间。插帧可能早于对应的游戏帧显示。游戏和 Nexus 同时报告延迟时，统计工具可能混用两边的样本。读数缺失或显示 0 毫秒时，工具没有可用样本。比较转镜响应时，请保持场景、基础帧率和输出帧率相同。

**v2.3.0 推荐起步设置**

以下三种设置都使用 **NVIDIA Streamline** 输出，建议开启**垂直同步**。Nexus 自带的 Streamline 默认启用 Reflex，使用游戏自带的 Streamline 时沿用游戏的 Reflex 设置。Reflex、G-SYNC 和垂直同步同时生效时，帧率通常会自动保持在刷新率以下，无需额外限帧。

1. **游戏没有原生超分。** 查阅[社区超分插件和安装指引](COMMUNITY_UPSCALERS.md#简体中文)，DX11 游戏优先查 Luma。如果有能为该游戏提供 DLSS 的兼容插件，先开启 DLSS，再按下一种方案设置。没有的话，在「画质」开启 **NVIDIA 光流估算**和 **NR**，把「介入点」选成**呈现（Present）**。开启 **NVIDIA RTX VSR** 可放大低分辨率画面；按需选择**仅去模糊**，注意 4K 去模糊开销较高。到「补帧」把「补帧输入」选成 **Nexus FG**，「补帧算法」选 **NVIDIA VFG**，「输出方式」选 **NVIDIA Streamline**。这里的光流供 NR 使用，VFG 本身不需要光流。
2. **游戏有超分，但没有自带补帧。** 游戏使用支持的 FSR 或 XeSS 时，保留游戏里的选项，在 Nexus 开启 **DLSS 超分**。如果已在使用 DLSS，就继续沿用。在「画质」开启 **NR**，把「介入点」选成**呈现（Present）**。到「补帧」把「补帧输入」选成 **Nexus FG**，「补帧算法」选 **XeSS-FG**，「输出方式」选 **NVIDIA Streamline**。
3. **游戏有兼容的原生补帧（DX12）。** 先在游戏内开启补帧。在 Nexus 开启 **NR**，把「介入点」选成**呈现（Present）**。到「补帧」，在「补帧输入」选择与游戏对应的选项（例如 **DLSS-G**），把「补帧算法」选 **XeSS-FG**，「输出方式」选 **NVIDIA Streamline**。直接使用游戏提供的输入，无需光流估算。

在 Nexus 打开「补帧」开关。更改补帧输入、算法、输出方式或 VSR 输出模式后重启游戏，展开「查看本窗补帧诊断」或打开运行监视器，即可检查是否生效。

**使用游戏的原生补帧输入（DX12）。** 输入用于选择游戏补帧协议或 Nexus 独立入口，算法生成插帧，输出方式负责排帧。选择 **Nexus FG** 输入时，关闭游戏自带补帧。

1. 在游戏内开启补帧。v3.0.0 先用**自动**。需要手动设置时，先在**补帧算法**中选 **XeSS-FG** 或 **DLSS-G**，再到**补帧输入**选检测到的对应游戏入口，可选 DLSS-G（Streamline 2）、FSR FG（FidelityFX API）、FSR 3.0 FG（旧版 SDK）或 XeSS-FG。
2. 开启**补帧**、选择**补帧倍率**，重启以应用所选引擎与输入。两边的倍率不叠加。游戏提供有效运动时，Nexus 可直接使用。选择 **NVIDIA Streamline** 输出并接兼容的游戏原生 **DLSS-G** 时，两种算法均可沿用游戏的 Streamline 和由游戏控制的 Reflex。选 DLSS-G 模型会保留游戏原有生成，倍率由 Nexus 控制。选 XeSS-FG 模型时由 Intel 生成插帧。其他已支持输入使用 Nexus 自带的 Streamline 输出。**独立 Intel XeSS-FG** 接 DLSS-G 时，Streamline 保持由游戏使用，Nexus 走其他排帧方式。
3. 查看**本局**显示的实际输入和引擎。如果接管后仍缺少所选算法需要的输入，就只显示基础帧。要换回原来的模式，选择 **Nexus FG**，关闭游戏内补帧并重启。

DX12 下，四种游戏原生输入均已实测 Intel XeSS-FG 3×。DX11 和 Vulkan 仅支持 **Nexus FG** 输入；使用 AMD FSR 或 NVIDIA VFG 引擎时，输入也只能是 **Nexus FG**。

使用 **DLSS-G → Intel XeSS-FG** 时，**用 XeLL 替代 Reflex（实验性）**默认关闭。要体验此选项，请打开它，同时在游戏里开启 NVIDIA Reflex，然后重启游戏。PC 延迟统计照常。《巫师 3》对照实测未观察到延迟下降。XeLL 不使用 Reflex Boost；游戏通过 Reflex 自行限帧时，仍由 Reflex 等待。

**《巫师 3》** 开启游戏自带的 XeSS-FG 后仍无插帧时，先在 Nexus 的**补帧算法**中选 **XeSS-FG**。v3.0.0 需展开**补帧输入（高级）**。如果**补帧输入**中列出了 **XeSS-FG**，选中它，在 Nexus 开启补帧并重启游戏。

**使用游戏的运动矢量和深度。** v3.0.0 在 DirectX 上使用 **XeSS-FG** 或 **AMD FSR FG** 时，可利用与画面匹配的游戏输入。Nexus 分别检查运动和深度，缺少运动时可自动估算。在[场景数据](#zh-scene-feed)中核对实际来源。NVIDIA VFG 使用前后两帧画面，无需运动矢量和深度。

DX12 下，Nexus 会检查哪个场景对应主画面。后处理让来源难以追踪时，可通过比对画面确认，对同一来源短暂复用匹配结果。运动和深度仍须与当前帧对应。

《女鬼桥：开魂路》在 DX12 下已由 DLSS 接管 FSR 2，NR 使用了游戏提供的运动矢量和深度，独立 Intel XeSS-FG（XeMFG）也用这两项输入生成并显示了插帧。在 DX12 的《仙剑奇侠传七》和 DX11 使用 Luma 的《迷失》中，独立 XeSS-FG 也已用游戏的运动矢量和深度生成并显示插帧。

如果没有补帧，请查看**当前窗口**和**运动矢量**。使用 XeSS-FG 时请选窗口或无边框模式，独占全屏时 Nexus 保留基础帧。即使关闭了游戏内补帧，游戏插件仍可能负责出画。例如《巫师 3》的 DLSS-G 插件可能继续占用交换链。请只让一个补帧引擎负责出画。

**补帧输出上限（FPS）**设置基础帧和生成帧的合计上限，适用于独立 AMD FSR、Intel XeSS-FG 和 NVIDIA VFG。选 4× 并填 104 FPS，每秒 26 张游戏基础帧即可供满，游戏自带的限帧可以关闭。AMD FSR 每张基础帧最多补一张。渲染跟不上或插帧晚到时，实际出屏帧率会更低。按 Enter 保存，保存 **0** 可解除 Nexus 限帧。在这里保存数值前，旧 XeLL 上限仍只适用于 XeSS-FG。**本局输出上限**在确认后显示实际限帧方，窗口实测帧率另行显示。

**XeSS-FG 的输出方式。** Streamline 使用 NVIDIA 会话。独立路径在 2× 时由 Nexus 排帧，不覆盖保存的高倍率偏好。NVIDIA 控制面板的游戏限帧独立生效。

独立路径下，3×–6× 可明确选择 **Intel SDK** 或 **Nexus 排帧**。前者要求 SDK 实际送显，拒绝时可能仅有基础帧；后者由 Nexus 调度 Intel 生成的画面。恢复独立路径推荐策略后，优先尝试 SDK，再尝试 Nexus。「当前排帧方」显示最近一组已确认插帧由谁送显。



**补帧倍率**按所选引擎显示。AMD FSR 固定 2×，独立 Intel XeSS-FG 可选 2×–6×，NVIDIA VFG 可选 2×–8×；实际可用档位取决于兼容性。NVIDIA Streamline 按当前算法和会话支持的倍率范围工作。独立 Intel XeSS-FG 在 DX11 Bridge 和 DX12 可在游玩中切换倍率，无需更改补帧输入，自动倍率也能选择 5×、6×。DX11 Bridge 使用 Nexus FG，DX12 也支持上面列出的四种游戏输入。**本局**显示最近确认的输出；切换中可能短暂只显示基础帧，新档被拒绝时可恢复上一个倍率。更换引擎仍需重启。

独立 XeSS-FG 建议开启垂直同步，将驱动或 RTSS 上限设为比刷新率低 3–4 FPS（120 Hz 可先试 116–117 FPS）。

VFG 使用 Nexus 输出时，建议关闭游戏内垂直同步，用「补帧输出上限（FPS）」限制基础帧与插帧的总帧率。设为 0 表示不额外限帧。

运行监视器的补帧栏显示 XeSS-FG 倍率和最近确认的排帧方。使用 VFG 时，当前窗口成功接纳该档第一张插帧后显示生效倍率。新档仍在等待可归属的插帧时显示**待确认**。

**DX11 拷贝排序（实验性）**有独立开关，默认关闭。对启用实验性送显的 DX11 Bridge 独立 XeSS-FG 2×，在关闭游戏垂直同步且旧版 XeLL 上限未启用时，它会调整拷贝排队时机，可减少部分游戏的复制长等待。帧节奏和转镜手感因游戏而异，修改后重启。

**XeSS-FG 送显队列优先级**用于开启异步送显的独立 XeSS-FG 2×。默认**常规**，按游戏保存，重启生效。高优先级不可用时尝试常规；独立队列不可用时沿用原队列。实测《女鬼桥：开魂路》（DX11）的间隔更均匀，《迷失》的间隔波动则增大。

Intel 引擎需要与当前游戏帧匹配的相机和运动输入。仅缺深度时使用固定平面。其他必要输入缺失时，游戏继续显示基础帧。打开 ReShade 菜单或运行监视器时，还需要窗口能提供独立的宿主界面图层。游戏兼容性与 HDR 界面输出仍在验证。

**AMD FSR 帧节奏**调节 Nexus 自有 FSR 的出画时机。Vulkan 可调**帧节奏预留时间**（默认 **0.1 毫秒**，可调 0–1）和**帧节奏波动系数**（默认 **0.1**，可调 0–1）。DX11 和 DX12 另可调**允许混合休眠**（默认关）、**混合忙等**（默认 2 个计时器单位，可调 0–10，启用混合休眠后生效）、**通过栅栏事件等待**（默认关）。FSR 运行中修改，待它停止后应用。关闭再开启，或按窗口要求重启游戏，然后查看是否**已应用于当前窗口**。

运行监视器按取数来源标注帧率。**提交帧率**统计当前呈现链接纳的基础帧和插帧；使用 OptiScaler 等外部 XeFG 时可读取当前 Intel 回报。尚无有效样本时显示横线，有效采样期间未接纳新帧则显示 0。**游戏帧率**反映游戏的 Present 节奏。监视器根据 PresentMon 已归属显示事件统计**显示输出帧率**。三种帧率的区别见[监视器](#zh-diagnostics)。

使用独立 XeSS-FG 时，打开**补帧**页并取得足够的 Windows 显示反馈后，可以查看**实显帧间隔**。P50 和 P95 根据基础帧和插帧的相邻出屏时间计算。

高倍率下若觉得操作迟缓，可保持输出帧率上限不变，试着调低倍率。只要显卡能渲染更多基础帧，游戏就有更多机会响应输入。

<a id="zh-nvidia-vfg"></a>
##### NVIDIA VFG

独立 NVIDIA VFG 引擎用相邻两张颜色帧生成中间画面，并在游戏原窗口呈现，无需额外提供光流。适用于 Windows x64 下兼容的 DirectX 12 和 DX11 Bridge 窗口，游戏渲染和呈现须使用同一块 NVIDIA Ada 或 Blackwell GPU。支持的单采样格式包括 8 位 RGBA8 或 BGRA8 SDR、10 位 RGB10A2 SDR 或 HDR10，以及 FP16 scRGB HDR。

1. 按[安装说明](#zh-install)放好主包，在插件旁对应版本的配套文件夹内保留 `nvidia-vfg/nvvfx/libs` 目录结构。主包已带运行库和模型，不用另装 SDK 或手填路径。
2. 在「补帧」选择 **NVIDIA VFG** 算法，再在下方的「输出方式」选择 **Nexus 排帧**，开启补帧并重启。
3. 设置**补帧倍率**（`NRIndependentVFGMultiplier`，默认 **2×**）和 **NVIDIA VFG 模型**（`NRIndependentVFGModel`）。模型可选**低（0）**、**中（1，默认）**或**高（2）**。选择 **VFG 推理后端**（`NRIndependentVFGInferenceBackend`）：**原版 CUDA（0，默认）**或**优化版 DirectML（1）**。后者为可选推理后端，不改变模型或排帧方式；低档仍使用原版 CUDA。优化版中、高档可设置**光流短边（像素）**（`NRIndependentVFGFlowShortSide`），仅影响内部运动估算，不改变输出分辨率。自动（0）使用 540；中档可选 540/720/864/1080，高档可选 384/416/448/480/540。在**本局**查看实际生效的设置。

**动态倍率。** 在 VFG 或 XeSS-FG 的**补帧倍率**中选择**动态**。两个后端各自记住最高倍率和固定档，最低自动选择 **2×**。**目标输出帧率**可手填，也可留为**自动**。它只影响选档，开启**同时用作 Nexus 限帧**才会联动限帧。各后端的开关默认关闭。自动只采用已确认的输出参考。驱动已配置或确认正在限帧时，Nexus 不会叠加联动限帧。原独立上限会保留，关掉联动或返回固定倍率后继续使用。用驱动或 RTSS 限帧时，请关闭联动。**本局**显示已确认的倍率，也会提示暂时只交付基础帧。XeSS-FG 在 2× 沿用原 2× 路径，更高倍率沿用所选高倍排帧方案。选择固定档即可退出动态。

**Nexus 输出**在游戏原窗口送显并保留独立限帧。监视器详细视图的补帧栏显示最近确认的排帧方；驱动帧率上限与排帧方式是两个不同设置。

VFG 使用 10 位 PQ 生成 HDR 中间帧。在 scRGB 模式下，Nexus 将输入转换为 PQ，再将生成帧转换回 FP16 scRGB 呈现。游戏基础帧保留原始 HDR 信号，缺少 VFG 组件或某一帧无法生成时仍继续显示。HDR10 插帧已在 DirectX 12 和 DX11 Bridge 游戏中观察到实际出屏。scRGB 已在 DirectX 12 测试窗口验证。

在 4K 多 Pass NR 下，VFG 可能让屏幕显示更多帧，同时降低游戏基础帧率并推迟游戏帧出屏。若画面不够连贯或操作变迟缓，可尝试降低倍率，并在同一场景与关闭独立帧生成时对照。

**高级 SDK 路径覆盖。** 使用另行安装的 SDK 时，填写 SDK 根目录或 `nvvfx` 所在父目录的绝对路径。Nexus 优先使用游戏启动环境变量 `NR_NEXUS_VFG_SDK_DIR`，其次是游戏的 `ReShade.ini` 中 `[RenoDX.DLSS5]` 下的 `NRIndependentVFGSdkDirectory`，两项均未设置时使用包内运行时。

<a id="zh-rtx20-30"></a>
##### RTX 20／30／40 的 Streamline 多帧生成（实验性）

v2.1.0 扩展早期 RTX 显卡的实验性 Streamline 多帧生成能力，见[显卡与功能兼容表](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#简体中文)。

| 显卡 | 补帧算法 | 固定倍率 | 原生动态倍率 |
| --- | --- | --- | --- |
| RTX 40 | DLSS-G、XeSS-FG、NVIDIA VFG | 按实际会话能力扩展 | 待显卡实测 |
| RTX 30／20 | DLSS-G、XeSS-FG | 目标 2×–6× | 待显卡实测 |

**RTX 20–40 补帧异常或所选倍率不生效时：** 先升级至最新稳定版 [NVIDIA 驱动](https://www.nvidia.com/Download/index.aspx)。使用游戏原生 DLSS-G 输入时，若 [RHI](https://github.com/RankFTW/RHI/releases/latest) 检测到游戏自带的运行库，可在 **DLSS / Streamline** 页面更新帧生成（`nvngx_dlssg.dll`）和 Streamline。核对检测到的文件路径，不替换 `NR-Nexus/` 下的文件；Nexus 自建会话的运行库随 Nexus 更新。更新后出现兼容问题，可通过 RHI 恢复游戏原版本。详见 [RHI 指南](https://github.com/RankFTW/RHI/blob/main/docs/DETAILED_GUIDE.md#dlss--streamline)。

RTX 20／30 暂不支持 NVIDIA VFG。离线检查已通过，期待社区实机反馈。测试时请记录实显帧率、基础帧率、倍率、游戏与 API、运行库及驱动，[提交兼容性结果](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility#提交兼容性反馈)。

<a id="zh-multipass"></a>
#### 叠层：组合最多四层

![v2.3.0 历史叠层页完整布局](images/ui/multipass-zh.webp)

叠层数 **1–4** 包含第 1 层，后一层处理前一层的结果：

输入 → 第 1 层模型＋结果编辑 → 第 2 层模型＋结果编辑 → … → 输出

点击节点选择要编辑的层。第 1 层为基础设置；第 2–4 层的模型可继承主模型，外观和结果则分别独立选择继承第 1 层，均不是继承上一层。工作分辨率可继承基础分辨率；只有 Stage 的“与上一层相同”跟随上一 Pass。可以同模型不同外观，也可以不同模型共享结果编辑。增加层数会增加 GPU 工作并叠加颜色和光晕变化，建议从两层开始。

神经渲染页的执行链编辑器分为**执行链**总览和醒目的**正在编辑 Pass N**，编辑区按**运行设置、外观与继承、结果**分组。节点显示配置阶段、解析模型和工作分辨率比例；各层实际工作尺寸紧邻参数，没有当前有效数据时显示“待确认”。**全部展开／全部收起**作用于本页或当前 Pass 的高级分组，常用设置始终可见；切换 Pass 会保留各层的折叠选择。展开**时域稳定**即可调整 NR 改变量的平滑方式，关闭结果调整时也可使用。

<a id="zh-two-pass-example"></a>
##### 实例：自然底层＋电影感第二层

1. 先保存当前方案。开启游戏兼容的 DLSS SR／DLAA，将神经渲染页位置设为 **超分后**，基础尺寸设为 **100%**，在执行链中将层数设为 **2**；第 2 层阶段选“与上一 Pass 相同”、尺寸继承基础。
2. 选择**第 1 层**，模型选 **A**，风格选**自然**。开启本层**调整 NR 的外观**，按喜好调整高光。
3. 选择**第 2 层**，模型选 **B**，关闭**继承第 1 层外观**和**继承第 1 层结果设置**。
4. 为第 2 层选**电影感**，开启本层**调整 NR 的外观**，再调细节或光晕抑制。两层现在各有自己的生成风格和输出编辑。
5. 想共享一部分时，只重新开启对应继承。例如共享外观，保留第 2 层独立结果；**继承主模型**则只控制模型。
6. 等画面稳定，比较 F6 关／开及一层／两层，检查脸部、植被、亮边和运动，满意后保存自定义方案。

A/B 示例需要 310.9.16.0，其他兼容运行时也可使用同模型两层组合。关闭继承显示该层**已保存的独立值**，不会自动复制第 1 层编辑；重新继承或减少层数会保留独立值，之后可继续使用。

##### 逐层处理位置

v3.0.0 的**超分前、超分后**分别对应 v2.3.0 的 **Render、Upscaled**。在支持的 DX11 Bridge／DX12 路径，可尝试**超分前（A）→ 游戏 DLSS SR／DLAA → 超分后（B）**。

1. 开启游戏兼容的 DLSS SR／DLAA，将神经渲染页处理位置设为 **超分前**，叠层数设为 **2**。
2. 第 1 层选 A；第 2 层阶段选 **超分后**、模型选 B，按需分别设置外观与结果。
3. 若变更会连带调整其他层，检查整链预览后确认；取消保留原链，应用后可使用提供的撤销。
4. 回到游戏，确认诊断中的实际阶段、尺寸和运行状态，再用 F6 比较。该受支持链可与原生 DLSS FG／MFG 或 XeFG 协同，仍需满足当前资源和路径条件。

第 1 层使用**神经渲染 → 执行链 → 介入点**。第 2–4 层可分别选择**与上一 Pass 相同、超分前、超分后、呈现**。可以重复同一阶段或向后排列。各层共用[场景数据](#zh-scene-feed)设置。混合不同阶段前，请查看[支持的组合](#zh-paths)。停用的层保留各自设置。重新启用时若阶段冲突，请预览并确认建议的阶段调整。

<a id="zh-resolution"></a>
##### 独立工作分辨率

用较小尺寸运行某一层，再重建到输出尺寸，可在细节与成本间取舍，游戏 DLSS 分辨率保持不变。

1. 在**画质**或**第 1 层**设基础分辨率：100／67／58／50%，或用 **33–100%** 滑条微调。
2. 选择第 2–4 层，在**工作分辨率**中选择**固定比例**及所需比例；也可选**跟随输入**。Present 双层也可直接点击第 2 层的同尺寸比例按钮，一次设置固定模式和比例。
3. 比如比较 **第 1 层 100% → 第 2 层 67%** 与两层 100%，保持其余模型、外观和结果相同。
4. 查看尺寸区的实际尺寸及诊断 GPU 开销，检查边缘、细节和移动画面。

“继承基础”取执行链／第 1 层，**不是上一层比例**。“跟随输入”使用可用引导尺寸，缺少引导时用保存比例；上采样全链共享。要在 Present + FG 使用两层 67%，将基础比例设为 67%，第 2 层设为继承基础。若旧设置的第 2 层固定为 100%，选择基础比例或两层后，在确认框中点击“让其他层继承基础分辨率”，即可统一应用；取消不会更改设置，撤销／重做作用于整次操作。也可先手动将第 2 层设为继承基础，再更改基础比例；独立比例的保存值会保留。

DX11／DX12 支持跨 Render／Upscaled 阶段独立尺寸，以及同一 Render 或 Upscaled 阶段的两层不同尺寸。普通 Present 两层实际尺寸相同时（例如均固定为 50%）可配合 FG；尺寸不同时需插件明确确认 FG 已关闭，未知或开启时会拒绝。DX11／DX12 同阶段三层以上要求实际工作尺寸一致。Pre-FG 两层不同尺寸**暂不支持**。Vulkan 最多四层，按超分前（游戏原生 DLSS 输入）、超分后（DLSS 输出）、Present（呈现画面）的顺序执行；可跳过某个阶段，也可在同一阶段执行多层。跨阶段链以 Present 收尾时，须确认前组全部成功，并逐帧验证直接颜色交付或唯一原生超分基础帧关联。见[兼容范围与验证进展](#zh-paths)。

<a id="zh-presets"></a>
#### 方案管理：保存、切换与分享

概览页提供每游戏六个 **Profile／Slot（快速方案／槽位）**：三个官方槽和三个自定义槽，以及共享**方案库**。槽位按游戏保存，用于随手切换；方案库在本机的不同游戏间共享，可保存一套或多套精调配置，换游戏后导入并一键应用复用，也能备份和分享。

| 想做什么 | 操作 |
| --- | --- |
| 使用已有方案 | 左键点击有内容的槽位，应用其中保存的设置。 |
| 保存当前设置 | 左键空自定义槽，选“将当前设置保存为此方案”；之后编辑选中方案会自动保存，留意保存状态。 |
| 从官方方案开始 | 选择轻量／均衡／极致，或创建自定义方案时选“从官方方案复制”。 |
| 命名或更换自定义内容 | 右键自定义槽，选重命名、从官方复制、导入或清空；也可进入“管理方案”。 |
| 恢复官方设置 | 右键官方槽，确认“恢复官方默认”；各官方槽分别保存个人修改。 |
| 撤销 | 使用可用的“撤销方案操作”；导入还有独立的“撤销上次导入”。 |
| 管理更多文件 | 点“管理方案”，搜索并选中文件，再查看、重命名、复制或删除。 |

在[官方方案对照表](#zh-game-preset)查看各层执行位置、工作比例和补帧设置。再次切换到改过的槽位会取回已保存的修改。想替换这些修改时，再恢复该槽的官方默认值。

**保存／导出：** 在方案库点“保存方案”，输入名称；默认范围“画质＋叠层”。点“保存方案到方案库”写入本地，或“复制分享文本”。另存时展开“导出文件”，选路径后再点“导出方案文件”；覆盖须确认。槽位直接导出使用其已保存内容，包括官方槽的个人修改。

**导入／应用：** 换游戏后在方案库选中已保存配置，点“预览所选方案”，检查差异后点“确认并应用方案”。外部方案用“导入方案”选择 JSON 文件或粘贴分享文本；也可先存入自定义槽，再选择该槽应用。覆盖已有内容及导入完整备份需确认。

![保存方案](images/ui/presets-zh.webp)

*方案保存与运行监视器的生产 UI 离屏示例。填写名称后可保存、导出文件或复制分享文本；监视器数值为合成数据。*

槽位编辑自动保存，独立库文件需主动保存。窗口可拖缩，X 或窗口有焦点且未编辑文字时按 Esc 关闭；会话草稿保留，关闭不会自动保存或应用导入。

中文输入异常时，点字段标题旁**键盘按钮**，或右键文字框选**辅助输入…**，在 Windows 编辑窗输入后点“应用”，再按原流程保存。区域提示中的键盘图形仅作说明。文件范围、保存异常及缺字处理见[高级参考](#zh-profile-details)和[常见问题](#zh-status)。

<a id="zh-diagnostics"></a>
#### 诊断与运行监视器

**待确认**表示 Nexus 在最近两秒内没有找到与当前输出和设置匹配的 NR 帧记录。更早的帧可能已应用 NR；此状态也不表示游戏是否启用了 DLSS。如果游戏没有正在运行的上采样器，且 NR 位置设为 **超分后**（v2.3.0 称为 Upscaled），请在**画质（Quality）**页改选 **呈现**。如果已选 **呈现**，进入实际游戏后仍显示待确认，再打开**诊断**查看支持报告，并对照 `ReShade.log`。

**问题反馈：** 在诊断页顶部选择**反馈问题**，填写实际现象和复现步骤，选择推荐的完整诊断或仅文字反馈，再预览、撤选已脱敏的文件。完整报告收集本游戏相关的 ReShade 日志与 INI、Nexus 实际有效配置，以及适用的源端／Carrier 或崩溃日志；截图默认关闭，可预览后明确选择。准备本地 ZIP 并确认公开范围一次，选择 GitHub 或 Discord 后，从自动打开的资源管理器拖入该平台并自行提交。Nexus 不上传报告。GitHub 支持不超过 25 MB 的 ZIP，Discord 取决于账号／服务器限制（通常 10–20 MB）；超限仍保留本地完整报告。若游戏无法打开菜单，可直接到 [GitHub 问题表单](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/new/choose) 或[官方 Discord 专区](https://discord.com/channels/1408098019194310818/1571133175827271833)，填写问题并在检查私人信息后附上相关本地 ReShade.log、ReShade.ini。场景知识贡献仍是独立入口。

诊断集中显示 NR 状态、原因、工作尺寸、GPU 开销和反馈入口。先解决状态问题，再比较性能；需要细节时展开**详细诊断**。

##### 常驻性能 HUD

- 新装或主动恢复默认后，按 **F10** 显示／隐藏监视器，在**通用 → 快捷键与截图**可改绑定，监视器标题显示实际按键。首次默认隐藏；之后按本游戏记住最近的显示选择，下次启动自动恢复。关闭主菜单后是否常驻由**通用 → 运行时监视器**控制。
- **F8** 循环切换监视器视图，可改绑或取消。顺序为精简、详细、精简＋趋势、详细＋趋势、最简。F8 与宿主快捷键冲突时会提示，不会屏蔽游戏或 Steam 输入。
- 游玩时监视器不截获输入。在**通用 → 运行监视器 → 编辑监视器布局**可移动、调整大小、选择指标，保存或恢复命名布局；退出编辑后将输入归还游戏。
- **精简／详细（Compact／Details）**显示 NR 状态、GPU 开销、帧率和 FG 状态；详细视图增加逐层开销与异常。**最简**只保留运行状态和三组指标，隐藏执行链；新装及恢复监视器／高级／全部默认时默认最简，已有模式保留。按 F8 或「最简」按钮切换，趋势仍可单独开启。切换视图或趋势时自动适应一次，手动缩放后保留尺寸偏好；也可主动点击**适应内容**。逐层链显示渲染、超分后、呈现等位置、模型配置和实际尺寸。视图均可选开**趋势（Trends）**，查看最近 **10／30／60 秒**，并选择帧率、帧间隔（ms）、NR GPU 或各 Pass GPU 曲线。还可分别开启 1% LOW 与 PCL：前者与帧率同图，后者与帧间隔同图。
- 悬停帧率可查看数据来源，使用 Bridge 时还可核对游戏和送显进程 PID。**系统帧率**包括仅有操作系统时间戳的帧，**硬件计时帧率**使用硬件显示时间戳并排除重复帧。允许撕裂时两者可能相差很大。缺少显示计时数据时标注游戏或提交帧率来源。GPU 曲线使用已完成的计时样本，以 **50 ms** 分桶并保留峰值，缺测时留空。
- **紧凑指标。** 设置页顶部状态栏和性能监视器按容器宽度自适应，数字颜色与当前主题协调。三组为：帧率／1% LOW／基础帧，PCL／NR GPU 耗时／帧间隔（DFT），补帧倍率／当前生效算法／当前送显方式。即使关闭 Nexus 补帧，游戏自身运行的 DLSS-G 或 FSR 3.0 仍分别显示为「原生 DLSS-G」或「原生 FSR 3.0」，便于区别 Nexus 补帧。原生 FSR 3.1 和 XeSS-FG 识别待实机验证；无法区分实显基础帧和生成帧时，倍率与基础帧留空。95% 的实显帧间隔不超过此值（P95），并非瞬时或平均帧时。倍率尚无帧组确认时，悬停补帧可查看请求值、提交倍率或窗口平均值；驱动提交和 SDK 的呈现计数冲突时，也在这里分别标明；悬停帧率可查看实显或提交来源。缺少有效样本显示「—」；1% LOW 至少需要 100 个有效间隔。PCL 合并平均输入采样延迟和模拟开始至系统显示的时长，包括可归属的生成帧；NR 仅指 GPU 工作耗时。
- NR Nexus 随包提供[开源监视器采集器](https://github.com/williamstosh/DLSS5-NR-Nexus/tree/v2.1.0/tools/presentmon) `NR-Nexus/monitor/nexus-presentmon.exe`，只在监视器请求时运行，无需单独安装或常驻服务。如果文件缺失、被隔离或 ETW 权限不足，帧率回退为游戏／提交帧率，1% LOW、基础帧、PCL、帧间隔显示 `—`。NR GPU 耗时、神经渲染、DLSS 超分和补帧仍可正常工作。可以在**诊断**中查看 PresentMon 错误码（5 表示拒绝访问）。更新时请保留完整 NR-Nexus 目录。文件缺失时，请通过 RHI 或 [GitHub 官方发布页](https://github.com/williamstosh/DLSS5-NR-Nexus/releases) 重新安装，并检查安全软件的隔离记录。无需关闭安全软件。
- **可选文件核验：** 通过 RHI 或 GitHub 官方发布页正常安装的玩家，无需额外核验或安装其他工具。只有安全软件报警，或希望核验其他渠道获取的文件时，才需要使用[微软商店官方 NanaZip](https://www.microsoft.com/store/apps/9N8G7TSCL18R) 或 [7-Zip 官网版](https://www.7-zip.org/)。右键 EXE，在校验和／CRC SHA 菜单中选择 SHA-256（Windows 11 可能需要先选择「显示更多选项」）。将结果与相应版本的官方发布清单比对。[v2.1.0](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v2.1.0) 的[官方清单](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/download/v2.1.0/RHI-Nexus-v2.1.0-manifest.json)中，该 EXE 的 SHA-256 为 `083ddc5252cecfe8991a221cd44641fc4918b355ea1b868145b04e5a8ddb314e`。一致即表示此 EXE 与正式版原件完全相同，不能据此判断第三方安装包中的其他文件。[VirusTotal 检测报告](https://www.virustotal.com/gui/file/083ddc5252cecfe8991a221cd44641fc4918b355ea1b868145b04e5a8ddb314e)：2026-12-25 为 1/70（SecureAge 标记，Microsoft Defender 未检出）。若安全软件对核验一致的文件报警，请向项目反馈检测结果。
- 切换介入点、Pass 数量、模型或工作比例时，趋势会记录新的配置代次并保留前一段有效历史；无效区间显示为空缺，不把旧 GPU 样本当作当前配置。
- **通用 → 运行时监视器**可设置 **0–100% 背景不透明度**。新装最简监视器及恢复监视器／默认设置时为 0%（透明），已有不透明度偏好保留，切换视图不改变当前不透明度。仅背景变淡，文字和曲线保持清晰。文字使用无阴影的清晰原字形；游戏画面影响辨认时，可适当提高背景不透明度。监视器内的**位置**菜单与通用页共用九宫格、自定义、适应内容和重置操作；通用页还可用水平／垂直偏移微调（UI 像素）。拖动会切回自定义位置。

跨阶段的 NR GPU 仅在所有阶段组都有近期有效样本，且配置、设备、来源、显示条件与队列一致时显示 **参考合计**。每个阶段组的总耗时只计一次，包含组内共用开销；它是近期成本参考，并非同一帧的端到端延迟。条件不足时查看独立 Pass 数据；缺测与未运行分别显示。

F6 立即提示开关操作，随后状态更新为正在检查、正常运行、已提交至 FG 或具体原因。等待／暂无时让游戏正常运行片刻，持续存在再查看原因。FG 倍率未知时，分别看 FG 活动和 NR 路径。

<a id="zh-gpu-ab"></a>
##### GPU A/B：比较一层分辨率的成本

1. 固定场景、视角、模型、层数、FG 与游戏设置，等画面稳定。
2. 在诊断的**手动 GPU 对比**区点**采集基线**，等待完成。
3. 只改一层尺寸，例如第 2 层 100% → 67%，等画面稳定。
4. 点**采集对照**，采集期间保持场景和设置不变。
5. 查看该层及阶段的耗时变化，同时检查画面。重来可点**清除对比**。

**B−A 为负更省 GPU 时间，为正更费**，百分比相对基线。波动大或差异小时会提示缺少明确结论。降低尺寸后的细节、运动效果和整体帧率仍需在游戏中比较。工具只显示比较，不自动改尺寸、保存方案或上传。

每次采集有短暂稳定期，最多 **10 秒**；超时先检查 NR 活动。原始计时说明集中在[高级 GPU 诊断](#zh-gpu-details)。

##### 反馈与隐私

点**我遇到了问题…**填类型和复现步骤，可仅反馈文字，也可生成诊断、预览文件并保存本地 ZIP。截图默认不含。文本预览最多 **64 KiB**，完整内容可打开暂存文件。导出会脱敏，分享前仍请检查个人信息和图片内容。

生成并检查脱敏本地 ZIP，打开 GitHub 或 Discord 后手动附加并提交；Nexus 不自动上传问题报告文件。独立的匿名兼容性贡献需由玩家主动确认。

<a id="zh-advanced"></a>
#### 高级页：界面、按键与截图

在这里选 **15 种语言**和八套主题：**Cyber Neon、Nexus Dark、Fluent Light、Midnight OLED、Neon Violet、Tactical Amber、Aurora Glass、黑曜石（Obsidian）**，修改按键和截图设置。主题只影响插件界面。

设置分为**快捷键与截图、运行时监视器、界面与通知、游戏修正与兼容性、开发与维护**。常驻显示与监视器定位在运行时监视器中；提示定位与预览在界面与通知中。

![主题示意](images/ui/themes-zh.webp)

*配图展示基础主题示意；当前可用主题以界面中的主题选择器为准。*

截图快捷键（默认 **F3**）可截取 NR 关／开对比，通常存入 ReShade 基础目录 **DLSS5 Screenshots**。跨阶段链暂不支持同帧最终画面对比，使用 F6 比较或模型缓冲捕获。完整选项见[截图参考](#zh-capture)。

已有明确 NR OFF／ON 截图时，可用独立的[实机画面对比工具](GAME_COMPARISONS.md#简体中文)生成带标签的静态图与本地拖动预览。此工具不改变游戏或截图功能。

普通调色保留高级兼容默认值；有具体 HDR、深度、运动或 Present 问题时再查[高级兼容性](#zh-compatibility)。

<a id="zh-parameters"></a>
### 参数参考

下表为单项默认值；与官方均衡预设一致。其他预设和已显式保存的设置优先。模型风格改变生成过程并重置历史；结果编辑实时塑造生成的变化。

#### NR 强度与模型

| 控件 | 默认／选项 | 用途与条件 |
| --- | --- | --- |
| Neural Rendering | **开**；关／开 | 开关 NR，默认快捷键 **F6**。比较 NR 开关请用此项；强度归零是另一种操作。 |
| 模型强度 | **1.00**，**0–2** | 在结果调整之前传给模型；改动重置 NR 历史。大于 1 的效果随模型／运行时变化，请比较实际画面。 |

| 选项 | 请求如何解析 |
| --- | --- |
| **Auto／自动** | 精确识别为 **DLSS NR 310.9.16.0** 时解析为 **B**；其他运行时保留兼容的自动／运行时默认行为，不能一概认为 Auto=A。 |
| **A — Legacy** | 请求预设 1，细节、结构和颜色可能与 B 不同。 |
| **B — Small FP8**（默认） | 请求预设 2，仅对已识别的 310.9.16.0 启用；与 A 比较外观及实测 GPU 开销，按喜欢的效果选择。 |

运行时未识别时模型选择不可用。不兼容的已保存 B 会回退 A 并保留选择。旧预设 3 仅作“自定义”兼容项，在双模型运行时解析为 A。

<a id="zh-region-mask"></a>
#### 区域遮罩（ControlMask）

区域遮罩可以分别调节 NR 的应用量、色调和结构，也可以让 NR 在远处逐渐减弱，保留原画面。它与用于识别人物的“角色遮罩”分别设置。入口在**神经渲染 → 模型风格 → 区域遮罩**；执行链中的每一层也都有同一组设置，位于模型外观之后、结果调整之前。开关作用于全部层，Pass 1 使用第一层设置，后续层可继承或独立调整。开关和参数即时生效，无需重启游戏；关闭遮罩后仍继续运行 NR。需要兼容的 NR 运行时和处理路径。

当前版本会忽略旧诊断配置 `NRControlMaskUseCoreContext=1`，并修复已有处理历史在切回 Upscaled 或逐层处理时阻止 NR 继续运行的问题。无需手动删除此键；更新插件并重启游戏后生效。

**运动衰减**位于区域遮罩设置内，与深度衰减分组排列，无需再展开子菜单；开启后显示运动淡出起点／终点，关闭时收起并保留数值。运动越快的区域使用越少的 NR，包含转动相机产生的画面运动。默认关闭，起点／终点为 **16／160 像素／帧**，按该层工作画面的参考尺寸计量：低于起点保留 R，达到终点时 R 降至 0。提高起点可让轻微运动继续保留 NR，提高终点可让过渡更缓。自动调整分辨率时，运动阈值保持各层手动上限的参考尺度；手动尺寸或帧率改变后，可按画面重新调节。

运动衰减可以和深度衰减同时使用，重叠区域采用较强的衰减，G、B、角色遮罩和混合模式保持各自设置。每层可继承 Pass 1，或独立设置运动开关与范围。关闭运动衰减便恢复该层原有区域设置；缺少有效运动或深度输入时，只跳过对应自动规则。它按运动矢量选取区域，不区分相机运动与移动物体。

| 控件 | 默认／选项 | 用途 |
| --- | --- | --- |
| 遮罩模式 | **全画面自定义** | 统一使用 RGB 设置；“全画面标准遮罩”固定三个通道为 1；“按深度衰减”只在远处逐渐减弱红色通道，G／B 仍可独立调整。 |
| 混合模式 | **替换**／平均／取较小值／取较大值 | 替换（0）使用区域遮罩代替自动角色遮罩；其余三项（1／2／3）将蓝色结构值与角色遮罩按平均／最小／最大组合。角色遮罩关闭时，后三项通常没有区别；它们不改变红色强度或绿色色调的组合方式。 |
| R／G／B | **1／1／1**，各 **0–1** | R 为红色通道，控制 NR 结果应用量；G 为绿色通道，缩放局部色调输入；B 为蓝色通道，缩放结构输入。G 降到 0 仍可能保留风格调色，B 的效果还取决于角色遮罩与混合模式。 |
| 淡出起点／淡出终点 | 精确深度 **0.999900／0.999950** | 起点之前保留选定的 NR 强度，起点到终点之间平滑减弱，终点之后保留原画面。两个控件采用固定的 0–100 范围刻度，让接近 1 的深度更容易调节；刻度不是距离百分比或米数。 |

调节时先选**远景起步**：若近处地面也失去 NR，将“淡出起点”向右移；再把“淡出终点”向右移可扩大柔和过渡。修改一个端点不会推动另一个，起点始终小于终点。调乱后再次点击“远景起步”，即可只恢复深度范围，保留 RGB 和混合选择。**仅远平面**使用 `0.999990／1.000000`，只在非常接近游戏远深度极限处淡出；它按深度选择区域，不识别语义天空。

展开**精确深度值**可查看六位小数，并按住 **Ctrl 单击数值**输入归一化游戏深度。“近景深度／远景深度”与“淡出起点／淡出终点”编辑的是同一对端点。四行数值修改后均可用右侧恢复按钮重置该项；若另一端限制了单项恢复，可点“远景起步”恢复整个范围。

缺少可用的游戏深度时，深度衰减不会改变 NR 强度。

新默认值只用于初始化及迁移精确旧默认 `0.7／0.9`；启动、应用方案或导入时均采用同一迁移规则，其他有效自定义范围保留。若已保存的自定义值让 NR 过早淡出，请主动选择“远景起步”。不同游戏的深度分布不同，起步值仍需按画面调整。矩形测试图案已从玩家菜单移除。

#### 模型风格

| 控件 | 默认／范围或选项 | 含义与依赖 |
| --- | --- | --- |
| 风格（Style） | **Default**／Natural／Cinematic | Default 由运行时选择；其他两项显式请求对应风格。名称不是画质等级。 |
| 局部色调（Local tone） | **1**，**0–2** | 模型重塑局部亮度与对比度的强度。 |
| 模型结构 | **1**，**0–2** | 模型合成的结构。人物遮罩与独立皮肤同时开启时，实际传入值上限为 **1**，保存值保留。 |
| 人物／皮肤（Character / skin） | **stock／原始值**；独立皮肤时显示 **1**，可调 **0–1** | 仅人物遮罩开启时有效。0 表示最少皮肤重塑，不是中性中点。 |
| 人物遮罩（Character mask） | **关** | 让运行时识别人，使皮肤参数作用于相关区域；也可能影响其他画面部分。 |
| 独立皮肤（Independent skin） | **开**，全链共用 | 配合人物遮罩，将 stock 皮肤传为 1、实际结构封顶 1。关闭时 stock 皮肤跟随结构；即使开启，结构低于 1 仍可能通过模型本身影响脸部。 |
| UI 修正（UI correction） | **关** | 运行时模型 UI 修正；HUD 被影响时可比较。与 Present 默认开启的“保留 HUD”分开。 |

<a id="zh-present"></a>
#### 处理位置与 Present

| 选项 | 输入与适用性 |
| --- | --- |
| **超分前**（v2.3.0 称为 Render） | 在 DLSS 放大之前按渲染分辨率处理游戏画面，可能降低成本。使用光线重建时，因重建前输入仍有噪声，NR 保持兼容的超分后路径。 |
| **超分后**（v2.3.0 称为 Upscaled） | 在游戏 DLSS 输出之后、后续游戏处理与 HUD 之前运行。依赖可用的被截获 DLSS 资源。 |
| **Present**（默认） | 处理游戏后处理与 HUD 完成后的画面。实际生效的路径可在诊断页查看。 |

**调整 ReShade 特效顺序。** 在兼容的直接输出上，普通 Present NR 默认在第一个 ReShade 特效之前执行。开关独立补帧保持同一顺序。

1. 在插件中开启 NR 并选择 **Present**。要用默认顺序，保持 ReShade **主页**特效列表里的 **NR Nexus (Drag to Set NR Position)** 未勾选即可。没有 `NR Nexus.fx` 也能使用默认顺序。
2. 需要自选位置时，[安装标记文件](#zh-install)并重新加载特效，在**主页**先将该标记拖到需要的位置，再勾选。排在它上方的效果先处理画面，排在下方的效果读取整组 Present NR 的输出。取消勾选会恢复默认顺序，NR 仍然开启。
3. 建议把共享数据的效果放在一起。例如 **iMMERSE Launchpad → MXAO → NR 位置标记 → HDR 调整 → Lilium's HDR analysis**。Launchpad 要放在使用其法线或运动数据的效果上方。Nexus 继续使用自己的深度和运动来源。

这个标记只调整普通 ReShade 列表中的 NR 位置。游戏着色器和 RenoDX、Luma 等插件的回调保持原有顺序。如果其他插件提前执行完整特效列表，又替换了画面，列表里的分析器就看不到后续处理。调节 HDR 时，把 Lilium 放在要测量的 ReShade 颜色效果之后；在特效列表之外才处理的画面，要从后面的输出位置采集。

原生 Pre-FG、单独放大输出的 VSR 和 Vulkan VSR 有各自的处理阶段。DX11／DX12 同尺寸 VSR 在配套组件可以把结果写回游戏缓冲区时随 NR 一起移动。

兼容的 Pre-FG 先增强游戏帧再交给 FG，成功时优先于普通 Present 的帧处理策略。

插件按实际入口提示可用位置：独立 Streamline 回退在 DLSS 输出后运行，Render 需要原生 SR 前置入口；Ray Reconstruction 继续采用兼容的 Upscaled 处理。

| 控件 | 默认／选项或范围 | 用途 |
| --- | --- | --- |
| 帧生成 | v3.0.0 官方方案**开**，v2.3.0 **关** | 在兼容窗口中，Nexus 可在游戏帧之间插帧，关闭 NR 也能使用。开启后重启游戏。已有帧生成插件或游戏自身的 FG 时，仍由它们负责出画。插帧可能增加操作延迟。 |
| [场景感知（Scene Feed）](#zh-scene-feed)（v3.0.0） | **开**／关 | 搜索游戏资源，支持运动重建及兼容的 TAA 或内嵌 FSR 2 替换。关闭后仍可使用直接输入和光流估算。 |
| [渲染分辨率](#zh-unified-sr)（v3.0.0） | **跟随游戏**／**自动**／画质档／自定义比例 | 支持控制尺寸时可调。进入场景后核对宽、高两轴的实际比例。 |
| [补帧输入](#zh-frame-generation) | v3.0.0 默认**自动**，v2.3.0 默认 **Nexus FG** | 高级选项可指定 Nexus FG 或受支持的游戏协议（DLSS-G、FSR FG、FSR 3.0 FG、XeSS-FG）。更改入口后重启。 |
| 补帧算法／输出方式 | NVIDIA VFG、XeSS-FG、DLSS-G、Frayxel-FG或 AMD FSR FG | 选好算法后，如需更改输出方式，直接在算法下方选择，重启生效。旧版使用独立的引擎和模型菜单。 |
| XeSS-FG：Tensor Core 加速 | 兼容硬件上默认**开** | 位于输出设置下方；在兼容的 NVIDIA RTX 显卡且运行库匹配时加速受支持的运算。老配置升级时会开启一次，之后可自行关闭并保留选择。重启生效。 |
| 运动估算器 | **NVIDIA光流**／AMD光流 | 游戏运动矢量不可用时选择估算器。AMD 适用于兼容显卡。菜单分别保存各估算器的设置；**运动矢量**分开显示 NR 和独立补帧已确认的来源。 |
| NVIDIA光流分析尺寸 | **兼容（960 像素）**／源画面一半／源画面原尺寸／自定义源比例／固定宽度 | Nexus 按设备限制等比调整；实际尺寸和网格见运动设置。档位（**画质**／均衡／性能）、支持的输出网格（默认 **4×4**）和时序提示（默认**开**）可分别选择。 |
| AMD 分析精细度 | 标准／**精细** | 分析尺寸设为**使用预设**时，此项决定网格，完整 4K 为标准 960 × 544、精细 1280 × 720。较大网格可能更耗 GPU，不一定改善每个场景；诊断页显示实际网格。 |
| AMD 分析尺寸／宽度 | 使用预设／源画面一半／**源画面原尺寸**／自定义源比例／固定宽度 | 「使用预设」沿用所选的标准或精细网格。按源比例时，以有效源区域的宽高一半或原尺寸分析并对齐到 8 像素；自定义百分比滑块仅在松开或确认时应用，每轴至少 64 像素；固定宽度可输入 64–16384，0 沿用所选预设，不主动放大源图。这些是 Nexus 的取样策略，不是 AMD SDK 的质量开关。所选网格分配失败时回退兼容的标准网格。实际交付 AMD 运动后，可在运动设置查看实际网格，在诊断查看网格和源裁切。只在资源安全时重建估算器，不改变输出或 NR 分辨率。 |
| AMD 光流细化 | **常规**／高质量 | 选择 **AMD FidelityFX** 后，可设为**高质量**，在相同分析尺寸下搜索更多运动匹配，可能增加 GPU 用时。高质量着色器正在准备或无法开始高质量搜索时，该帧在同一分析尺寸使用**常规**细化。搜索开始后，有充分匹配依据的位置保留细化，其余位置沿用基础结果。旧完整备份含运动参数但缺少细化档时用**常规**。v3.0.0 可随全链路方案恢复已保存的细化档。状态会显示高质量已生效、正在准备或当前使用常规细化。细化档或分析尺寸回退时，悬停在状态上可查看原因。**运动矢量**分别显示 NR、独立帧生成和 DLAA 已确认的运动来源，以及提交给外部 FFX 的输入。局部工作量可在**诊断**中查看。 |
| 保留 HUD | **开** | 请求模型修正已经包含 HUD 的呈现帧，HUD 仍有变化时可改用 Upscaled。 |
| 帧编码 | **Auto**／SDR／HDR10／scRGB | Auto 根据交换链色彩空间证据判断，只有错误声明时才覆盖。 |
| HDR 纸白 | **0**，**0–1000 nits** | 0 跟随已加载且进行色调映射的 RenoDX HDR Mod 的游戏亮度，否则用 Windows SDR 内容亮度；正数覆盖。 |
| 补帧时的 NR 处理策略 | v3.0.0 官方方案选**游戏帧**／每帧 | 游戏帧会跳过已识别的重复输入。每帧处理普通呈现入口收到的每一帧。另见[补帧](#zh-estimated-guides-and-fg)。 |
| 帧生成检测 | **Auto**；Stable timing／稳定时序；Legacy timing／旧版时序 | Auto 优先读取声明倍率，缺失则稳定时序估计；稳定时序忽略声明；旧版时序用于兼容。 |

在 **v2.3.0** 中，关闭**光流估算**会隐藏估算器和 **DLAA（估算运动）**。v3.0.0 按需估算运动。各引擎的输入要求见[补帧设置](#zh-frame-generation)。

v3.0.0 按启用功能的需要运行运动估算。关闭场景感知后，匹配的游戏数据和既有估算仍可使用。只有允许固定平面深度的算法才会使用该兜底。

运动设置将**NVIDIA光流**列在**AMD光流**之前；NVIDIA 光流的分析尺寸、源比例、宽度、输出网格、时序提示和档位均以「NVIDIA光流」开头。已保存设置和设备兼容规则仍然有效。


有效的游戏深度优先。只缺深度时，符合其余条件的帧使用覆盖整个有效区的固定平面。旧配置保存的估深选项不再生效。

v3.0.0 官方方案请求仅处理游戏帧。升级保留原有策略。已有可用的 Render／Upscaled 或 Pre-FG 入口时，可先增强游戏帧，再由原有后续流程交付；只有最终呈现可用的场景继续保留每帧兼容。游戏帧选项与 x2 分别设置，不会自动开启隔帧复用。旧 INI 缺少 `NRPresentFrames` 时仍取 `0`，显式 `0/1` 按原义读取。部分共享预设不含此键时保留当前选择，Full 预设中的显式 `0` 可恢复每帧；退回旧版也沿用相同键和值。

#### 基础分辨率与上采样

<a id="zh-vulkan-manual-resolution"></a>

**Vulkan 手动工作分辨率。** 最多四层各选 33–100%；均衡与 DirectX 一致为 67%。以 3840×2160 阶段为例，75% 的 NR 在 2880×1620 处理，50% 在 1920×1080 处理，最终输出仍是 4K。

| 处理位置 | 工作尺寸基准 |
| --- | --- |
| 超分前（Render） | 游戏原生 DLSS 输入区域 |
| 超分后（Upscaled） | 超分后的输出尺寸 |
| 呈现（Present） | 游戏窗口最终输出尺寸 |

可按渲染阶段顺序组合；继承以第 1 层为准，Vulkan 暂不支持新设跟随输入。开启 DLSS 光线重建时，Render 在超分后处理。跨阶段接续到呈现，需确认前面 NR 层均完成且属于同一游戏基础帧；FG 接管输入不支持此跨阶段链。见[已测试的 Vulkan 组合](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#图形-api-兼容性)。

**《博德之门3》GPU 开销：** 同一 3840×2160 HDR 场景，Present 单层 NR 使用 Model B，各设置独立采集五个 GPU 计时样本，取中位数。Vulkan 均衡默认 67%。

| 工作比例 | 实际送模尺寸 | NR 整层 GPU 耗时 | 模型 GPU 耗时 | 整层耗时较 100% 下降 |
| --- | --- | ---: | ---: | ---: |
| 100% | 3840×2160 | 4.654 ms | 4.285 ms | — |
| 75% | 2880×1620 | 2.854 ms | 2.514 ms | 38.7% |
| 67% | 2573×1447 | 2.543 ms | 2.217 ms | 45.4% |

数据反映本场 NR 处理的 GPU 开销，并非游戏总帧时间或帧率。本轮超分后未获得新的有效实机 GPU 计时；此前真实硬件 Native NGX 的相对 HDR 测试另有独立证据。

| 预设 | 单轴比例 | 含义 |
| --- | --- | --- |
| **100%** | **100%** | 完整比例基准尺寸，不会选择 DLAA 或更改游戏 DLSS 设置。 |
| **67%**（均衡） | **67%** | 降低 NR 工作分辨率，兼容的 Vulkan 输出同样适用。 |
| 58% | **58%** | 进一步降低尺寸。 |
| 50% | **50%** | 宽高各半，约为基准像素数四分之一，GPU 成本另看测量。 |
| Follow input／跟随输入 | 有效 Guide 与参考尺寸逐轴取较小值 | 缺少有效 Guide 时使用先前保存的比例；选择跟随不会改写该比例，也不会更改游戏 DLSS 模式。 |

比例作用于宽高，50% 约四分之一像素。Render 基准为可用渲染区域，Upscaled 为 DLSS 输出区域，Present 为呈现帧。跟随输入时禁用比例滑条，保留其保存值。设置区显示已确认的实际尺寸，历史在诊断页。

**中心画质优先**从 v1.0.0 起可用，默认关闭。开启后可在画面中指定一个区域保留更多细节，减少外围的 NR 处理开销。空间布局与工作分辨率分开调整。

- **中心横向位置／中心纵向位置**移动高细节区域。横向默认距画面左边缘 **56%**，纵向默认距上边缘 **43%**。
- **中心区域大小**在 **100%** 时使用默认宽高。调大可在更广的区域保留细节，也会增加 NR 的 GPU 耗时。
- **过渡宽度**控制采样密度向外围降低的快慢，默认占画面各轴尺寸的 **11%**。
- **外围采样密度**单独调整外围区域。**100%** 为默认密度，调低会减少边缘细节和 NR 的 GPU 开销。

位置、大小和过渡宽度的可调范围随当前布局变化，使布局保持在画面内。调整一项时，其余值不变。选择**恢复默认空间布局**可还原所有布局参数，功能继续开启。

上采样选「经典」。兼容路径需要原生运动和深度。DX12 和 DX11 桥接可同时使用固定或自适应分辨率。DX12 和 DX11 桥接的超分后路径适用于 SDR 单 Pass，或相同工作分辨率的连续双 Pass。兼容的 HDR 路径使用单 Pass、「显示」色彩处理和 Feed v1。DX12 覆盖相对线性 FP16、scRGB 和 HDR10（PQ），scRGB 或 HDR10 请明确选择「显示」。Vulkan 超分后使用兼容的 SDR 单 Pass。DX12 直接在补帧输入接入时使用兼容的 SDR 单 Pass；外部 XeFG 也可用单张 HDR10 底帧，需要原生引导、「显示」色彩处理与 Feed v1。其他配置沿用常规布局。监视器详细视图可看到已完成帧的布局和实际送模尺寸。

《巫师 3》（DX12）和《Stray》（DX11 桥接）均已实机验证在固定 67% 工作分辨率下开启「中心画质优先」，使用相对线性 FP16 的超分后单 Pass。《巫师 3》的原生 DLSS-G 已实际读取超分后 NR 编辑的完整尺寸 HDR10 场景色。另一轮实机验证了外部 XeFG 在 4× 下使用空间编辑的 HDR10 单底帧。同工作分辨率的 SDR 双 Pass 通过了离线软件验证。另一次离屏测试中，真正的 AMD FSR SDK 收到了完整的 SDR 空间编辑底帧。Vulkan SDR 超分后已使用 NVIDIA NR 运行库通过显卡离屏验证。动态画面和 HDR 观感还需人工对照。

<a id="zh-adaptive-resolution"></a>

**自适应分辨率**：在核心画质中开启后，设置**目标输出 FPS**和**最低相对比例**，默认分别为 **60 FPS／67%**，范围为 **30–360 FPS／33–100%**。目标包含生成帧；各层手动分辨率作为上限，最低比例相对于各自上限计算。例如上限为 2560×1440，最低 67% 约为 1715×965，仍须满足原有阶段尺寸限制。目标既可拖动滑条，也可直接在数字框输入，例如 **116**。自动运行时，工作分辨率和比例显示只读的实际值；保存的手动上限可悬停查看，关闭自动后恢复原手动编辑。

当前工作比例和实际尺寸在神经渲染 → 执行链查看；状态栏指标见[运行监视器](#zh-diagnostics)。限帧或其他负载可能使自适应分辨率无法达到目标。

自适应分辨率面向原生 DX12 的单个处理阶段，包括兼容的 XeFG／原生 FG 同尺寸链。跨阶段链和 FG 异尺寸继续使用手动分辨率；Vulkan 沿用受支持的手动比例，不进行自动调节。缺少可靠帧率来源时暂停自动并保留合法尺寸。动态 FG 还需匹配的游戏帧计数；信息不足时暂停试探并等待采样，估算输出帧率仍可显示。更改设置或 GPU A/B 对比期间暂停自动。建议在游戏中比较转动视角时的细节和切档观感；使用限帧时，也可核对显示的帧率。

符合条件的原生 DX11 Bridge 超分后输出可使用同一个自适应开关；第三方工具提供的 D3D12 SR 输出仍沿 D3D12 路径工作。已经开启自动的旧配置会在取得可靠输出和可用档位后开始调节，关闭自动即可恢复保存的手动上限。Bridge 的渲染介入点和普通 DX11 Present 仍沿手动设置处理。实验功能可在普通构建中使用，无需诊断控制通道。

**如何升降档。** 当前画面的可靠输出 FPS 持续低于目标时，NR 每次只降到相邻的可用档位。新档完整交付并暖机后，按新的帧率样本判断。达到目标就停止降档，恰好等于目标时保持当前档。仍然欠帧就继续逐档降低，最低档仍欠帧时保持最低档并显示未达目标。

只有输出 FPS 持续高出目标且有足够余量时，才试升一档。高档暖机后能稳定守住目标就保留，持续欠帧则回到原低档。同样条件下，重试还要求低档的稳定帧率明显高于上次试升前的水平。目标、实际负载或输出统计方式变化后，先重新收集稳定样本，再评估是否试升。NR GPU 耗时只用于诊断，升降档依据输出 FPS。动态画质和切档流畅度仍待实机人工验收。

帧率采样对应当前画面。普通路径标为「应用 Present 提交节奏估算」，FG 路径优先使用对应 SDK 的输出计数。无法确认归属时等待采样。有效计数和比较条件不变时，其他画面或无关 FG 请求不会打断调节。等待新档准备或交付时，继续使用上一次确认的健康档位。修改已绑定遮罩的混合方式会保留兼容的已准备档位，并重新采样。原生 FG 缺可靠游戏帧标签时，固定倍率估算或动态试档会暂停，同画面的 SDK 实测帧率仍可显示。Vulkan 保留自动选项的选择，并提示当前路径不支持自动尺寸。

**档位数量与准备**：可选择「默认」或 2–15 档，数量包含手动上限。「默认」沿用原缓存容量：单颜色、单输出最多 4 档，双颜色通常 2 档，轮换输出会占用相应容量。显式选择档数时按所需颜色和输出准备完整集合，并检查实际显存余量。可用的不同尺寸取决于最低比例和取整：例如最低 67% 的完整范围最多 8 档，最低 33% 最多 15 档；选择更多也不会重复相同尺寸。更多档位带来更细的步距，同时增加首次准备时间和显存使用。

首次准备分步进行，尚不能处理的帧保留游戏原画。开启、修改档数或尺寸范围后，复用兼容档位并准备缺少的尺寸，所选档位全部就绪后再自动调节；单次准备仍可能短暂卡顿。容量不足时保留选择并暂停，可减少档数后重新准备。调整目标 FPS、风格、混合强度或已有遮罩阈值会保留兼容分配。短时暂停不因闲置五秒而丢弃已接纳的档位；真实换源或资源合同变化仍可能需要重新准备。

**预备方式**：「预备方式」可选择默认的「全档预备」或「按需备档（实验）」。全档预备用更多显存换取就绪后的顺畅切换；按需备档只保留当前、请求和回退所需的档位，降低同时驻留的开销，准备新的冷档仍可能卡顿。两种方式保留你选择的档数和最低比例。容量不足而暂停时，改变预备方式会重新检查预算；等待所需档位时继续使用合法的已就绪尺寸。

**资源策略**，随画质设置、共享预设和方案槽保存。默认沿用原预备方式；三个实验选项只在适用时生效，界面显示实际策略和回退原因，保留所选档数和最低比例。

| 资源策略 | 用途与取舍 |
| --- | --- |
| 沿用预备方式 | 使用已保存的全档预备或普通按需备档，旧配置默认选此项。 |
| 保留兼容模型 | 重配备用档时尝试保留容量足够的健康模型，减少模型重建；仍需准备新工作面。 |
| 上限容量复用 | 用手动上限容量创建备用模型，再按当前档位处理；可能减少重建，也可能占用更多显存。 |
| 上限容量按需准备 | 需要冷档时才准备上限容量备用模型，减少未用备用分配，首次切换可能停顿。与普通按需备档分别保存。 |

备用策略当前主要用于 Runtime 310.9.16.0 的 FP16 超分后单层模型 B；容量复用还要求单输出和可支持的完整档位集合。超出范围时按该组原预备方式工作。回到默认策略可恢复原资源管理方式。旧版读取新共享预设时忽略策略扩展；退回 v0.6.0 后，方案槽保留原有内容，仅新策略不生效。

准备中的资源分配失败会停止新增档位，保留安全可用的画面并回收未使用的备用资源；重新开启须等这次失败遗留的资源可以安全释放后再准备。「关闭 NR 时保留资源」仍控制正常关闭时的行为。

| 上采样选项 | NR 低于输出尺寸时的行为 |
| --- | --- |
| **Auto**（默认） | 自动按边缘重建 NR 改变量，保留下层全分辨率细节。 |
| Edge-aware／边缘感知 | 沿图像边缘重建 NR 改变量。 |
| Classic／经典 | 更直接显示 NR 的低分辨率像素，可能块状。 |
| Edge-aware (area input)／边缘感知（区域输入） | NR 前对输入像素平均，之后重建改变量；可能改变模型外观，进入或离开此模式重置 NR 历史。 |

上采样全链共享，NR 尺寸低于输出时用于重建。降低比例后检查细节和稳定性。

<a id="zh-results"></a>
#### 结果编辑与时序稳定

**调整 NR 的外观**默认关闭；开启后控制模型带来的亮暗、颜色和细节变化。它编辑的是**模型改变量**，不是全局游戏亮度／饱和度。通常 1 保留分量、0 去掉分量；亮度／颜色“限制”的 0 则表示不限。

![结果编辑器](images/ui/results-zh.webp)

*关闭「调整 NR 的外观」后，仍可使用「NR 时域稳定」。它会复用当前帧已有的运动数据。*

| 分组／控件 | 默认 | 范围 | 含义 |
| --- | --- | --- | --- |
| 结果调整强度 | **1** | **0–2** | 在限制之前缩放 NR 改变量；0 去除改变量，1 保留尺度，2 加倍尺度。 |
| 基础：提亮 | **1** | **0–2** | 保留多少模型提亮。 |
| 基础：压暗 | **1** | **0–2** | 保留多少模型压暗，也包括不需要的暗晕。 |
| 基础：颜色（Colour） | **1** | **0–2** | 模型饱和度改变量；0 保留游戏饱和度。 |
| 基础：色相偏移 | **1** | **0–2** | 模型色调改变量；0 保留游戏色相。 |
| 基础：阴影／中间调／高光 | **各 1** | **各 0–2** | 按送入模型的图像明暗区域缩放改变量。 |
| 限制：最大提亮／最大压暗 | **各 0** | **各 0–4 档** | 亮度变化的柔性上／下限；**0 表示不限**，不是没有效果。 |
| 限制：最大颜色变化 | **0** | **0–2 档** | 柔性颜色变化限制，**0 表示不限**。 |
| 细节：大范围色调／精细细节 | **各 1** | **各 0–2** | 分别缩放宽广照明与小尺度变化。精细细节重塑输出，模型结构改变模型合成。 |
| 细节半径 | **1%** | **0.25–4%** | 大范围与精细变化的分界，以图像高度为基准；增大可触及更宽光晕。 |
| 光晕抑制 | **0** | **0–1** | 减少亮物体旁的暗晕，保留大范围表面压暗与预期阴影。 |
| 暗物体旁的光晕 | **0** | **0–1** | 减少暗物体较亮一侧的暗裙边，该问题可能随叠层累积。 |

想减少暗部的 NR 效果，可开启**调整 NR 的外观**，先将**阴影设为 0.5**，中间调与高光保持 1，再按画面需要降至 0。阴影参数同时缩减该区域的亮暗和颜色变化；极暗处仍可能保留模型变化，设为 0 也不等于在暗部完全关闭 NR。模型仍照常运行。

在结果编辑区展开**时域稳定**。它平滑的是 NR 带来的变化，关闭**调整 NR 的外观**后仍可使用。旧版界面会分别显示**细节稳定**和**稳定**。

| 时域控件 | 默认／选项 | 用途 |
| --- | --- | --- |
| NR 时域稳定 | **自动**、**光流累积**、**光流累积+**、**关**（默认） | 本帧有有效的游戏运动矢量或已就绪的 AMD／NVIDIA 估算光流时，**自动**使用普通光流累积；缺少匹配的运动数据时只用当前帧。**累积+**更倾向于保留持续的变化。已保存的选择会保留。 |
| 响应时间 | 全新安装为 **80 ms**；**10–250 ms** | 越长越稳，但响应新光照也越慢。 |
| 也用于超分前 | 全新安装默认**关** | 时域稳定开启时，默认用于兼容的超分后和 Present 路径；打开本选项后，Render 阶段也可使用。 |

NR 优先使用与当前帧对应的游戏运动，也能复用已为本帧准备好的 AMD 或 NVIDIA 光流。等待运动，或切镜、切换设置后重新建立历史时，NR 仍处理当前帧。黄色提示表示原本生效的时域稳定已连续超过两秒缺少可用运动。光流的普通置信度只影响历史占比。无法可靠匹配的区域使用当前 NR 结果，新显露区域仍有独立保护。

升级会将旧设置转换为新控件，不会自动选用**累积+**。旧版**静态**模式现在也会跟随可用运动；缺少运动时使用当前帧结果。部分旧预设如果缺少判断模式所需的信息，保留当前模式，并在预览中说明原因。

#### 逐层继承与历史

| 第 2–4 层控件 | 默认 | 继承内容 |
| --- | --- | --- |
| 阶段 | **与上一层相同** | 上一层请求的阶段；与模型、外观和结果独立。 |
| 工作分辨率 | **继承基础分辨率**；独立比例 **100%** | 继承基础值（非上一层）／Follow input／固定比例；固定比例 **33–100%**，不受 Stage、模型、外观或结果继承控制。 |
| NR 模型：继承主模型／A／B | **继承主模型** | 主模型选择，包括自动解析与回退；与另外两种继承独立。 |
| 遮罩设置继承（Use Pass 1 mask settings） | **开** | 默认使用 Pass 1 的遮罩模式、混合模式、RGB 和深度阈值。关闭后可为此 Pass 分别设置这些值。 |
| 继承第 1 层外观（Same as pass 1） | **开** | 仅模型风格参数：风格、局部色调、模型结构、人物／皮肤、人物遮罩、UI 修正。不继承模型选择、模型强度、HDR 传递、Color 或结果。独立皮肤仍是全链设置。 |
| 继承 Pass 1 的结果与时域设置 | **开** | 继承 Pass 1 的结果调整和时域设置。关闭后可编辑本层保存的独立值。时域稳定按本层实际执行的阶段应用；上采样仍全链共用。 |

即使继承外观，第 2–4 层仍有各自模型强度（1，0–2）、HDR 传递（1，0–1）、Color 强度（1，0–1）；HDR 项受来源限制，独立皮肤全链共用。链式历史默认开；关闭让额外层每帧重置，可能闪烁，仅供诊断。

#### 界面与通用设置

| 设置 | 默认／选项 | 作用范围 |
| --- | --- | --- |
| 界面主题 | 全新安装 **Cyber Neon**；另有 Nexus Dark／Fluent Light／Midnight OLED／Neon Violet／Tactical Amber／Aurora Glass／黑曜石（Obsidian） | 只改变 NR Nexus 界面颜色，按游戏保存，不改变游戏调色或 NR 画质。已有配置缺少主题项时保留 Nexus Dark。 |
| 恢复默认主题 | Cyber Neon | 仅恢复主题；全部恢复也会将主题恢复为 Cyber Neon，神经渲染页恢复保留主题。 |
| 语言 | **Auto** 或 15 种语言 | 英、德、法、西、意、葡萄牙语（巴西）、俄、保加利亚、斯洛文尼亚、土耳其、泰、日、韩、简中、繁中。Auto 跟随 ReShade 的语言，后者未手动选择时跟随 Windows；未匹配的语言回退英文。选择名称保留英文便于找回。ReShade 为自身语言加载字体；插件检测到缺字会保持英文并在 `ReShade.log` 警告，需同时在 ReShade 选择对应语言，并检查自定义字体覆盖。 |
| 通知 | **开** | 控制游戏内启用／失败／健康提示；关闭仍可看覆盖层状态和诊断。 |
| 屏幕通知位置 | 九宫格、水平／垂直偏移、预览与重置 | 在**界面与通知**中调整。旧配置的百分比自定义位置原样保留；选择九宫格后使用像素偏移。 |
| 开发者视图 | **关**，默认现代视图 | 切换经典平铺布局，含英文技术／原始控件，共用同一配置，同一按钮可返回。 |
| 恢复全部默认 | 确认恢复／取消 | 恢复本游戏受管理的 NR、兼容性、快捷键、界面及诊断设置；弹窗可选恢复全部官方方案或清空全部自定义方案，两个选项默认关闭。 |
| 版本与关于 | 只读 | 显示插件版本、已加载 NR 运行时版本、游戏可执行文件名；插件与运行时版本独立。 |

<a id="zh-capture"></a>
#### 快捷键与截图

点击当前键位，再按想用的键。要改成组合键，先按住 **Ctrl、Shift、Alt** 中的一个或多个，再按主键，例如 **Ctrl+Shift+F6**。七项游戏内动作也支持独立手柄组合键；另有独立悬浮窗开关（合计八项）。在通用的快捷键或手柄设置中录入对应组合。要单绑一个修饰键，单独轻按并松开即可。按 **Esc** 或再次点击可取消。点击**清除**即可取消该项绑定，重启后仍然有效。改键或清除后，概览、通用和监视器中的快捷键提示会立即更新。若新键已被其他 Nexus 操作或 ReShade 菜单使用，录入时会提示占用者，并保留原键位。Nexus 会区分 **F6** 和 **Ctrl+F6**；游戏或其他覆盖层仍可能响应相同的按键。实测《荒野大镖客：救赎 2》中，**F6**、**Ctrl+F6** 和 **Alt+Shift+F6** 都会打开游戏拍照模式，《女鬼桥》里，**F11**、**Ctrl+F11** 和 **Alt+Shift+F11** 也都会切换全屏。遇到这种情况，请为该游戏换一个主键。

| 控件 | 默认／选项或范围 | 用途 |
| --- | --- | --- |
| 打开／关闭 Nexus 独立悬浮窗 | **Ctrl+F12**／手柄 **Menu+View** | 原生及 Bridge 使用同一快捷键，再按一次归还游戏输入。 |
| 开关 NR | **F6** | 开启或关闭神经渲染。 |
| 开关 Nexus 补帧 | **F7**；可改绑或清除 | 与补帧页的 Nexus 总开关相同。游戏自带或其他模组的补帧由各自控制。若页面提示需要重启，更改将在重启游戏后生效。 |
| 显示／隐藏监视器 | **F10** | 打开或隐藏运行监视器。 |
| 切换监视器模式 | **F8** | 切换监视器视图。 |
| 官方方案轮换 | **未绑定** | 指定快捷键即可轮换 Lite、Balanced 和 Max；清除绑定即可停用。 |
| 自定义方案轮换 | **未绑定** | 指定快捷键即可轮换可用的自定义 Slot，自动跳过空槽。 |
| 截图 | **F3** | 抓取一组对比图。 |
| 捕获来源 | **Auto**／Final presentation／Evaluated model buffers | Auto 默认捕获最终呈现，除非明确识别独立辅助窗口。模型缓冲捕获最后求值层的输入／输出，位于结果、传递、游戏色调映射和 UI **之前**，不是显示帧。 |
| 文件格式 | **PNG**／JPEG／PNG + JPEG | PNG 无损，JPEG 适合分享；HDR 保留 HDR，需合适查看器。 |
| 比较布局 | **Pair／成对**；Pair + side by side／另加并排 | 并排额外文件为左关、右开。 |
| JPEG 质量 | **95**，**80–100** | 仅 JPEG 输出显示；为适配体积可能降低质量，不缩分辨率。 |
| JPEG 体积上限 | **10 MB**，**0–50 MB** | 仅 JPEG 输出显示；0 不限，过大时检查导出状态。 |
| 立即截图 | 操作与状态 | 与快捷键同一请求，等待完成状态。 |

表中为新装或恢复默认时的键位。升级保留已保存的键位，包括主动清空的绑定。如果这款游戏原来用 **F11** 打开监视器、用 **F5** 截图，升级后仍然如此。原先关闭的方案轮换保持未绑定。如果旧配置没有补帧快捷键，升级会使用 **F7**，前提是其他 Nexus 动作和 ReShade 菜单未占用它。已保存的 0 保持未绑定；可在“切换 Nexus 补帧”行指定快捷键。

最终呈现捕获同一帧 Present NR 前后的画面，不含 ReShade 覆盖层，之后恢复处理位置；**跨阶段链暂不支持**。模型缓冲是最后求值层在结果编辑、游戏色调映射和 UI 前的输入／输出，适合排查模型；动态效果还需实际移动视角比较。

<a id="zh-status"></a>
### 常见问题与恢复

| 问题 | 操作 |
| --- | --- |
| Add-ons 中没有 NR Nexus | 按[安装步骤](#zh-install)确认 ReShade 支持完整 Add-on／API 18，再核对实际 EXE、`AddonPath` 和 `ReShade.log`；移出生效目录内的旧版或重复 NR Add-on。 |
| 开启后看不出变化 | 先用 F6 在同一游玩场景比较，检查状态是否正在运行、模型强度或已开启的结果调整强度是否为 0；Render／Upscaled 还需兼容 DLSS SR／DLAA。先按[快速上手](#zh-start)排查单层设置，再恢复自己的组合。 |
| NR 关闭 | 开启 Neural Rendering 或按 F6。 |
| 启动／等待 DLSS | 回到游玩画面稍候，Render／Upscaled 需兼容 DLSS SR／DLAA；持续等待看诊断原因。 |
| 缺运行时／不支持 GPU | 按[安装步骤](#zh-install)检查 DLL 搜索位置、Runtime 和[显卡兼容性](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#zh-gpu)。 |
| 部分运行／跳过／失败 | 展开原因，处理后用“重置 NR Feature 并清除失败锁存”重建运行状态。 |
| B 不可选 | 检查是否加载 310.9.16.0；其他兼容版本用 Auto／A。 |
| 结果滑块灰色 | 开启结果调整，额外层关闭结果继承，或查看不可用原因。 |
| 皮肤／结构受限 | 开启人物遮罩；独立皮肤会限制传入模型的结构值，见参数表。 |
| 尺寸组合不可用 | 按兼容性表改层数／位置，或恢复基础分辨率继承。 |
| GPU 时间暂无／过期 | 检查 NR 活动和计时开关，等待新读数；暂无是缺少当前测量。 |
| SDR 转 HDR 没有生效／过亮 | [核对 HDR 输出状态](#zh-sdr-hdr)，确认 Windows HDR 已开启，关闭重复转换器，再重启游戏。 |
| FG 倍率未知／回退 | 分开看 FG 活动与 NR 路径，检查资源和回退原因。 |
| 《女鬼桥》（DX12）开启独立补帧后，RTSS 监控叠层不显示，游戏启动不久就崩溃 | 退出游戏，用主包的 ReShade 6.9.1 完整 Add-on 版更新实际加载的 DLL；它保留了 [ReShade 6.9.0 的修复](https://reshade.me/releases/10394-6-9)。重启后在 `ReShade.log` 首行核对版本和路径。此前实测 ReShade 6.9.0 在 DX12 下配合 RTSS 7.3.7 无需单独配置此游戏。若在 DX11 下关闭补帧仍看不到叠层，请切换到 DX12。必须沿用 6.8.0 时，可在 RTSS 中添加 `TBC-Win64-Shipping.exe`，在 `Profiles\tbc-win64-shipping.exe.cfg` 的 `[RendererDirect3D12]` 段设置 `D3D11on12=0`，保留 Global 不变。 |
| 方案保存失败 | 解决权限／存储错误后重试，保存成功前不会继续切换；冲突时停止并发编辑，正常退出重载。 |
| 中文乱码／方框 | 乱码用辅助输入；方框同时检查 ReShade 语言及自定义字体。 |
| 截图繁忙／失败 | 等完成，检查状态、路径和日志；跨阶段链用 F6 或模型缓冲。 |
| XeFG 高亮瞬闪 | 归类为 XeFG 侧问题，不列为 NR Nexus 插件缺陷；可比较关闭 XeFG 的表现，并向 XeFG 提供方反馈复现步骤。 |

<a id="zh-reset"></a>
#### 恢复安全默认值

先保存喜欢的方案，需要时导出备份。只想重调一页用该页**恢复默认**；全面重来用**通用 → 开发与维护 → 恢复全部默认**并确认。

神经渲染页的**恢复默认**都会恢复标准均衡方案，使用 NR 单层、67% 工作分辨率、模型 B 和默认风格，解除当前槽关联并保留六个已保存方案。v2.3.0 还会恢复超分与 HDR 的默认设置，v3.0.0 重置 NR 时保留超分、场景感知、补帧和 HDR。在通用可恢复兼容、按键与界面设置。只有想更改已存方案时，才勾选**恢复全部官方方案**或**清空全部自定义方案**。全部恢复将主题改回 Cyber Neon，保留独立库和其他游戏。保留的支持例外见[高级说明](#zh-reset-details)。

“重置 NR Feature”重建运行状态；“恢复默认”重置保存设置；“恢复官方默认”只恢复所选官方方案。

<a id="zh-compatibility"></a>
### 高级诊断与特殊兼容性

遇到具体问题时查本节。修改前记录旧值，一次对比一项；显示不适用时按原因处理。

<a id="zh-edit-reuse"></a>
#### 隔帧编辑复用 x2（实验）

符合复用条件时，NR 每两个基础帧重新生成一次编辑，中间帧把编辑随运动应用到当前画面，以降低 GPU 开销。遮挡、颜色变化或越界导致重投影失效时，对应像素保留当前原色。**x2 是 NR 编辑的刷新间隔，与 FG 的输出倍率分别设置。** 此功能默认关闭。

在**神经渲染 → 执行链**的工作分辨率设置下方，打开**隔帧编辑复用 x2（实验）**，无需重启。关闭后恢复常规 NR，Present 按所选帧处理策略运行。开关随画质方案和共享预设保存。已有 `[RenoDX.DLSS5]` 配置键 `NREditReuse` 继续有效。

在**处理与兼容性 → 介入点**选择**超分后**或**超分前**，可对符合条件的单层及同介入点多层组合启用 x2。模型按实际请求判断，可用 A、B 或解析为受支持模型的 Auto。超分前仍在每个基础帧运行原有 SR，Ray Reconstruction 走兼容的超分后路径。

复用需要 NR Runtime 310.9.16.0、可写的当帧 HDR 颜色和匹配的深度、运动矢量及两轴 jitter 偏移。每轴偏移最大半个渲染像素，运动矢量须排除 jitter。同介入点的全尺寸 Pass 在兼容组合下可同时使用时域稳定和 x2。较低工作尺寸或只能复用整组最后结果的组合，若仍符合 x2 条件，则优先隔帧复用，整组或本档暂停累积。低分辨率的单层 Upscaled 使用普通双线性缩放、且空间结果调整为中性时也可复用；需要低格 Look 传输时则逐帧处理。跨介入点或实际绑定区域遮罩时继续逐帧处理，自适应分辨率准备与切档沿用原处理流程。

符合上述条件的 DX11 SR 后输出也适用同一复用规则，包括第三方提供的 D3D12 输出，以及原生 DX11 Bridge 的共享输出。原生 Bridge 完成 GPU 处理后才向游戏回拷；缺少 jitter 时按原设置逐帧处理，交付未完成时保留游戏原画，恢复后先刷新。

同开**自适应分辨率**和 **x2** 即请求组合。合格的上限尺寸可继续复用，实际换档后先刷新。原生 DX12 超分后的低档复用需要可用的已备档、单层模型 B、全幅 FP16、双线性缩放、空间结果调整为中性，以及同一输出的 FG 关闭凭据。FPS 暂时缺测时，已合法生效的低档保留尺寸和复用节奏，自动调档等待新样本。组合条件不齐时，低档可按原路径逐帧处理。原生 Bridge 的自适应低档按逐帧处理。

原生 DLSS FG 的 **Pre-FG Present x2** 也使用同一开关。选择 Present 并启用 Pre-FG 处理后，可在帧身份可靠、游戏提供完整输入、实际使用兼容上限尺寸的路径刷新／复用。同帧后续 MFG 可以沿用仍有效的完整结果，包括逐帧生成的结果。缺少可靠输入时沿用普通 Pre-FG 退路。《巫师 3》的早侧颜色交接及晚侧整组内容版本仍有阻塞。普通 Present 保留默认「每帧」。这些组合的动态画质和主观流畅度留待人工验收。

**普通 D3D12 Present x2**使用单层和固定全幅工作尺寸。FG 关闭时，在**处理与兼容性 → 介入点**选**呈现（Present）**，再在 **FG 高级设置 → FG 帧处理策略**选**游戏帧**（Game frames，`NRPresentFrames=1`）。游戏须把已确认的同帧 SR 图像整幅复制到当前 FP16 scRGB Backbuffer。无法确认同帧来源时保留原画，普通 HDR10/PQ 也保留原画。选择**每帧**（`NRPresentFrames=0`）可恢复按呈现帧处理。

Render／Upscaled 使用 FP16 scRGB。符合上述条件的固定尺寸 Upscaled x2 可与原生 DLSS FG 同时运行，继续使用神经渲染页的同一个开关。NR 在游戏 SR 输出上写回编辑，游戏随后按原流程交给 FG。XeFG 的 Present x2 使用单层和单 Backbuffer，可在既有条件下使用 FP16 scRGB 或 HDR10/PQ。可打开运行监视器，查看 x2 请求、生效状态，以及逐帧处理或保留原画的原因。

《巫师 3》部分 4K 超分后和 HDR10／PQ 场景已验证隔帧编辑复用 x2。此功能仍为实验性；若出现拖影、明暗跳变或卡顿，关闭 x2 对比逐帧 NR。

<a id="zh-paths"></a>
#### 可用组合

| 组合 | 当前范围 |
| --- | --- |
| DX11／DX12 Render → Upscaled | 支持逐层模型／外观／结果，可与原生 DLSS FG／MFG 或 XeFG 并用；需兼容 DLSS SR／DLAA，跨阶段交接有额外同步成本。 |
| 独立尺寸 | DirectX 支持跨 Render／Upscaled，以及同一 Render 或 Upscaled 的两层；同阶段三层以上实际尺寸一致。 |
| 普通 Present 两层不同尺寸 | 需确认 FG 关闭，排除 Pre-FG、混合 Present 和未知／开启的 FG；DX11 增加同步成本。 |
| 原生 Pre-FG 两层不同尺寸 | **暂不支持**，使用同尺寸或已支持的 Render／Upscaled 链。 |
| DirectX：Upscaled → Present | **实验性**，默认关闭；仅原生 DX12、DLSS SR／DLAA、两层 Upscaled → Present，关闭 RR 与 FG。还需当前帧来源、提交和队列证明；排除 Pre-FG、XeFG 和自动 FG 回退。常规使用优先上方组合。 |
| DirectX：Upscaled → Pre-FG、Render → Present、三阶段链 | **暂不支持**，DX11 跨 Present 混合链也不支持。 |
| Ray Reconstruction | Render 自动使用兼容的 Upscaled 路径。 |
| Vulkan | 原生 DLSS 超分前、超分后和兼容的呈现；最多四层按阶段组合，独立 33–100%。见[实测组合](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#图形-api-兼容性)。 |

<a id="zh-native-prefg-resolution"></a>
原生 Pre-FG 使用相同工作尺寸；若要使用不同尺寸，选择支持的 Render → Upscaled 组合。

实测范围见[显卡与 API 兼容表](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#简体中文)和[游戏兼容性](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility#简体中文)。

#### 呈现和补帧前的 NR 输入

NR 可使用呈现或补帧前对应阶段提供的输入。请在**诊断**中查看实际路径，v3.0.0 可在[场景数据](#zh-scene-feed)中查看实际输入。已有的补帧功能仍通过游戏或相应工具设置。

**两路画面共用双 Pass 结果（实验功能）。** 在 DX12 HDR10 下使用原生 DLSS 帧生成时，将两个 Pass 都设为 **Present**，**Pre-FG** 保持**自动**。NR Nexus 确认两路来自同一场景，并验证游戏的 HUD 混合方式后，只对无 HUD 画面执行一组双 Pass。补帧使用这份结果，显示的游戏帧在此基础上合回原有 HUD，包括半透明部分。每张游戏帧的模型调用由四次减至两次。首次校准期间或无法匹配时，两路仍各自处理。

<a id="zh-xefg-colors"></a>
#### XeFG：单层 Backbuffer 与双链选择

默认开启**诊断 → 补帧输入（高级）→ XeFG 单颜色处理**。在 **XeFG + Present、UI Mode 为 AUTO、UI Composition 关闭**时，仅对包含 HUD 的 Backbuffer 执行 NR；1 Pass 执行一次模型调用，2 Pass 执行两次，模型、工作分辨率及所选 Pass 数不变。相比同时处理 HUDLess 和 Backbuffer 的双链，减少一条完整 NR 链的开销，实际 FPS 仍随游戏和设置变化。

升级时会一次性将旧配置的此项切到开启，其他画质参数保持原值。若单颜色模式在某游戏出现新增的 HUD 或帧生成兼容问题，关闭此项并**重启游戏**，恢复可用 HUDLess 与 Backbuffer 的原双链处理；之后的手动选择会保存。仅切换 NR 开关无需重启。

启用 UI Composition 或使用其他 UI Mode 时沿用既有兼容路由，不强制省略 HUDLess。OptiScaler 开启 UI Composition 且 XeFG 实际消费 HUDLess 时会使用双链，让两路场景颜色都经过 NR；UI 合成仍由 XeFG 完成。插件不自动修改 `OptiScaler.ini`，路由依据 SDK 实际启用状态。若优先使用单层性能，可自行在游戏或 OptiScaler 的 XeFG 设置中关闭 UI Composition，并重启游戏。此设置不改变 Render／Upscaled 或原生 DLSS FG 的策略。单层 Backbuffer 仍处理 HUD，并非单次 NR 后重组 UI 的功能。

**确认实际路径：** 游戏目录的 `ReShade.log` 中，`DLSS5 FG interval` 日志的 `last_nr_route` 表示该条记录最后一帧实际处理：`single_backbuffer` 为单层，`dual_chain` 为双链。`last_nr_route_reason=ui_composition` 表示 UI Composition 需要该兼容路径，`manual_dual` 表示手动保留双链，`ui_mode` 表示当前 UI Mode 路由；`single_color_default` 表示默认单层策略生效。`not_processed` 表示该帧未处理，应结合原因查看；`single_hudless_composed` 是既有 HUDLess 处理后合成路径。`nr_service` 中的 HUDLess／Backbuffer 和模型调用数则是整个日志区间的累计值，链数与 Pass 数分别计量。

<a id="zh-gpu-details"></a>
#### 深入查看 GPU 成本

**NR 开销计量**默认开，**GPU 分阶段计时**默认关，可在详细诊断开启。DX12／DX11 Bridge 支持查看各层位置、模型配置、工作／输出尺寸和 GPU 耗时，及 Encode、模型求值（NGX）、Resolve、阶段总耗时。

GPU 时间描述 NR 工作；悬停监视器帧率可查看当前来源。优先显示可归属的 PresentMon 实测数据。跨阶段的 **参考合计**与独立 Pass 数据见上方[性能 HUD](#zh-diagnostics)说明。FG、CPU 瓶颈和限帧影响整体 FPS，整体流畅度在游戏中比较；目前不显示缺少可靠瓶颈依据的“无 NR FPS”估算。Look 已含于 Resolve，NGX 含边界操作；读数须新鲜、已完成且匹配当前配置。模型标签是兼容规则解析后的配置，运行时内部网络不提供回读。

GPU A/B 每组收集 16 有效样本，开始／重建后 1 秒稳定期、10 秒超时；显示中位数、波动和 B−A，只接受一层实际尺寸变化。场景、位置、模型、FG、HDR 和其他设置保持相同；采集中改设置或换场景需重新采集。

比较配置开销使用上方的 **GPU A/B 实测**。旧固定像素模型的 Faster 预测入口已撤下。**NR edit trace**默认关，仅 D3D12，以日志／CSV 记录改变量供排查。

<a id="zh-profile-details"></a>
#### 方案文件与文字输入

- 共享库默认 `%LOCALAPPDATA%\NR Nexus\Presets\`；槽位按游戏存于 `%LOCALAPPDATA%\NR Nexus\Profiles\<32hex-id>\slots.json`。备份／迁移前正常退出。
- **画质**含基础模型、外观、结果、第 1 层位置与尺寸及上采样。**画质＋叠层**增加已启用的层。**完整备份**还包括停用层和允许的兼容、通用设置。跨游戏优先分享画质范围。导入备份前检查兼容选项，改动启动期 Hook 后请重启。
- **v3.0.0。** [六个全链路槽位](#zh-game-preset)可一起保存 NR 各层、超分、场景感知、运动估算和补帧。导入旧版部分配置时，缺失的设置保持不变。旧字段 `NRPresentGuides`（0、1、2）仅供文件往返，不影响处理。直接按**画质＋叠层**导出槽位也会保留停用层。
- 恢复完整备份时，勾选**包含游戏兼容性设置**可应用保存的游戏设置。缺键一般保留当前值。旧版已生效的光流 DLAA 会迁移到**DLSS 超分 → 原生抗锯齿 / DLAA**。单独留存的未生效 DLAA 请求不会开启超分。[字段和迁移说明](PRESET_FORMAT.md)
- 只导出允许设置及元数据，不含日志、截图、存档、报告上传设置或其他 Add-on 配置。文件在本机验证和应用；用普通本地目录，网络路径、重解析点和硬链接会被拒绝。
- 清空槽位保留当前运行配置和库文件；删除库文件须确认。损坏、只读或未来格式数据受保护，先备份并解决提示问题。
- 名称／作者／来源游戏各限 128 UTF-8 字节，描述 2048 字节，中文较早到上限。辅助输入点“应用”返回表单再保存；单行窗 Enter 不应用，Esc 优先取消输入法组合。

格式工具参考 [PRESET_FORMAT](PRESET_FORMAT.md)。

#### SDR／HDR、深度与运动参数

来源编码错误、HDR 亮度异常或运动方向有误时才改对应项。通常保持 **HDR／编码 Auto、深度用游戏标志、运动 X/Y=1、链式历史开**；可先恢复高级页默认排除自定义值，再逐项测试。

| 控件 | 默认；选项／范围 | 生效条件与用途 |
| --- | --- | --- |
| HDR 模式 | **Auto**；Classic（手动）、Anchored（手动）、Display（固定） | HDR 输入准备及传回流程，通常从 Auto 开始。 |
| 代理锚点 | **4 nits**；**0.5–32** | Anchored／Display 显示，用于绝对校准 HDR；相对 HDR 用对应来源缩放路径。 |
| 来源编码 | **Auto**，SDR／相对、Linear、PQ／10000 nits | 来源声明有误时可手动选择。Vulkan Present 在 Auto 下能识别声明的 HDR10（PQ、BT.2020）与 scRGB，关闭 HDR 亮度保护后仍会识别。 |
| 线性单位 | **0**，**0–10000 nits** | 线性值 1.0 对应的亮度。设为 **0** 时，Auto 优先使用已知单位，如 scRGB 的 80 nit，未校准的线性来源使用相对缩放。设为正值可手动指定。 |
| 原色 | **Auto**；BT.709、BT.2020、AP1（ACEScg） | 仅提示标签，不执行色域转换。 |
| PQ 校准 | **1**；**0.005–16** | PQ 来源增益，旧迁移配置可能保留不同值。 |
| 纸白 | **203 nits**；**80–1000** | PQ HDR 桥接锚点，SDR 忽略。 |
| 场景白色比例 | **2.5375**；**0.005–16** | 浮点 HDR／经典来源缩放，PQ 使用纸白／校准。 |
| 暗部底值去除 | **Auto**；Always、Smooth Auto | 浮点 HDR：Auto 避免对相对亮度来源去除，Always 强制，Smooth Auto 平滑自动边界。 |
| HDR 传递 | **1**；**0–1** | 浮点 HDR 的暗部底值去除量，或其他 HDR 路径的传递量。SDR 或相对 HDR 自动策略无可去除量时禁用，原因见提示。 |
| 颜色强度（Color） | **1**；**0–1** | 浮点 HDR 的神经改变量比例，与结果 Colour 控件不同。 |
| 色度限制 | **1 档**；**0.25–2** | 限制亮度增益两侧的色度传递。 |
| 神经传递 | **Bounded ratio**；Consistent（曲线感知） | Display 编解码 HDR 传递；模型输入相同，Consistent 补偿代理曲线。 |
| HDR 亮度保护 | **1**，**0–1** | 以每组首遍前的 HDR 原图为基准，保护高光和近黑区域；普通中间调完整保留每遍的 NR 编辑。调低可减弱保护，设为 **0** 关闭保护。SDR 不受影响。 |
| 风格高光保护 | **0**，**0–2 档** | 使用 Display 编解码时，可另行限制 Natural／Cinematic 风格压暗高光的幅度。**0** 和 **2** 都不加这层限制。 |
| 近黑颜色保护 | **开** | 除数类 HDR 传递，防止近黑模型色噪被放大。 |
| 亮度来源 | **Auto**；v1（帧计量）、v2（游戏曝光） | 仅相对 HDR，Auto 有可用证据时用游戏曝光，否则帧计量。 |
| 归一化 | **Stable／稳定**；Off（逐帧原值）、Slew | 相对自动缩放来源；绝对校准来源用固定单位。 |
| 提亮／压暗速度 | **4／0.5 档/秒**；**0.1–64／0.05–16** | Stable 模式，快速响应变亮、缓慢放松。 |
| 黑场保持／切镜重新初始化 | **开** | 仅 Stable，黑场／加载时保持缩放，有可用切镜证据时重置基准。 |
| Slew 步长 | **0.020 档/帧**；**0–0.5** | 仅 Slew 显示，0 相当于 Off。 |
| 深度 | **使用游戏 NGX 标志**；强制正向／反向 | 仅覆盖错误声明。 |
| 运动比例 X／Y | **各 1**；**各 −2 到 2** | 缩放游戏运动矢量，负值翻转轴。 |
| 链式历史 | **开** | 每层保留独立历史；关则额外层每帧重置，仅供诊断。 |

#### Present 专用诊断

P0 Present diagnostics 用于复现具体缺陷。日常保留 **SDR 恢复 Off、HDR 底值 Off、绕过关、模型 UI／引导继承、额外捕获关**；暗带／文本框问题先恢复 SDR 恢复 Off。

| 控件 | 选项／通常初值 | 边界 |
| --- | --- | --- |
| Present 恢复范围 | 确认全新配置为**最终 Present 与 pre-FG**；或仅最终 Present | 已有配置缺少范围键时可能显示继承：保持已有 SDR 行为、HDR 仅最终 Present；owner／service 说明有效域。未来版本／只读配置禁止编辑。 |
| Present SDR 恢复 | 新配置／正常迁移为 **Off（推荐）**；Legacy（继承）、Legacy Auto、Legacy Every block、Legacy Smooth | 仅策略有效且可写的 SDR Present；已有显式诊断选择可保留。Off 避免旧逐块扣除引起暗带／文本框。 |
| Present HDR 底值 | **Off（推荐）**；Legacy、Legacy Smooth | 仅 HDR 策略及域有效时，查看原因和只读状态。 |
| 绕过 HDR 底值 | **关**，仅会话 | 保留测量与历史，只跳过应用，不保存。 |
| 绕过 SDR 恢复／宿主外观 | **关** | 单独排查恢复、宿主结果调整或时域稳定。绕过宿主外观仍保留模型输入采样。 |
| Present 模型 UI | **Inherit／继承**；强制关／开 | 覆盖 Present 各层最终模型 UI 标志，改动重置历史。 |
| Present 诊断引导 | **Inherit／继承**；要求真实／中性 | 要求真实时，缺少匹配资源即拒绝。 |
| 捕获阶段平面 | **关** | 截图额外保存同帧诊断数据，含原始浮点平面。 |
| HDR 捕获模式 | **CommitCore**；ModelTrace（ROI） | 原始诊断捕获，不是普通截图；默认 ROI x/y 为 **0/0**，宽高 **256/128**。 |

ROI、单次 HDR、120 次 HDR Present 和 P0 捕获生成额外数据，可能掉帧，按需使用。坐标非负、尺寸正，HDR 捕获需活动 HDR 路径；等状态完成，可取消 HDR 序列。

<a id="zh-reset-details"></a>
排查兼容问题时，先关闭游戏，在 `ReShade.ini` 的 `[RenoDX.DLSS5]` 下设置 `EnableHooks=0`，再启动游戏进入**安全模式**。Nexus 菜单仍可打开，游戏继续使用自己的渲染和超分，DX11 下也保留游戏原有的 FSR 2。正常启动不受影响。

全部恢复保留启动支持策略 EnableHooks／DX11Source／ForeignNr、兼容例外 NRSdrBlackRestore 和未识别键，需按具体故障单独检查。分享报告前按[隐私说明](#zh-diagnostics)复查。

[中文目录](#zh-contents) · [English contents](#contents) · [返回 Wiki 首页](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki)
