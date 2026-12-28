# NR Nexus — Build, test and package / 构建、测试与打包

[English](#english) · [简体中文](#简体中文) · [README](../README.md)

## English

For developers: use Windows x64, Git, PowerShell 7, Visual Studio 2022's C++
tools **including CMake**, **MSVC 14.44**, and **Windows SDK 10.0.26100.0**.
The shader toolchain needs FXC from that SDK, DXC 1.9.2602 or later and Slang
2026.14.1 or later. The setup command below obtains the pinned DXC/Slang builds
and copies the SDK's FXC; downloads and SHA-256 values are in
[host/tools.lock.json](../host/tools.lock.json).

```powershell
git clone --branch dev https://github.com/williamstosh/DLSS5-NR-Nexus.git
cd DLSS5-NR-Nexus
pwsh ./tools/setup-build-tools.ps1
pwsh ./tools/setup-host.ps1
pwsh ./tools/setup-vulkan-headers.ps1
pwsh ./tools/setup-temporal.ps1
pwsh ./tools/build.ps1 -ToolRoot .local/shader-tools -Configuration Release
```

On the development branch, use a D-drive checkout for the fixed temporal dependency preparation.
[host/temporal-lock.json](../host/temporal-lock.json) pins the frame generation and optical flow inputs.
The output is **`build/Release/renodx-dlss5.addon64`**. This checkout places the companion DLL and assets in **`build/Release/NR-Nexus/`**. The development build also compiles a portable PresentMon-based collector from the pinned source into `NR-Nexus/monitor/`, with its license; the first build downloads the verified upstream source files. No PresentMon service installation is needed.

Ordinary and DEV builds share the pinned host's Detours library. The build
script reuses the archive, PDB and generated headers when their recorded
source, transitive compiler inputs, toolchain, options and output hashes still
match. It rebuilds Detours when an input changes or a required output is
missing or damaged. Run builds against the same host sequentially. The targeted
incremental-build regression is `pwsh ./tests/run-detours-build-tests.ps1`.

The first ordinary or DEV build also prepares the MIT Frayxel 0.8.4 D3D12 runtime from [locked upstream files](../host/frayxel-source-lock.json) and the [device-identity compatibility patch](../host/frayxel-device-identity.patch) and [HUD-protection shader patch](../host/frayxel-hud-protection.patch). This replaces neither ReShade nor NVIDIA runtime code. Subsequent builds reuse the verified local SDK. The ZIP includes only the resulting DLL and its original MIT license, in both full and Core downloads. Packaging verifies the candidate's source/build receipt and DLL digest; compiler-dependent binary bytes need not match another developer's build. The upstream 0.8.1 release binary is available for comparison via `pwsh ./tools/setup-frayxel.ps1 -Official`.

The Windows ZIP includes the XeSS-FG Tensor Core component and the NVIDIA Streamline runtime. Tensor Core acceleration is on by default for compatible NVIDIA RTX systems, and Nexus recommends Streamline output where supported. The following steps are for local builds. Standard XeSS-FG uses the bundled Intel runtime and needs neither component. From your source checkout, run the setup for the mode you want. Tensor builds `xefg_cuda_layers.fatbin` locally from the project's CUDA source. Streamline extracts the **NVIDIA Streamline SDK 2.14.16** runtime (including DLSS-G and Reflex) and preserves its notices. To use an existing official Streamline ZIP, pass `-Archive <path>`.

```powershell
pwsh ./tools/setup-xefg-tensor.ps1
pwsh ./tools/setup-xefg-streamline.ps1
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline -VerifyOnly
```

For just one component, run its setup and pass only its switch to both staging commands. Omitting a switch leaves any previously staged files in place. If setup or staging reports a conflicting file, back it up and move it out of the indicated directory before repeating the steps. This checkout stages `NR-Nexus/xefg_cuda_layers.fatbin` and `NR-Nexus/streamline/`. A Windows ZIP built from this checkout includes both verified components directly from their setup directories. No separate staging step is needed for packaging.

For a verified comparison of pinned DLLs, their signatures, and the files actually staged, see [Runtime input verification](#runtime-input-verification).

For the first local Windows x64 package, install x64 CPython **3.12.14** and MSVC **14.44.35207** with the SDK above. With that Python on `PATH`, build and stage the pinned full Add-on ReShade, then create the ZIP. Use `-DlssNrArchivePath` to reuse a matching NR source archive.

The example includes NVIDIA VFG, VSR and TrueHDR using the optional NVIDIA VFX wheel. The packager checks the wheel's SHA-256 against [host/nvidia-vfg-lock.json](../host/nvidia-vfg-lock.json). Omit the wheel download and `-NvidiaVfgWheelPath` to build a local full package without those NVIDIA VFX components. The TrueHDR DLL and original notices are included in the Core for reuse of existing matching runtime caches; a Core is not a standalone first-install package. NVIDIA VFX binaries are subject to the bundled NVIDIA Software License Agreement and AI Product-Specific Terms; see [Third-party notices](../THIRD_PARTY_NOTICES.md).

```powershell
pwsh ./tools/setup-bundled-reshade.ps1 -PythonExe (Get-Command python.exe).Source
$nrArchive = 'tmp/release-package/dlssnr-runtime.zip'
if (-not (Test-Path -LiteralPath $nrArchive)) {
    New-Item -ItemType Directory -Path (Split-Path -Parent $nrArchive) -Force | Out-Null
    $nr = (Get-Content -Raw host/dlssnr-runtime-lock.json | ConvertFrom-Json).archive
    Invoke-WebRequest -Uri $nr.url -OutFile $nrArchive
}
$wheel = (Get-Content -Raw host/nvidia-vfg-lock.json | ConvertFrom-Json).wheel
$wheelPath = Join-Path (Split-Path -Parent $nrArchive) $wheel.filename
if (-not (Test-Path -LiteralPath $wheelPath)) {
    Invoke-WebRequest -Uri $wheel.url -OutFile $wheelPath
}
pwsh ./tools/package.ps1 -DlssNrArchivePath $nrArchive -NvidiaVfgWheelPath $wheelPath
```

For a local build without a ZIP, the wheel is optional at compile time. To stage VSR, extract `nvvfx/libs/nvngx_vsr.dll` from that wheel under `.local/temporal/nvidia-vfx-python-<wheel.version>/`, preserving the subfolders. Rerun `tools/build.ps1` as above. It checks the DLL's SHA-256 before copying it to `build/Release/NR-Nexus/`.

The setup command writes `.local/reshade-package/stage`. Reuse that stage when packaging again with the same ReShade lock. If the lock changes, run setup with a fresh `-WorkDirectory` and pass its `stage` subfolder to `tools/package.ps1` via `-ReShadePackageDirectory`. Keep companion files in their package layout when testing. The package includes the FG provider. The [DA2 research archive](https://github.com/williamstosh/DLSS5-NR-Nexus/blob/archive/depth-estimation/docs/DEPTH_ESTIMATION_ARCHIVE.md) preserves the retired depth-estimation source and measurements. Current builds do not require the model.

Run software regressions with `pwsh ./tools/run-tests.ps1 -Suite all -SoftwareOnly`.
For controller input isolation and return, use `pwsh ./tools/run-tests.ps1 -Suite ui-controller-input -SoftwareOnly -UiPreview None`. It uses real Win32 Detours with deterministic mock XInput devices, without launching a game or attaching a physical controller. Core CI compares ordinary and DEV results.
Vulkan tests prepare pinned, SHA-256-checked public headers under `.local/`.
`SoftwareOnly` compiles this native GPU case without running it; omit that switch
to execute it. Software tests need no NGX SDK library; explicit native NGX cases
require the SDK library and runtime paths. For the D3D11 final Present color
regression, use the opt-in suite `dx11-present-native` with
`-NativeReShadeHostPath`, `-NativeNgxSdkLibraryDirectory`, `-NativeNgxRuntimePath` and
`-NativeNgxProjectIdPath`. Use a separate, project-owned full ReShade Add-on
DLL, not a game installation.

For an offscreen view of the production menu, run `pwsh ./tools/preview-ui.ps1`
with a Python containing NumPy/Pillow (`-PythonExecutable <python.exe>`).
Open `artifacts/ui-snapshots/latest/index.html` locally. Quick/Full previews,
scene selection and checked documentation-image updates share the same ImGui
capture source; see the [snapshot workflow](UI_SNAPSHOTS.md).

[host/lock.json](../host/lock.json) pins RenoDX and its dependencies;
[host/renodx-compat.patch](../host/renodx-compat.patch) supplies the required host
interfaces. Setup fetches these public sources and links this checkout as
`src/addons/dlss5`; an arbitrary upstream checkout is not a substitute.

Shader discovery is limited to this project's `shaders/` directory; place new
shaders there as well. Historical bytecode under `tmp/`, `build/` or other
directories is excluded from the add-on's shader inputs. Root changes refresh
that target's generated shader cache; repeated configuration preserves incremental outputs.
After building, run
`pwsh ./tests/run-shader-input-tests.ps1` to check input isolation, incremental
updates and old-cache migration; no game or NVIDIA Runtime is required.
If an older host reports a `CMakeLists.txt` compatibility-input mismatch, apply the new build entry from
the project root:

```powershell
git -C .local/renodx apply --include=CMakeLists.txt (Resolve-Path host/renodx-compat.patch)
```

Replace `.local/renodx` for a custom host location. Newly initialized hosts
already include this change.

Setup creates new directories and refuses overwrites. On an initialized
checkout, reuse the prepared host/tools and rerun the build. Existing shader
tools can be supplied with `-ToolRoot <shader-tool-directory>`. For a different
host location, use setup's `-HostRoot <new-directory>` and build's
`-RenodxRoot <same-directory>`. Vendor SDK/runtime terms still apply; runtime
DLLs, models and game assets are obtained separately.

<a id="automated-builds-and-releases"></a>

#### Versions and releases

[version.h](../version.h) defines the add-on version; Git commits identify the source.
`dev.N` and optional `rc.N` identify pre-releases. Use the [latest stable release](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest) for installation;
see [Release Notes](https://github.com/williamstosh/DLSS5-NR-Nexus/releases) for earlier stable and pre-release feature changes.
[CI](../.github/workflows/ci.yml) checks source version and diff formatting on branches and PRs; full software release preflight runs locally. Version tags trigger the
[release workflow](../.github/workflows/release.yml). It verifies a successful branch check on the identical source tree, builds cleanly from the tag, checks the version, development-diagnostic isolation, package and DLL/ZIP SHA-256, and prepares a release draft.
The Windows ZIP includes NR-Nexus-Quick-Start.txt; the complete player guide is on the Wiki. Licenses are in licenses/ and the package version is in NR-Nexus/VERSION.txt.
For an unpublished local package, use the usual package command with `-LocalDevelopment` (and `-LocalSourceCommit <full build commit>` when packaging a previously frozen binary). The PE version stays unchanged; the ZIP name and installed VERSION.txt identify the local build separately from a tagged release. RHI Core manifests retain the actual base version.

### Publishing player documentation

The [Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki) is the complete online player manual. Keep docs/USER_GUIDE.md as the versioned publication source, including reviewed screenshots. When preparing documentation for a release, reconcile existing Wiki edits with the source, update the affected sections in both languages, publish the matching revision, and point image links to that revision. Change Preview/Development labels only when the relevant features ship. Compatibility tables and community results are maintained on the Wiki; do not create parallel copies. The full ZIP includes only the brief distribution/NR-Nexus-Quick-Start.txt, not the full manual or its image assets. Keep older tags and released ZIPs unchanged.

## 简体中文

开发者需准备 Windows x64、Git、PowerShell 7、Visual Studio 2022 C++ 工具
（**含 CMake**）、**MSVC 14.44** 和 **Windows SDK 10.0.26100.0**。
着色器工具链需要该 SDK 的 FXC、DXC 1.9.2602 或更新版本，以及 Slang 2026.14.1
或更新版本。下列初始化命令获取固定版本的 DXC／Slang 并复制 SDK 的 FXC；
下载地址及 SHA-256 固定于 [host/tools.lock.json](../host/tools.lock.json)。

```powershell
git clone --branch dev https://github.com/williamstosh/DLSS5-NR-Nexus.git
cd DLSS5-NR-Nexus
pwsh ./tools/setup-build-tools.ps1
pwsh ./tools/setup-host.ps1
pwsh ./tools/setup-vulkan-headers.ps1
pwsh ./tools/setup-temporal.ps1
pwsh ./tools/build.ps1 -ToolRoot .local/shader-tools -Configuration Release
```

开发分支在 D 盘目录准备时域依赖。[host/temporal-lock.json](../host/temporal-lock.json) 固定帧生成和光流依赖的版本。
当前源码的产物为 **`build/Release/renodx-dlss5.addon64`**，配套 DLL 和资源位于 **`build/Release/NR-Nexus/`**。开发版也会从固定版本的 PresentMon 源码编译便携采集器及其许可，放在 `NR-Nexus/monitor/`；首次构建下载并校验上游源文件，无需安装 PresentMon 服务。

普通和 DEV 构建共用固定宿主的 Detours 静态库。构建脚本核对记录的源码、编译器传递依赖、工具链、构建参数及产物哈希；一致时复用静态库、PDB 和生成头，输入变化或必要产物缺失、损坏时才重编。同一宿主的构建仍须串行。可运行 `pwsh ./tests/run-detours-build-tests.ps1` 定向回归增量构建。

首次普通或 DEV 构建还会从[锁定的上游源码](../host/frayxel-source-lock.json)及[设备身份兼容补丁](../host/frayxel-device-identity.patch)、[HUD 保护着色器补丁](../host/frayxel-hud-protection.patch)编译 MIT 许可的 Frayxel 0.8.4 D3D12 运行库，不修改 ReShade 或 NVIDIA 运行库代码。后续构建复用已校验的本地 SDK。完整包和 Core 包只分发生成的 DLL 及原版 MIT 许可。打包校验该候选的源码构建凭据及 DLL 哈希，不要求不同机器编译得到相同 PE 字节。需要上游 0.8.1 发布包原版对照时运行 `pwsh ./tools/setup-frayxel.ps1 -Official`。

Windows 主包已包含 XeSS-FG 的 Tensor Core 组件和 NVIDIA Streamline 运行库。在兼容的 NVIDIA RTX 显卡上默认开启 Tensor Core 加速；支持 NVIDIA Streamline 输出时会优先推荐。下列步骤用于本地构建。普通 XeSS-FG 使用随包的 Intel 运行库，两者都不需要。在相应版本的源码目录按所需功能准备。Tensor 脚本从项目 CUDA 源码在本地编译 `xefg_cuda_layers.fatbin`。Streamline 脚本从 **NVIDIA Streamline SDK 2.14.16** 提取运行库（含 DLSS-G 和 Reflex）并保留许可文件。若已有官方 Streamline ZIP，可用 `-Archive <路径>` 指定。

```powershell
pwsh ./tools/setup-xefg-tensor.ps1
pwsh ./tools/setup-xefg-streamline.ps1
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline -VerifyOnly
```

只使用一个组件时，运行对应的准备脚本，并在后两条命令里只保留对应的功能开关。省略开关会保留上次已放入的文件。如准备或部署时提示文件冲突，请先备份并移走报错的旧文件，再重新执行。当前源码会将组件放在 `NR-Nexus/xefg_cuda_layers.fatbin` 和 `NR-Nexus/streamline/`。从当前源码制作 Windows ZIP 时，打包脚本直接读取准备脚本核验过的两项组件，无需先手动放入构建目录。

锁定 DLL、签名和实际入包文件的逐项结果见[运行库输入核验](#runtime-input-verification)。

首次本地打包 Windows x64 安装 ZIP 时，除上述 SDK 外还需 x64 CPython **3.12.14** 和 MSVC **14.44.35207**。将该版本的 Python 加入 `PATH`，先从源码构建并暂存锁定的完整 Add-on ReShade，再打包。已有相同的 NR 源归档时，可用 `-DlssNrArchivePath` 指定，无需重下。

下面的示例使用可选 NVIDIA VFX wheel，同时打包 NVIDIA VFG、VSR 和 TrueHDR。打包脚本按 [host/nvidia-vfg-lock.json](../host/nvidia-vfg-lock.json) 核对 wheel 的 SHA-256。若无需这些 NVIDIA VFX 组件，可省略 wheel 下载步骤和 `-NvidiaVfgWheelPath` 参数生成本地完整包。Core 包包含 TrueHDR DLL 及原始许可文件，可复用匹配的旧运行库缓存；Core 不是独立首次安装包。NVIDIA VFX 专有运行库适用随包提供的 NVIDIA 软件许可及 AI 产品专项条款；详见[第三方声明](../THIRD_PARTY_NOTICES.md)。

```powershell
pwsh ./tools/setup-bundled-reshade.ps1 -PythonExe (Get-Command python.exe).Source
$nrArchive = 'tmp/release-package/dlssnr-runtime.zip'
if (-not (Test-Path -LiteralPath $nrArchive)) {
    New-Item -ItemType Directory -Path (Split-Path -Parent $nrArchive) -Force | Out-Null
    $nr = (Get-Content -Raw host/dlssnr-runtime-lock.json | ConvertFrom-Json).archive
    Invoke-WebRequest -Uri $nr.url -OutFile $nrArchive
}
$wheel = (Get-Content -Raw host/nvidia-vfg-lock.json | ConvertFrom-Json).wheel
$wheelPath = Join-Path (Split-Path -Parent $nrArchive) $wheel.filename
if (-not (Test-Path -LiteralPath $wheelPath)) {
    Invoke-WebRequest -Uri $wheel.url -OutFile $wheelPath
}
pwsh ./tools/package.ps1 -DlssNrArchivePath $nrArchive -NvidiaVfgWheelPath $wheelPath
```

只在本地编译时无需 wheel。如要直接在构建目录部署 VSR，请从上述 wheel 中将 `nvvfx/libs/nvngx_vsr.dll` 按原有子目录解压到 `.local/temporal/nvidia-vfx-python-<wheel.version>/`，再按前文命令运行 `tools/build.ps1`。脚本核对 DLL 的 SHA-256 后，将它放入 `build/Release/NR-Nexus/`。

准备命令将产物放在 `.local/reshade-package/stage`。ReShade 锁定输入相同时，后续打包可复用该目录。锁定输入变化时，可用 `-WorkDirectory` 指定新目录运行准备命令，再通过 `-ReShadePackageDirectory` 将其 `stage` 子目录传给 `tools/package.ps1`。测试时保持包内伴随文件布局。包内含 FG 组件。已退役的 DA2 深度估算源码和实测数据见[研究归档](https://github.com/williamstosh/DLSS5-NR-Nexus/blob/archive/depth-estimation/docs/DEPTH_ESTIMATION_ARCHIVE.md)，当前构建无需准备该模型。

软件回归入口为 `pwsh ./tools/run-tests.ps1 -Suite all -SoftwareOnly`。
手柄输入隔离及归还使用 `pwsh ./tools/run-tests.ps1 -Suite ui-controller-input -SoftwareOnly -UiPreview None`。该离屏测试使用真实 Win32 Detours 及合成 XInput 数据，不启动游戏或连接实体手柄。Core CI 对照普通／DEV 结果。
Vulkan 测试会在 `.local/` 准备固定且校验 SHA-256 的公开头文件；`SoftwareOnly`
只编译该原生 GPU 用例，省略此开关才能运行。软件测试不需要 NGX SDK 库，
显式原生 NGX 用例才需要指定 SDK 库及 Runtime。D3D11 最终 Present 画面回归用例
`dx11-present-native` 需显式选择，并指定 `-NativeReShadeHostPath`、
`-NativeNgxSdkLibraryDirectory`、`-NativeNgxRuntimePath` 和 `-NativeNgxProjectIdPath`；
请使用项目内独立的 ReShade 完整 Add-on DLL，不直接使用游戏内安装文件。

开发时可用 `pwsh ./tools/preview-ui.ps1` 离屏查看生产菜单，Python 需 NumPy／Pillow
（可传 `-PythonExecutable <python.exe>`）。直接打开 `artifacts/ui-snapshots/latest/index.html`。
Quick／Full、指定场景及经检查的文档配图更新共用真实 ImGui 捕获，见[快照工作流](UI_SNAPSHOTS.md)。

[host/lock.json](../host/lock.json) 固定 RenoDX 宿主及依赖，
[host/renodx-compat.patch](../host/renodx-compat.patch) 补齐所需宿主接口。
初始化获取这些公开源码，并将本仓库链接为 `src/addons/dlss5`；
任意上游检出不能直接替代兼容宿主。

构建只从本项目的 `shaders/` 发现着色器输入，新增 Shader 也应放在该目录。
`tmp/`、`build/` 和其他目录中的历史字节码不会参与插件着色器构建。
首次接管或更换输入根时会自动重建该目标的生成 Shader 缓存，同根重配保留增量产物。
完成构建后，可运行 `pwsh ./tests/run-shader-input-tests.ps1` 检查输入隔离、增量更新和旧缓存迁移；无需游戏或 NVIDIA Runtime。
若旧宿主在构建时提示 `CMakeLists.txt` 兼容输入不匹配，可从项目根目录补上新增的构建入口：

```powershell
git -C .local/renodx apply --include=CMakeLists.txt (Resolve-Path host/renodx-compat.patch)
```

自定义宿主位置时替换命令中的 `.local/renodx`；新初始化的宿主已包含该改动。

初始化仅创建新目录，拒绝覆盖。已初始化的检出复用现有宿主／工具，只需重新构建；
也可用 `-ToolRoot <shader-tool-directory>` 指定现有着色器工具。
自定义宿主位置时，向初始化传 `-HostRoot <new-directory>`，向构建传
`-RenodxRoot <same-directory>`。厂商 SDK／Runtime 仍适用各自许可，
Runtime DLL、模型和游戏资源另行获取。

<a id="自动构建与发布"></a>

#### 版本与发布

[version.h](../version.h) 定义插件版本，Git Commit 标识源码。`dev.N` 和可选的 `rc.N` 为预发布版本；
安装以[最新正式版](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest)为准；较早正式版与预发布的功能变化统一查阅 [Release Notes](https://github.com/williamstosh/DLSS5-NR-Nexus/releases)。
[CI](../.github/workflows/ci.yml) 在分支和 PR 上检查源码版本与改动格式，完整软件发布预检在本地完成。版本 Tag 触发[发布工作流](../.github/workflows/release.yml)，核对同一完整源码树的分支检查后，按 Tag 干净构建，检查版本、开发诊断隔离、安装包及 DLL／ZIP SHA-256，再准备发布草稿。
Windows 主包含 NR-Nexus-Quick-Start.txt 快速上手，完整玩家手册位于 Wiki。许可文件在 licenses/，版本记录在 NR-Nexus/VERSION.txt。
未发布的本地包使用原打包命令加 `-LocalDevelopment`；若沿用已冻结构建，另传 `-LocalSourceCommit <构建源码完整提交号>`。PE 版本不变，ZIP 名及游戏内 VERSION.txt 明确区分本地开发包和已打 Tag 的发行包；RHI Core 清单仍使用真实基础版本。

### 玩家文档发布

[Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki) 是完整在线玩家手册。docs/USER_GUIDE.md 作为版本化发布来源，保留已审核的配图。准备发布时，先核对 Wiki 既有修改与源码文档，更新受影响的双语章节并发布相应版本，配图链接指向该版本的实际源码。相关功能正式发布后再更新预览／开发版标记。兼容性表和社区结果只在 Wiki 维护，不建立平行副本。完整 ZIP 只提供简短的 distribution/NR-Nexus-Quick-Start.txt，不再包含完整手册或其配图。历史 Tag 及已发布 ZIP 保持不变。

<a id="runtime-input-verification"></a>

### Runtime input verification / 运行库输入核验

2026-12-27 · RTX 5090 D · Windows Authenticode (`Get-AuthenticodeSignature`) and SHA-256. Input locks: [Streamline / DLSS-G](../host/xefg-streamline-lock.json), [DLSS SR](../host/temporal-lock.json), [independent NR](../host/dlssnr-runtime-lock.json). For an archive, compare the bytes of each extracted DLL rather than the ZIP hash or version label.

| DLL | Authenticode | Locked SHA-256 / 锁定 SHA-256 |
|---|---|---|
| `sl.interposer.dll` | Valid · NVIDIA Corporation | `B1D7395AEBD7B9722841D64DCF7433680020B6A8E421F851C16D5BA0C2182EDF` |
| `sl.common.dll` | Valid · NVIDIA Corporation | `38EEA3B4209AFC455636EA372B5933D65FCC13BECEC6C84D101DCFC4D8648F75` |
| `sl.dlss_g.dll` | Valid · NVIDIA Corporation | `3ED9538DF724993BEA8A050195A6A78B9C8C8A566D5B05ADE477AAB3C390E90F` |
| `sl.pcl.dll` | Valid · NVIDIA Corporation | `5698C38E722318681F215C9FE68E45B9BEDD51378ACC699D8EEE26E961E57770` |
| `sl.reflex.dll` | Valid · NVIDIA Corporation | `443577E869352436FF7EC8F4D9C90418D3E95368436CE219261E0F4F07A38122` |
| `nvngx_dlssg.dll` | Valid · NVIDIA Corporation | `8D59D49B36410DD6B62FEF2503A5871D347415BD85D943FA0848563A95DD50C7` |
| `nvngx_dlssnr.dll` | NotSigned | `CDFA6C1EC784867182164C7836F324F087B5C9F374D0C9FE46F54999FEABF3ED` |
| `nvngx_dlss.dll` | Valid · NVIDIA Corporation | `D00B5B0AB29C3CA101B70C3A5ECB3A01B7EF33766A3383A28A18623083E6123E` |

The seven signed DLLs matched their locks in ordinary and DEV staging and in the retained v2.2.0 Full archive built from `f0373026`. The separate 276,162,560-byte NR DLL was already unsigned in the project's pinned v1.6.0 source archive; its bytes matched the retained Full. The inspected ordinary build directory contained a different, validly NVIDIA-signed NR DLL, and DEV staging contained no NR DLL. The [packager](../tools/package.ps1) selects NR from the pinned archive, not from either staging directory.

The [historical RTX 40 multiplier feature](../THIRD_PARTY_NOTICES.md#ada-rtx-40-dlss-g--streamline-multiplier-unlock-profiles) concerns in-memory behavior on Ada. It did not run on the 5090 D in this check. Disk signatures and hashes identify file contents, not behavior after loading. Both local ordinary and DEV builds ran; no build tool denied execution in this check. The archive comparison covered v2.2.0, not a newly packaged cross-API build.

以上七个有签名的 DLL，在普通版、DEV 暂存和保留的 v2.2.0 Full（`f0373026`）中都与各自锁定值一致。独立 NR 的锁定来源是项目 v1.6.0 归档：其中 276,162,560 字节的文件已是 `NotSigned`，与该 Full 内的 NR 逐字节一致。普通构建目录另有同版本号、有效 NVIDIA 签名的 NR（266,424,944 字节，SHA-256 `2BC19BC09A7B89DD44F73E2AC0108FCC586E2154BDD0830F242F4F040E28789F`）；DEV 暂存无 NR。打包器从锁定归档取 NR，并非取暂存中的同名文件。

历史 RTX 40 倍率兼容功能涉及 Ada 上的运行时内存行为，本轮 5090 D 未触发。磁盘签名和哈希核对回答“文件是否相同”，与加载后的行为是两个问题。本轮本地普通版、DEV 均执行过构建，没有构建工具拒绝执行；上述已比对的实包是 v2.2.0，并非新的跨 API 候选包。
