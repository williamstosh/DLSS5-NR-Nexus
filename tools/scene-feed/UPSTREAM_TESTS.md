# Scene Feed offline tests · Scene Feed 离线测试

[English](#english) · [简体中文](#简体中文)

## English

Run from the repository root in PowerShell 7 with the [normal Windows toolchain](../../README.md). All inputs are local. The [upstream lock](../../third_party/mfg-unlocker/upstream.lock.json) records the source version and original and local hashes. The [upstream CMake project](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/tests/scene_feed/CMakeLists.txt) defines the CPU compile options.

```powershell
python -I -B tools/scene-feed/vendor.py
./tools/run-tests.ps1 -Suite scene-upstream -SoftwareOnly
./tools/run-tests.ps1 -Suite scene-engine -SoftwareOnly -DevControlMode Off
./tools/run-tests.ps1 -Suite scene-engine -SoftwareOnly -DevControlMode On
./tests/run-scene-feed-dx11-tests.ps1 -Suite scene-graph-dx11,scene-audit-dx11
./tests/cross_api/vulkan_wsi.ps1
```

After building the Add-on, use the generated Scene Feed shader headers for the WARP composition and HUD tests.

```powershell
./tools/run-tests.ps1 -Suite scene-layers-dx12,scene-composition-dx12 -ShaderIncludeDirectory build/dlss5.include -DevControlMode Off
./tools/run-tests.ps1 -Suite scene-layers-dx12,scene-composition-dx12 -ShaderIncludeDirectory build/dev-control/dlss5.include -DevControlMode On
```

The two composition and HUD suites remain WARP by default (including CI). For the exact same
pixel, ordering, reset and application-preservation assertions on an NVIDIA hardware adapter, opt in
with `-SceneHardware`. Select only these suites, not the full test matrix. The native receipt
is NATIVE_GPU offscreen evidence, not model execution or game display.

```powershell
$tree = Join-Path $PWD.Path 'build'
./tools/run-tests.ps1 -Suite scene-composition-dx12,scene-layers-dx12 -SceneHardware -DevControlMode Off -ShaderIncludeDirectory (Join-Path $tree 'dlss5.include') -BuildProject (Join-Path $tree 'dlss5.vcxproj') -UiPreview None
$tree = Join-Path $PWD.Path 'build/dev-control'
./tools/run-tests.ps1 -Suite scene-composition-dx12,scene-layers-dx12 -SceneHardware -DevControlMode On -ShaderIncludeDirectory (Join-Path $tree 'dlss5.include') -BuildProject (Join-Path $tree 'dlss5.vcxproj') -UiPreview None
```

`-BuildOnly` compiles without touching the GPU. The resulting executables also accept `--hardware`
when compiled with `-SceneHardware`; retain the execution log and exit code separately in that case.
A build-only receipt does not indicate GPU execution.

The WSI check uses a mock ICD on x86 and x64 for the legacy and dynamic rendering routes, including suspended and resumed rendering. It also runs the original Vulkan camera CPU policy and submit routes plus the Bridge's exact-depth, conflicting-view and reset regression on x64.

To compare an update, first check the release, file licenses and commit of a local [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker) source tree. Stage it in a new directory, for example

```powershell
python -I -B tools/scene-feed/vendor.py --source $sourceTree --stage tmp/scene-feed/vendor-review --tag v1.8.2 --commit 1f02ce2b23b32855deae0174b1b5995e3531b483
```

The script records the supplied identity and hashes the original and adapted files. It does not authenticate the source tree or replace the checked-in copy. Compare both inventories and review the include adjustments, licenses and resource contracts before updating the subset and rerunning these tests and the [Census replay](README.md).

| Check | Evidence and scope |
| --- | --- |
| Vendor | Verifies the complete pinned subset. No download or staging. |
| Upstream CPU | Runs the original census, constant-copy, D3D12 binding, engine fingerprint, game input, live policy, mip bias, scene graph and Vulkan observer tests, along with UE3, Unreal variables, FromSoftware, Unity camera and managed URP cases. The Vulkan observer fixture checks formats and when to copy attachments on the CPU and needs no Vulkan SDK or device. Checks original test bytes, imported headers, exit codes and per-test receipts. |
| Composition and HUD WARP | Checks the default picture fit, explicit three-band layer comparison, sparse fill, a stationary object, a conflicting camera and recovery after measured empty depth. PictureLayers stays off by default. Checks HUD layer ordering, DX11 color layout and the original application image. |
| Nexus engine | Checks identification and veto decisions. Local core CI compares the two builds and their business results. |
| DX11 camera CPU | Select `-Suite scene-camera-dx11` to check camera history, jitter phase and conflicting views without a device or embedded shaders. |
| DX11 WARP | Checks graph selection and motion decoding. Requires the D3D11 debug layer. The audit, TAA, FSR2 (DX11, DX12, Vulkan) and FSR3 DX11 tests compile current audit HLSL with `.local/shader-tools/fxc.exe` and embed it with the host's `build/Release/embed_file.exe`. Both builds must consume identical generated headers. |

Omit `-Suite` for all paired DX11 scene tests. With the current Release project and generated shaders available, run `./tests/run-scene-feed-dx11-tests.ps1 -IncludeConsumers` to also verify DX11 Bridge and DX12 NR/FG consumption under WARP and mock providers.

Each run uses a fresh output directory. Inspect `result.json`, `inputs.json`, compile logs and stdout there. Keep the source tree stable during paired runs. These checks cover synthetic inputs. Real games, native model execution and visual quality require separate evidence.

### Optional Vulkan checks

Both suites require Vulkan headers and run only when selected explicitly. The CPU fixture exits before loading Vulkan. It checks attachment selection after submission, depth direction, resource reuse and the pause while the SDK supplies depth and immediate reactivation when it stops.

```powershell
./tools/run-tests.ps1 -Suite scene-vulkan-cpu -SoftwareOnly
./tools/run-tests.ps1 -Suite scene-vulkan-estimator -TemporalCompanionPath ./build/Release/NR-Nexus/nexus-temporal.dll -ShaderIncludeDirectory ./build/dlss5.include
```

The estimator requires an NVIDIA GPU with Vulkan and D3D12 interop. Supply the companion and shaders from the same build. It reads the assets beside the DLL directly. `-SoftwareOnly` skips GPU execution.

* `scene-feed` checks that switching between native motion and AMD optical flow preserves depth 0.75 across all 32,768 pixels, including with discovery off.
* `mixed-native` checks both estimated motion with native depth and native motion with a fixed depth plane.

These GPU checks use synthetic fields. The classic render-pass draw and import exercise is separate. Run `-Suite vulkan-control-mask -VulkanCase present-guide-return-failure` with the same companion and shader parameters and the matching `-BuildProject`. For D24S8 it exercises both combined and depth-only framebuffer views. It checks the R16 depth readback against 0.25 and reads back the stencil marker from the original image. D16 and D32 use the same draw and depth readback. Window acquisition and presentation are simulated.

## 简体中文

在仓库根目录用 PowerShell 7 和[常规 Windows 工具链](../../README.md)执行下列命令。全部输入来自本地。[上游锁](../../third_party/mfg-unlocker/upstream.lock.json)记录来源版本、原始与本地哈希。CPU 编译选项来自[上游 CMake 项目](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/tests/scene_feed/CMakeLists.txt)。

```powershell
python -I -B tools/scene-feed/vendor.py
./tools/run-tests.ps1 -Suite scene-upstream -SoftwareOnly
./tools/run-tests.ps1 -Suite scene-engine -SoftwareOnly -DevControlMode Off
./tools/run-tests.ps1 -Suite scene-engine -SoftwareOnly -DevControlMode On
./tests/run-scene-feed-dx11-tests.ps1 -Suite scene-graph-dx11,scene-audit-dx11
./tests/cross_api/vulkan_wsi.ps1
```

WSI 检查在 x86 与 x64 上使用模拟 ICD，覆盖传统渲染、动态渲染及其挂起与恢复，并在 x64 上运行原厂 Vulkan 相机策略与提交路径测试，以及 Bridge 同一深度、视角冲突和重置回归。

更新前先核对本地 [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker) 源码的发布版本、文件许可与提交。可按上方英文部分的命令将筛选结果写入新目录，`$sourceTree` 指向已核实的源码根目录。脚本记录传入的版本和原始、适配后哈希，来源身份由维护者核实，现有副本不变。先对比两份清单，复核头文件路径修改、许可和资源契约，再更新仓库内副本，重跑本页测试和 [Census 回放](README.md)。

| 检查 | 证据与范围 |
| --- | --- |
| 上游锁 | 验证全部固定文件，不下载或暂存更新。 |
| 上游 CPU | 原样运行资源普查、常量复制、D3D12 绑定、引擎识别、游戏输入、运行策略、纹理 mip 偏移、场景图和 Vulkan 观察器测试，并覆盖 UE3、Unreal 变量、FromSoftware、Unity 相机与托管 URP。Vulkan 观察器夹具在 CPU 上验证格式和附件复制时机，无需 Vulkan SDK 或设备。检查测试原始字节、引入的头文件、退出码与各组回执。 |
| 运动合成与 HUD（WARP） | 构建后按[英文命令](#english)选用对应着色器头。核对默认图像拟合、显式开启的三层对照、稀疏补全、静止物体、相机冲突及实测空深度后恢复。PictureLayers 默认关闭。另检查 HUD 图层顺序、DX11 颜色布局和游戏原图。 |
| Nexus 引擎识别 | 验证识别与否决条件。本地核心 CI 比对普通与 DEV 构建凭据和业务结果。 |
| DX11 相机 CPU | 选用 `-Suite scene-camera-dx11` 验证相机历史、抖动相位与冲突视图，无需图形设备或着色器生成头。 |
| DX11 WARP | 验证场景图筛选与运动解码，需要 D3D11 调试层。运动审计、TAA、FSR2（DX11、DX12、Vulkan）及 FSR3 DX11 测试使用 `.local/shader-tools/fxc.exe` 编译当前审计 HLSL，并调用宿主的 `build/Release/embed_file.exe` 嵌入。两种构建必须使用内容一致的生成头。 |

省略 `-Suite` 可执行全部 DX11 场景配对测试。当前 Release 工程和着色器生成头就绪后，运行 `./tests/run-scene-feed-dx11-tests.ps1 -IncludeConsumers` 可追加 DX11 Bridge 与 DX12 NR/FG 的 WARP 及模拟提供方消费验证。

每次运行使用独立的新目录，可在其中查看 `result.json`、`inputs.json`、编译日志与标准输出。配对运行期间保持源码不变。上述测试使用合成输入，游戏实测、原生模型执行和视觉质量需分别验证。

### 按需运行 Vulkan 测试

两个套件都需要 Vulkan 头文件，仅在明确选用时运行。CPU 夹具在加载 Vulkan 前退出，验证提交后的附件选择、深度方向、资源复用和 SDK 供深度期间暂停观察、断供即恢复的行为。

```powershell
./tools/run-tests.ps1 -Suite scene-vulkan-cpu -SoftwareOnly
./tools/run-tests.ps1 -Suite scene-vulkan-estimator -TemporalCompanionPath ./build/Release/NR-Nexus/nexus-temporal.dll -ShaderIncludeDirectory ./build/dlss5.include
```

估算器需要支持 Vulkan 与 D3D12 互操作的 NVIDIA 显卡。请指定同一次构建的伴随 DLL 和着色器，夹具直接读取 DLL 同目录的资源。`-SoftwareOnly` 跳过 GPU 执行。

* `scene-feed` 验证原生运动与 AMD 光流切换后，全部 32,768 个像素的深度仍为 0.75，覆盖关闭发现的情况。
* `mixed-native` 分别验证估算运动搭配原生深度、原生运动搭配固定深度平面。

这两项 GPU 验证使用合成输入。经典 RenderPass 的绘制与导入另用 `-Suite vulkan-control-mask -VulkanCase present-guide-return-failure`，沿用同一组 DLL、着色器参数，并指定相应的 `-BuildProject`。D24S8 分别测试深度与模板联合视图、仅深度视图，检查 R16 深度读回为 0.25，并从原图读回模板标记。D16 和 D32 复用同一绘制与深度读回。窗口取图和送显由夹具模拟。
