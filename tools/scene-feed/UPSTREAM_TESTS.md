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
```

To compare an update, first check the release, file licenses and commit of a local [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker) source tree. Stage it in a new directory, for example

```powershell
python -I -B tools/scene-feed/vendor.py --source $sourceTree --stage tmp/scene-feed/vendor-review --tag v1.8.2 --commit 1f02ce2b23b32855deae0174b1b5995e3531b483
```

The script records the supplied identity and hashes the original and adapted files. It does not authenticate the source tree or replace the checked-in copy. Compare both inventories and review the include adjustments, licenses and resource contracts before updating the subset and rerunning these tests and the [Census replay](README.md).

| Check | Evidence and scope |
| --- | --- |
| Vendor | Verifies the complete pinned subset. No download or staging. |
| Upstream CPU | Runs the original census, constant-copy, D3D12 binding, engine fingerprint, game input, live policy, mip bias, scene graph and Vulkan observer tests once. The Vulkan observer fixture checks formats and when to copy attachments on the CPU and needs no Vulkan SDK or device. Checks original test bytes, imported headers, exit codes and per-test receipts. |
| Nexus engine | Checks identification and veto decisions. Local core CI compares the two builds and their business results. |
| DX11 camera CPU | Select `-Suite scene-camera-dx11` to check camera history, jitter phase and conflicting views without a device or embedded shaders. |
| DX11 WARP | Checks graph selection and motion decoding. Requires the D3D11 debug layer. The audit, TAA, FSR2 (DX11, DX12, Vulkan) and FSR3 DX11 tests compile current audit HLSL with `.local/shader-tools/fxc.exe` and embed it with the host's `build/Release/embed_file.exe`. Both builds must consume identical generated headers. |

Omit `-Suite` for all paired DX11 scene tests. With the current Release project and generated shaders available, run `./tests/run-scene-feed-dx11-tests.ps1 -IncludeConsumers` to also verify DX11 Bridge and DX12 NR/FG consumption under WARP and mock providers.

Each run uses a fresh output directory. Inspect `result.json`, `inputs.json`, compile logs and stdout there. Keep the source tree stable during paired runs. These checks cover synthetic inputs. Real games, native model execution and visual quality require separate evidence.

## 简体中文

在仓库根目录用 PowerShell 7 和[常规 Windows 工具链](../../README.md)执行下列命令。全部输入来自本地。[上游锁](../../third_party/mfg-unlocker/upstream.lock.json)记录来源版本、原始与本地哈希。CPU 编译选项来自[上游 CMake 项目](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/tests/scene_feed/CMakeLists.txt)。

```powershell
python -I -B tools/scene-feed/vendor.py
./tools/run-tests.ps1 -Suite scene-upstream -SoftwareOnly
./tools/run-tests.ps1 -Suite scene-engine -SoftwareOnly -DevControlMode Off
./tools/run-tests.ps1 -Suite scene-engine -SoftwareOnly -DevControlMode On
./tests/run-scene-feed-dx11-tests.ps1 -Suite scene-graph-dx11,scene-audit-dx11
```

更新前先核对本地 [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker) 源码的发布版本、文件许可与提交。可按上方英文部分的命令将筛选结果写入新目录，`$sourceTree` 指向已核实的源码根目录。脚本记录传入的版本和原始、适配后哈希，来源身份由维护者核实，现有副本不变。先对比两份清单，复核头文件路径修改、许可和资源契约，再更新仓库内副本，重跑本页测试和 [Census 回放](README.md)。

| 检查 | 证据与范围 |
| --- | --- |
| 上游锁 | 验证全部固定文件，不下载或暂存更新。 |
| 上游 CPU | 原样运行资源普查、常量复制、D3D12 绑定、引擎识别、游戏输入、运行策略、纹理 mip 偏移、场景图和 Vulkan 观察器九组测试各一次。Vulkan 观察器夹具在 CPU 上验证格式和附件复制时机，无需 Vulkan SDK 或设备。检查测试原始字节、引入的头文件、退出码与各组回执。 |
| Nexus 引擎识别 | 验证识别与否决条件。本地核心 CI 比对普通与 DEV 构建凭据和业务结果。 |
| DX11 相机 CPU | 选用 `-Suite scene-camera-dx11` 验证相机历史、抖动相位与冲突视图，无需图形设备或着色器生成头。 |
| DX11 WARP | 验证场景图筛选与运动解码，需要 D3D11 调试层。运动审计、TAA、FSR2（DX11、DX12、Vulkan）及 FSR3 DX11 测试使用 `.local/shader-tools/fxc.exe` 编译当前审计 HLSL，并调用宿主的 `build/Release/embed_file.exe` 嵌入。两种构建必须使用内容一致的生成头。 |

省略 `-Suite` 可执行全部 DX11 场景配对测试。当前 Release 工程和着色器生成头就绪后，运行 `./tests/run-scene-feed-dx11-tests.ps1 -IncludeConsumers` 可追加 DX11 Bridge 与 DX12 NR/FG 的 WARP 及模拟提供方消费验证。

每次运行使用独立的新目录，可在其中查看 `result.json`、`inputs.json`、编译日志与标准输出。配对运行期间保持源码不变。上述测试使用合成输入，游戏实测、原生模型执行和视觉质量需分别验证。
