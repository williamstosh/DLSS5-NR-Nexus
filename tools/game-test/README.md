# 本地实机测试入口

入口的旧实机、当前验证状态和用时口径见 [实机证据与选型](EVIDENCE.md)。

## 按游戏选择入口

公共 runner 先备份并核对实际已知的游戏配置（含游戏目录 INI），允许游戏及 ReShade 正常保存、替换配置和首次生成缺失配置，保留现有存档、插件及固定场景输入的原保护。退出本次游戏、worker 和采集进程后，先在独占文件句柄上备份并核对最新内容，再恢复原配置内容及时间；原先不存在的已登记配置恢复为不存在。启动／退出异常沿用所属进程恢复流程，未确认退出、检测到其他写入者、或末态备份失败时停止该项恢复并保留现场。每次运行的 restorable-settings/before.json、backup/ 与 after.json、after-backup/ 分别记录、保存初始和末态，包括已关闭写入句柄后的最新内容。原始及末态均保留，普通配置自动恢复不做后台全量 I/O 追踪；退出前已关闭的外部写入者无法仅据文件状态识别。protected-files.json 仍记录只读锁定的文件。云同步元数据单独观察，不强制回写。

采用 `-applaunch` 和本次随机标识启动时，须能读取 Steam 的 `console_log.txt`。临时部署前可调用 `steam_game.preflight_steam_launch(steam_exe, app_id)`。发送带标识的请求前，执行器也会检查当前客户端、同一 AppID 最新的启动动作。若已有 `ShowGameArgs` 或其他等待用户回应的提示，先处理旧请求再测试。预检只阻止重入，不用于认定游戏进程归属或解除文件保护。启动到期时若 Steam 仍在处理同一请求，worker 和 watchdog 单独计算准备时间，最多自动等待 300 秒。查看 `startup-pending.json` 的 `steam_preparation`。超限或已识别请求的归属不明时，父进程保持文件保护、继续复核并提示 `HUMAN_INTERVENTION_REQUIRED`，见 `steam-intervention-required.json`。若日志持续不可读且无法核实子进程，保护会持续到人工介入，请勿终止 runner。日志中的操作进度不能作为游戏进程归属凭据。直接创建子进程的入口沿用原时限。

- **赛博朋克 2077 Steam**：`./tools/game-test/run-steam-game.ps1 -Game cyberpunk2077 -Scene window -Preflight`。
  沿用 Steam 中已有的 `--launcher-skip`，不改启动项。保护现有 UserSettings.json、存档目录内文件和游戏程序目录下的 INI 及插件。
  去掉 `-Preflight` 后核验窗口及插件加载，不操作菜单或读档。需要继续观察启动时，配合 `-CaptureScript` 和 `-CaptureSeconds`。
  已实测预检、窗口及插件加载、启动采集、正常退出与文件恢复核验。若 REDEngine 报告队列新出现本次进程的崩溃目录，结果记为失败，`crashes` 仅记录目录名。
- **巫师3 Steam／DX12**：继续使用下文的 `tools/run-game-test.ps1` 或 `tools/run-fg-acceptance.ps1`。
- **生化危机 4 重制版 Steam／DX12** 使用[临时隔离部署](#re4-scene-feed)。可保留游戏 FSR2，对照统一 SR、NR 和 FG 的实际消费。
  支持精确存档、脚本桥进场、指定时段自动采集和受保护退出。
- **Portal 2、正当防卫 2、古墓丽影（2013）、孤岛危机（2007）、蝙蝠侠：阿卡姆之城 GOTY** 用 [Steam 临时部署](#steam-临时部署) 做原生、ReShade 或跨进程对照。**Xonotic** 走[隔离的 OpenGL 录像回放](#xonotic-录像回放)。[通用 API 测试](#通用-api-测试)可独立验证资源桥接和输入队列。
- **DOOM 3（Xbox PC 增强版，x64 OpenGL）** 使用 [run-doom3.ps1](run-doom3.ps1)。先运行 `./tools/game-test/run-doom3.ps1 -ContentDirectory '<盘符>:\XboxGames\DOOM 3\Content' -Native -Preflight`。检查注册包、安装清单、数据范围和现有配置。通过后去掉 `-Preflight`，依 AUMID 启动并观察 8 秒（`-CaptureSeconds` 可选 3–30 秒）。仅控制本轮绑定的游戏。新数据保留并列入 `exit.json`，复核后才能再测。
  纯官方对照将 `-Native` 换成 `-ReShadeOnly -ReShadeBridgeDirectory <官方目录>`。测试 Bridge 改用 `-CandidateDirectory build/dev-control/Release -ReShadeBridgeDirectory <官方目录> -FullscreenMode Borderless`，可加 `-CarrierReShadeIni <数值设置文件>` 和 `-Reflex`。每组单独预检。仅在普通 Content 目录部署，依据包身份和实际加载记录核对路径别名。
  可用 `-Width 3840 -Height 2160` 临时选择窗口尺寸。另加 `-SetWindowArgs` 时核对 `child-arguments.json`。参数抵达进程仍可能没有改变窗口。用 `window-timeline.jsonl`、`official-wgl.json`、`window-display.json` 和 `carrier-capture/capture.json` 分别核实主窗、像素格式、两端尺寸和上屏。可用 `-HdrRegionDll` 采集已核实、无遮挡的完整客户区。退出与恢复检查 `process-exit.json`、`profile/after.json` 及适用的 `deployment.json`。`-PreRollSeconds 35` 在采集前继续核验源和 Carrier 身份，避开启动过场。官方双端实机已在 4K 无边框主菜单的账户状态页取得 NR、RenoFX HDR10、SL VFG 2× 硬件刷新记录，退出码 0，配置和部署已恢复。战斗画面待验。
- **RDR2 / Skyrim Special Edition（Steam 窗口）**：分别用 `./tools/game-test/run-steam-game.ps1 -Game rdr2 -Scene window -Preflight` 或 `-Game skyrim-se`，预检通过后移除 `-Preflight`。须已按测试计划部署候选；RDR2 经 Steam 启动并验证启动标记，Skyrim SE 从正在运行的 Steam 环境直接启动并绑定 `SkyrimSE.exe`。只验证游戏窗口和候选模块，不代表已进档或已验证 NR。沿用受保护流程，备份核对已存在的游戏配置与存档；不变更普通缓存目录。RDR2 允许正常写入 `system.xml`、`ProfileSettings`，确认游戏及已登记的 PlayRDR2.exe 同步进程退出后恢复；已有 `SRDR*` 剧情存档仍锁定保护。`cfg.dat`、`cloudsave*.dat`、`Player` 允许 Rockstar 更新；启动前的副本及退出时的哈希核对在该次运行的 `mutable-files/`，不自动回写旧版本。
- **Stray Steam／DX11**：使用 [run-steam-game.ps1](run-steam-game.ps1)。它将原先成功的
  Steam 直发启动参数和死城视觉导航迁入同一套保护／采集流程。`window` 验证本次实际启动、
  前台窗口和模块绑定，不操作菜单。`dead-city` 进入死城一档，`inside-wall-slot-2` 进入墙内二档。
  两个场景都确认主界面、存档卡、继续和实际游戏画面后放行采集。任何一次只操作确认属于本轮的游戏。
- **女鬼桥 Steam／DX11、DX12** 可用 `./tools/game-test/run-steam-game.ps1 -Game bridge-curse-dx12 -Scene window`，DX11 选 `-Game bridge-curse-dx11`。
  要求 Steam 已运行。runner 从同一已核对的 Steam 安装直接创建游戏进程，固定传入 `-dx11` 或 `-dx12`，按子进程身份保护启动、窗口和退出。
  `-Preflight` 可先检查安装和候选；`-Scene continue -ReferenceDirectory <本地 D 盘参考图目录>`
  用同一 3840×2160 场景的 `content-screen.png`、`main-menu.png`、`checkpoint.png` 确认警告页、继续和进档。
  普通进档和 FSR 2.0 菜单都支持 1920×1080 客户区。识别使用同一套 4K 参考图，设定、画面页签、FSR 和继续的悬停与点击位置按客户区换算，保留原尺寸截图。检查点按门框、走廊壁灯和地砖匹配，避开左柱、近处反光和右下角图标。连续两帧相关度均须达到 0.90，且画面亮度、前台归属检查通过。
  光标移到“继续”后，须在原启动时限内持续两秒确认主菜单才能点击，画面变化会重新确认。异尺寸显示可能只选中菜单项。点击后三秒仍连续确认主菜单且首行红色选中条始终可见时，才补一次 Enter。
  参考图与当前游戏语言和 HDR／SDR 模式对应。对话框初次出现时若尚无可读文字，记录 `dialog-text-pending`，下一轮重查前台、进程与文字。runner 仅在核对本次进程、可见对话框与已知存档保护警告的完整匹配条件后确认，
  跨进程子控件文字读取有超时上限。无法识别时保留现场并停止输入，配置和存档保护持续至退出恢复。
  可在 `-Scene continue` 追加 `-BridgeCurseFsr2`，同目录另需 `settings-menu.png`、`graphics-menu.png`、`fsr-on.png` 和 `resume-menu.png`。
  四张图分别对应游戏设定页、画面设定页、选中且开启 AMD FSR 2.0 的行、退出后高亮设定的主菜单。
  脚本只在识别到关闭且焦点在首行时点击 FSR 行，复核该行已选中且仍关闭后才按一次 D。已开启时跳过调整，保留当前质量档，不改写 Engine.ini。
  进档后 `scene.json` 的 `fsr2` 记录菜单初态、终态和是否按键调整。`api` 取自本局 ReShade.log 已呈现帧的 NR-VERDICT，跨进程测试取游戏端 NR-BRIDGE。缺失或与请求不符时停止采集。
  超分实际调用、替换与交付需另查采集回执。进档和菜单截图仅作对应场景与选项的证据。
  `python -B tools/game-test/test_bridge_curse_scene.py` 离线检查匹配和拒绝分支。DX11、DX12 均已验证 1080p → 4K 进档与恢复。DX12 另已验证原生 1080p 和未知弹窗停止，并在 1080p 客户区完成 FSR 2.0 从关闭到开启、已知存档保护警告确认、返回菜单和进档，检查点相关度为 0.9813。
  进档后可传 `-CaptureScript` 和 `-CaptureSeconds` 启动采集。
- **最终幻想 XV Steam**：`./tools/game-test/run-steam-game.ps1 -Game ffxv -Scene hammerhead-05 -Preflight`。
  复用已实机用过的游戏直启和手柄进 05 存档流程。需要通过本地存档、配置、参考图和手柄工具预检。`window` 仅检查窗口入口；迁入版尚待正式实机验证。
- **仙剑奇侠传 7 Steam／DX12**：`./tools/game-test/run-steam-game.ps1 -Game pal7 -Scene continue-103 -Preflight`。
  `window` 核验实际主窗口；`continue-103` 用 4K 菜单模板确认「继续」，核对 103 号存档加载到 Level_001，然后可采集。
  `continue-103` 已完成中文安装路径下的 4K 实机采集、正常退出及受保护恢复。见 [PAL7 运行方法及旧 110 对照](PAL7.md)。
- **森林之子 Steam／DX11**：`./tools/game-test/run-steam-game.ps1 -Game forest -Scene day-00 -Preflight`。
  窗口或 4K 简中 Day 00 现场均可选；保护原档，逐阶段点击后，用现场图与新增 Unity 日志一起确认进场。见 [森林之子入口](FOREST.md)。固定 Steam 确权组合首次实机待验。
- **四海兄弟：最终版 Steam／DX11**：`./tools/game-test/run-steam-game.ps1 -Game mafia-de -Scene window -Preflight`。
  复用已证直启、主窗口和公共采集，保护实际存档及配置；要求 Steam 已运行。`window` 不发任何菜单输入。可附加现有采集脚本；迁入组合首次完整实机待验。
- **博德之门 3 Steam／Vulkan**：`./tools/game-test/run-steam-game.ps1 -Game bg3-vulkan -Scene continue-save -Preflight`。
  `window` 核验实际 Vulkan 窗口，`continue-save` 使用两次相同「继续」识别及指定存档进入 Running 的日志确认。已实测载档、自动采集与恢复，详见 [BG3 入口与实机状态](BG3.md)。使用 `-ExternalAddonPath` 时可显式传入 `-Bg3ExternalFgBackend amd-fsr` 测试原生 Vulkan FFX，默认仍为 Streamline；实际生效／送显另核回执，原 INI 由同一保护事务恢复。
  `continue-save` 在原超时内先被动观察同一 Vulkan 窗口连续 6 秒未挂起，再激活并读屏，避开启动时的交换链重建。此步骤不依赖插件日志。
- **如龙 8 Xbox／4K**：见 [如龙 8 手动 02 存档入口](LAD8.md)。已有受保护进程可复用分阶段载档校验；按实际菜单与存档选中项移动，历史画面回放通过，新导航待实机验证。独立 Xbox 启动入口仍待确权验证。
- **怪物猎人：崛起 Steam／DX12**：`./tools/game-test/run-steam-game.ps1 -Game mhr -Scene window -Preflight`。
  `title-probe` 可自动识别真实标题并读回一次虚拟手柄 A；这是输入验证，暂未验按键实际推进到菜单或进档。没有安装 Nexus 时，窗口预检可核当前已安装的游戏 RenoDX add-on，不会安装或替换任何东西。
- **Luto Steam／DX12**：`./tools/game-test/run-steam-game.ps1 -Game luto -Scene main-title -Preflight`。
  [Luto 标题采集入口](LUTO.md)已实机核验 Steam 双注册、启动归属、采集前后主菜单、正常退出及恢复。未接入自动进档。
- 新场景优先扩展现有入口、参数或独立采集脚本。游戏导航优先采用已经验证的虚拟手柄，
  保留证明更可靠的专用入口（例如巫师3脚本桥）。Nexus 业务设置走 DEV 命令；
  菜单导航输入和 Nexus 配置操作是两件事。

### 跨进程送显

**已部署的 x64 前端**可用 `-Carrier` 在授权测试目录中核对两端。入口覆盖 Stray DX11、女鬼桥 DX11／DX12 和已注册 x64 ReShade Vulkan Layer 的博德之门 3。可先执行以下预检。

```powershell
./tools/game-test/run-steam-game.ps1 -Game stray -Scene window -Carrier -CandidateDirectory ./build/Release -Preflight
```

- 游戏 EXE 旁放 `renodx-dlss5-bridge.addon64` 和对应 ReShade 宿主。子目录 `NR-Nexus-Carrier/` 放 `nexus-carrier.exe`、`dxgi.dll`、`renodx-dlss5.addon64` 和常规 `NR-Nexus/` 依赖。保持两端 ReShade 基目录各自独立，不重定向。传入候选目录时从其 `bridge/` 核对前端和 Carrier，再从候选根核对处理插件与已登记的配套 DLL。入口不安装或撤销二进制，不改 Vulkan 注册，不与 `-ExternalAddonPath`、`-NativeGameControl` 或 `-NativeCaptureEncoding` 合用。

#### Steam 临时部署

[bridge_deploy.ps1](bridge_deploy.ps1) 在项目 `tmp/` 下建立独占的 D 盘测试目录。预检核对候选、位数、现有安装和进程，不写入游戏目录。需要复验已冻结候选时，使用 `-CandidateDirectory <项目 tmp/ 下的候选目录>`，仍核对同版 Bridge 组件回执、宿主原件、候选哈希及游戏保护；随包 CI 宿主回执允许同一锁文件的 LF/CRLF 字节哈希。实跑去掉 `-Preflight` 并另选全新 `-BridgeRoot`，使用已运行的 Steam 及其已核对的安装，直接创建并持有目标子进程，不改 Steam 启动项。

```powershell
./tools/game-test/bridge_deploy.ps1 -Game portal2 -BridgeRoot tmp/cross-api/portal2-check -DevControl -Windowed -UpgradeD3D9 -Preflight
```

| `-Game` | 入口与预期 API | 场景和可选窗口参数 |
| --- | --- | --- |
| `portal2`、`portal2-vulkan` | x86 `portal2.exe`，DX9 或游戏自带的 `-vulkan` 转换路径 | `-Scene window` 传 `-game portal2 -steam -novid`。`-Scene laser-intro` 追加单人地图 `+map sp_a2_laser_intro`。加 `-Windowed` 请求 1280×720 |
| `just-cause-2` | x86 `JustCause2.exe`，DX10 | `-Scene window` 可加 `-Windowed` 请求 `/windowed`。完整基准用 `-Scene benchmark -CompleteBenchmark` |
| `tomb-raider-2013` | x86 `TombRaider.exe`，DX11 | `-Scene window` 传 `-nolauncher`。Steam 9573671 的基准仅用 `-Scene benchmark -CompleteBenchmark`，不加 `-Windowed` |
| `crysis-dx9`、`crysis-dx10` | x86 `Bin32/Crysis.exe`，分别传 `-dx9`、`-dx10` | `-Scene window` 或 `-Scene gpu-benchmark`。后者追加 `-DEVMODE +map island +exec benchmark_gpu`，使用随游戏提供的配置和录像。均可加 `-Windowed` 请求 1280×720 |
| `crysis64-dx9`、`crysis64-dx10` | 原装 x86 启动程序 `Bin64/Crysis.exe` 创建 x64 `Crysis64.exe` | 场景和窗口参数同 x86。DX10 的 `window` 未加 `-Windowed` 时用游戏默认渲染参数。仅接受已核验的 x64 子进程 |
| `batman-dx9`、`batman-dx11` | 阿卡姆之城 GOTY，x86 `Binaries/Win32/BatmanAC.exe`，分别使用 `d3d9.dll`、`dxgi.dll` | `-Scene window` 或 `-Scene benchmark`，可加 `-Windowed`。仅基准场景可请求 `-CompleteBenchmark` |

- `window` 为默认场景，不发送菜单操作。快速场景只记录启动请求和目标渲染窗口，进菜单、跑到目标场景、实际分辨率须另行取证。实际游戏进程与 API 必须符合表中目标。
- 正当防卫 2 从菜单选择 The Dark Tower，连续核验计时 HUD 后才开始采集。完成时核对结算页两列字段、游戏内计时和分辨率，成绩写入 `jc2-result.json`。`width/height` 为游戏报告的分辨率，`client_width/client_height` 是客户区，`game_fullscreen` 为游戏报告的开关。`launch_resolution_matched` 为是否命中启动申请，无申请时为空。`resolution_matches_client=false` 时分列两种尺寸，另以真实交换链核对渲染输入。4K 桌面可显示被拉伸的 1024×768 窗口。仅在同帧确认退出提示和前台归属后发送一次 ESC，后续菜单另行验证。
- 对照 JC2 的 251893 版启动参数时，使用 `-Jc2SizeSyntax common` 为 `/width` 和 `/height`，或 `mixed` 为 `/WidthW` 和 `/HeightW`，全屏时后缀为 `FS`。省略选项沿用小写后缀。需有明确的窗口模式和 `-Width`、`-Height`。对照 `startup-pending.json`、源端 `ReShade.log` 的初建与 ResizeBuffers、`jc2-result.json` 的实际报告。参数由游戏解释。
- 古墓丽影的单次 `-benchmark` 最长等 180 秒，原生对照加 `-Native`。工作目录必须是 EXE 所在目录，游戏按相对路径读取 `bigfile.000.tiger`。只接收本轮新增的一份 `benchmarkresults*.txt`，备份核对后恢复。Steam 9573671 禁用循环和 `-benchmarkini`，桥接窗口对照用 `-SourceWindowed -SourceSyncInterval 0`。
- Crysis 的 `-Scene gpu-benchmark -CompleteBenchmark` 核对随游戏提供的四轮自动退出配置，最长等 360 秒。只收集原版 `benchmark_gpu.log` 本轮新增或重写的结果，游戏退出后恢复该日志。`crysis-logs/` 记录游戏根目录日志与轮转文件的保护。仅排查浮点异常时加 `-CrysisFloatExceptionsOff`，向本轮 32／64 位游戏传 `+sys_float_exceptions 0`。`crysis-launcher.json` 的 `float_exceptions_off_in_child_argv` 只确认 x64 子进程收到参数。
- `-CrysisCompatibility WIN8RTM`（兼容 `-CrysisWin8Compatibility`）或 `-CrysisCompatibility VISTASP2` 仅用于原版 Crysis 的新启动对照，默认关闭。向本轮原版启动器或游戏的环境副本添加所选 `__COMPAT_LAYER`，已有非空值时拒绝。包括 Carrier 在内的子进程可能继承该值。`target.json` 中的 `crysis_compatibility` 只记录请求。核对实际渲染进程、模块及退出状态。不写系统兼容性设置。
- 古墓丽影和孤岛危机的完整基准由原始进程句柄确认游戏自行退出。超时按保护流程收尾并记失败。核对 `benchmark/source.json` 的哈希、偏移和 `benchmark/result.json` 的逐轮最低、平均、最高 FPS。游戏成绩与实际显示帧率、补帧倍率分别取证。非零退出、报告缺失、过期、计数不符或解析失败均不通过。
- `-UpgradeD3D9` 仅用于 DX9。`-CarrierIni` 从项目内模板导入 `[RenoDX.DLSS5]` 数字设置，`-Settings @{...}` 可覆盖。`-DevControl` 选 DEV 候选并打开 Carrier 统计。采集成对传入 `-CaptureScript` 和 `-CaptureSeconds`，见[采集和分析](#采集和分析)。不接受临时追加的游戏参数。
- 新建临时 `-DevControl` 会话时，可给 `bridge_deploy.ps1` 传 `-CaptureScript ./tools/game-test/carrier_capture.py -CaptureSeconds 95 -HotSettings '1:NRUnifiedDLSSSR=1','8:NRUnifiedDLSSSR=0'`。`CaptureSeconds` 为保护时限，最少 30 秒（采集器入口至少剩余 25 秒，另留 5 秒启动时间）。热切按 10 秒实测窗内的秒数安排。预检和实跑分目录，分别核验 `bridge-hot-settings.json` 与采集回执的 SHA-256。以配置回读、实际处理日志和各可见输出的帧记录分别核实热切，不能把含重建的窗口当作稳态性能。
- 若要定位刷新时间来源，在本次测试进程临时设置 `NR_NEXUS_DIAGNOSE_SCAN=1`。`carrier_capture.py` 会启用 PresentMon 的 `--diagnose-scan`，跟踪时通过 `vfg_capture.py` 附加扫描事件筛选，在 `presentmon.log` 中按交换链和帧核对扫描、校正与硬件时间。不要把启用详细记录的对照混入基准，也不要用排序或插值填补倒序回执。
- 默认从 `.local/reshade-package/` 选宿主。测试官方完整 Add-on 版时，先用 [official.ps1](../reshade-package/official.ps1) 的 `-SetupPath <本地安装器> -Directory tmp/official-input` 核验并提取两种位数的 DLL 和清单，全程不运行安装器。将 `-ReShadeBridgeDirectory tmp/official-input` 传给启动脚本。此选择覆盖两端，不能与单独的 `-ReShadePackageDirectory`、`-ReShade32PackageDirectory` 混用。DX10 的早期兼容组件只在本次已核对的代理链中生效。检查 `bridge-inputs.json` 中的宿主及候选哈希、`nrRuntime.matchesRelease`，区分本地测试依赖与发行锁。
- 历史自编译对照可用 `-BridgeSupport` 校验定制宿主的 `compatibility` 和 `bridgeHdr`，传 `-ReShadePackageDirectory` 指定 x64 的 `stage`，`-ReShade32PackageDirectory` 指定 x86 的 `stage32`。官方预编译、未修改源码自编译和旧定制宿主分别记录。
- 阿卡姆之城按同一 EXE 做两种 API 对照。部署和恢复前均排除 `BatmanAC.exe`、`BmLauncher.exe` 和 `BatmanAC.com` 存活，任一路径的已有代理都会阻止临时部署。DX9 可单独对照 `-UpgradeD3D9`。完整的跨进程 DDA 基准从第 62 秒起核对正在运行的 HUD 和三项有效数值，再采集同一段场景。初始化和切景期间的源帧停顿另记。结束页的游戏完成、内建成绩 OCR、独立实显采集及正常退出分别登记。已确认完成提示但成绩无法读取时，同一结果页最多再读一次，`batman-result.json` 保留完成原图、成绩状态及采集状态，未知数值留空；仍按该页明确的 ESC 指示尝试正常退出，整轮成绩验收仍记未通过。对缺漏的数字列，使用同一原图的独立三行读取及同帧唯一字形匹配，保留已验证数值。退出前保留同帧标题识别和退出问题原图。只在核实同一游戏及输出窗口、退出问句和选中的 Yes 后确认退出。已确认退出弹窗后，若选择画面仅因 OCR 漏读 sure 而无法完整确认，最多重新观察一次，不额外发送按键；新画面仍须通过原完整确认。若选用 V2 宿主，两端显式指定 `-BridgeSupport -ReShadePackageDirectory .local/reshade-bridge-v2/stage -ReShade32PackageDirectory .local/reshade-bridge-v2/stage32`，在 `bridge-inputs.json` 中核对 `bridgeHdr.rule` 为 `bridge-hdr-metadata/2`。
- Carrier 的 `NRSceneFeed` 默认开启。DX9Ex、DX10/10.1、DX11、OpenGL、DX12 和 Vulkan 都按消费者需求采集游戏导引。关闭后停止源端发现、相机采样和重建，保留颜色传输、独立 SDK 输入和按需估算。恢复时只使用新请求的导引，之前已排队的颜色仍可送显。旧的 `SourceDepthDX9/DX10/DX11/GL` 只保留精度偏好，旧值 0、1 与未指定都按自动处理，2 请求 FP32。
- DX11 源可在新建的 `-DevControl` 桥接会话加 `-DevDepthDX11`。游戏端 `ReShade.log` 的 `NR-BRIDGE depth11` 按窗口和代次统计绘制、写深度、同尺寸候选、候选冲突、后续清除、采样数及深度比较方向线索。`discard_observed` 计入受跟踪资源的丢弃次数，`context_swap_observed` 是上下文状态交换次数，`preclear_failed` 记录尝试但未能保存的快照。`depth11_preclear` 另列完整视口中清除前的写入、重复清除、多候选及清除后重写。`depth11_interval` 记录清除前的样例视图代号、同向比较和异常比较次数、首个不同的深度区间及其他区间写入次数。`whole_interval` 只判这段写入，不包含后续重写、退役和传输结果。基础观察只使用 CPU 事件。即使 `unique` 与 `posted` 一致，也要另证深度方向、内容和 GPU 完成。改用 `-DevDepthDX11Gpu` 额外尝试低频异步整面复制，限单采样 R24G8、32 MiB 以内的一张 staging，每两秒最多一次，勿与性能基线混用。只在 `depth11_gpu` 的 `evidence=gpu_readback` 和 `reason=sampled` 均成立时读取 16×9 样点范围与变化量，区分 `before_clear` 与 `at_present`。`observed_qpc` 是 CPU 确认时刻。定向回归用 [depth_observer.ps1](../../tests/cross_api/depth_observer.ps1)。
- DX10、10.1 默认优先 FP16，允许后备 FP32。用 `-SourceDepthDX10 2` 请求 FP32。仅 CONTEXT 同设备路径提供 Present 时仍有效的深度，多采样限 FL10.1+ 的 D24、2/4/8×、质量 0。可在新的 `-DevControl` 桥接会话中加 `-DevDepthDX10`。`NR-BRIDGE depth10` 和 `depth10_segments` 每秒报告原始纹理和 DSV 格式、采样数、写入区间、颜色提交序号与中继延后。诊断只记录请求区间的事件，不触发额外采集或 GPU 回读。`depth10_threads` 的 `armed_frames` 统计上一轮已请求深度的帧，`wrong_*` 表示与请求线程不同，`mixed_*` 表示单帧同类事件跨线程，`split_frames` 表示第一次清除和写入来自不同线程。`handoff_frames` 是尝试交接的帧数，`unclosed_frames`、`mixed_handoff_frames`、`overlap_frames` 分别记录最后一次写入缺返回证据、混合线程和领取前的状态交叠。线程不同的计数本身不判失败。结合示例的 `demand_tid`、`present_tid`、`clear_tid` 与 `draw_tid` 排查线程交接。`requested` 仅计清除时申请保留深度的帧，`retained` 和 `borrowed` 分别记录保留和借用。验证 SR 时另查接收端同段的 `depth=bridge_native`。验证 NR 或补帧时分别核对各自的实际深度来源。运行 [depth_observer_dx10.ps1](../../tests/cross_api/depth_observer_dx10.ps1) 检验两种构建的资源准入、普通版排除诊断、DEV 事件与中继关联。运行 [depth_sm4.ps1](../../tests/cross_api/depth_sm4.ps1) 对照 D3D10/10.1 上下文与 D3D12 的像素、格式和状态恢复，`-CpuOnly` 只核对构建与参数。
  - 同一条 `depth10_threads` 里，`camera_armed`、`camera_bound`、`camera_readable` 分别统计相机请求已生效、目标深度绘制绑定已登记 VS 常量、存在可跟踪 CPU 上传区间的帧数。`camera_copied` 和 `camera_bytes` 是常量被覆盖前留存区间的帧数与总字节数。`camera_selected` 是选出相机的帧数，其中 `camera_saved` 使用了留存区间。`camera_borrowed` 是与深度一起借给源端提交方的相机帧数。仅在 `example_camera=1` 时读取该示例的 `example_vs_slot` 和 `example_float_offset`，偏移按绑定与上传交集起点后的浮点数计。实际重建运动仍查接收端 `reconstructed/discovered`。
- 非 Vulkan 入口可另选 `-Native` 或 `-ReShadeOnly` 对照。前者不部署任何游戏文件，后者只加载对应 ReShade 宿主。两组均保留进程和存档保护，检查没有桥或其他插件。查看 `control-startup.json`、`control-modules.json` 和 `steam-direct-exit.json`。系统图形模块出现只作为启动证据。
- 仅在无冲突文件时临时独占创建匹配位数的代理与指向 D 盘的 `ReShade.ini`，默认放在游戏 EXE 旁。Portal 2 同时检查根目录和 `bin`，默认将 `d3d9.dll` 放在 `bin`，用 `-PortalExeProxy` 对照 EXE 根目录加载。`ReShade.ini` 始终放在 EXE 旁。对应位数的前端、x64 处理目录和日志留在 `-BridgeRoot`。
- Portal 2 的 Vulkan 入口仅给游戏子进程添加 `VK_ADD_IMPLICIT_LAYER_PATH`，把 DXVK 日志和状态缓存指向本轮 `-BridgeRoot`。官方宿主配合 `VK_ADD_LAYER_PATH` 和 `VK_LOADER_LAYERS_ENABLE` 加载同位数的独立 Nexus WSI 层，强制无边框时还通过 `[ADDON] LoadFromDllMain` 处理 DXVK 早期显示模式请求。核对本轮实际模块以及游戏自带的 shaderapivk.dll 和 dxvk_d3d9.dll。无需修改层注册或全局环境。
- 验证普通版 RHI 实装输出时，可向同一 PowerShell 生命周期内的 `bridge_deploy.ps1` 传入 `-RhiServicePlan <本轮 plan.json>`。仅适用于已由安装服务写入独立临时目录的 Source DX9 或内置 Vulkan 场景，须为官方完整双宿主，传 `-Fullscreen -Width 3840 -Height 2160 -FullscreenMode Borderless`，DX9 同时传 `-UpgradeD3D9`。以 `-BridgeRoot` 指定该会话的 `game` 子目录，核对 `nr-nexus-rhi-source/1` 的会话、清单、实际渲染文件和启动参数。独占 `session.lock`，读取原配置，拒绝额外文件和替换设置。服务不得直接操作玩家安装，实际游戏仍走受保护的临时重定向与恢复。预检和实跑各使用独立会话。离线核验见 [installed_source.ps1](../../tests/cross_api/installed_source.ps1)。
- Portal 2 DX9 深度验收可为新启动选择 `-PortalNoMSAA -UpgradeD3D9 -SourceDepthDX9 1`（需要时使用 `2` 强制 FP32），通过现有 `-Width/-Height` 请求源分辨率、`-FullscreenMode Borderless` 请求输出全屏。抗锯齿设置仅随本次游戏启动，原视频配置仍走备份与恢复；以实际 D3D9Ex 单采样、源/输出尺寸、Carrier 的真实 Present SR 深度消费与恢复记录为准。不传这些参数时保留原启动请求。
- Portal 2 的 `-Scene laser-intro` 要求活动账号已有配置和云存档目录。锁定已有存档，保护自动存档轮换位置，启动时请求关闭存档、自动存档和存档截图。核对云端、本体和 DLC 配置及备份，不改原按键绑定。使用[受保护的画面采集](#采集和分析)时，采集完成且 `after-capture` 核验通过才允许按一次 ESC。启动脚本或 ESC 绑定无法核实时跳过菜单输入。简中暂停菜单在悬停检测未命中时，可对同一帧的菜单区域复读。必须核对完整菜单与高亮位置后才执行下一步。
- 简中退出流程在 `capture-review/` 依次留存 `portal-pause`、`portal-pause-hover`、`portal-return`、`portal-main`、`portal-main-hover`、`portal-exit` 的 PNG 与 JSON。离场前核对本轮禁用存档的地图命令、地图哈希、备份和丢失进度提示。主菜单核对标题、六行和页脚，悬停后复核各行字形、唯一高亮和“退出”行位置。最后单独识别“PORTAL 2”和“是否确定要离开？”。两次确认都要在同帧读到顺序正确的“退出”“取消”按钮。核验失败停止菜单输入，按原有关闭和有界恢复流程收尾。
- `-TestAffinityMask` 只供《正当防卫 2》和《孤岛危机》新启动对照。使用单处理器组内、当前进程可用的非零 32 位掩码，支持十进制和 `0x` 前缀。临时设置隔离 worker 的亲和性供子进程继承，创建后恢复 worker。核对 `launch-affinity.json` 的 `requested`、`game.mask`、`window.mask`、`worker_restored`。Carrier 也可能继承，不能将差异单独归因于游戏。
- 《正当防卫 2》延迟退出对照需同时传 `-HdrRegionDll`、`-CaptureScript` 和 `-CaptureSeconds`。基线保持默认约 15 秒。另一轮只加 `-Jc2LongExit`，采集成功、退出框选中 Yes 且手柄确认回读通过后，从该次确认起最多等 150 秒，不重复发输入。正常和加长等待均在确认后复核手柄中立，保持连接至进程退出或等待结束。核对 `jc2-exit-wait.json` 的源进程身份和单调时钟、`monitor.jsonl` 的无响应记录及真实退出码。未获得确认时沿用默认等待。超时强制结束仍判失败，锁定和恢复要求不变。
- 锁定存档，备份并恢复已登记的设置，Steam 云元数据只核对。部署回执 `bridge-deployment.json` 记录原始 EXE 哈希、LAA 标志与恢复状态，不修改 EXE。若恢复中断，确认两端退出后用相同 `-Game` 和原 `-BridgeRoot` 执行 `bridge_deploy.ps1 -Recover`，保留身份或哈希不符的现场。

#### Steam 运行回执

- `carrier-process.json` 记录实际父子进程、源 Present 的 API、资源代际、已加载模块路径和文件哈希。采集器仍以 `capture-ready.json` 的 `pid`、`identity` 核对源游戏前台并写完成凭据，另读 `carrier.pid`、`carrier.created`、`carrier.path` 定位处理进程。采集期间原进程退出或被替换会结束本轮。模块绑定只验接入，模型执行、物理交换链和上屏结果须由采集器另证。
- 绑定失败时在游戏退出前写 `carrier-bind-failure.json`，记录进程与窗口是否匹配、图形模块实际路径、目标映射状态和两端日志是否存在。直接启动的游戏退出时另存 `steam-direct-exit.json`，核对本次持有的进程句柄终态。异常结束仍记失败。
- 正常退出检查原始子进程句柄并保存 `carrier-exit.json`。异常恢复也要等两端进程清单均为空，再恢复并核对两端现有 INI、ReShade 配置和默认预设。处理端日志单列于 `final-logs/NR-Nexus-Carrier/`。DEV 开启统计后只归档本次追加的 `NR-Nexus-Bridge.jsonl`。用该目录内的 `files.json` 检查偏移、截断和前缀校验，再按源 PID、处理 PID、代际和会话 QPC 关联。
- 离线回归从 `tools/game-test/` 运行 `python -B -m unittest test_carrier_guard test_bridge_deploy test_steam_affinity test_bridge_control_capture test_hdr_region`。Xonotic 单独运行 `python -B -m unittest test_xonotic`。

| 已跑场景 | 已有证据 | 验收边界 |
| --- | --- | --- |
| 古墓丽影（2013）DX11 | 原生与桥接基准均取得成绩并正常退出。4K 下关闭 SR，保留 Scene Feed。旧版省略 `-SourceDepthDX11` 和显式指定 `1` 的两次验证中，NR 和 XeSS-FG 均使用游戏深度与光流。已核对 Carrier 输出中央区域、硬件刷新及恢复 | 复验可见画面用 `-HdrRegionDll`。默认客户区截图只读取源窗口，可能出现白块。单帧仅核对采集区域 |
| Portal 2 DX9、内置 Vulkan | 激光关两路均录得 3840×2160 客户区、NR 接收、生成帧提交和硬件刷新，返回主菜单、退出码 0、恢复通过 | 已验简中菜单。其他语言、地图及显示模式另验 |
| 正当防卫 2 DX10 | 已有跨进程采集和原生对照，原生亲和性 `0xFE` 在启动及建窗时均读回 254。基准已采到动作场景 | 已核验 The Dark Tower 完整成绩。正常退出尚未验收 |
| 阿卡姆之城 GOTY | DX9 基准取得游戏成绩、NR 接收和硬件刷新回执，受保护终止后恢复。DX11 也已在动态场景取得完整成绩与硬件刷新 | 两种 API 均需另验正常退出。自动识别缺项时不跨帧补数 |
| 孤岛危机（2007） | 原版 x64 DX9、DX10 在 WIN8RTM 下建窗并识别图形模块，延长 DX10 窗口观察后退出码 0xC000000D | 两条 4K 原版基准均未进关。x86 DX9 也在启动时异常退出 |

#### Xonotic 录像回放

[run-xonotic.ps1](run-xonotic.ps1) 使用原版 OpenGL 入口和 `demos/the-big-keybench.dem`，用 `-userdir` 将配置和输出隔离在本轮项目 `tmp/` 目录。使用 ASCII 路径，先用 `-Preflight` 核对输入，实跑时去掉该参数。`-Architecture` 选 `x86` 或 `x64`。

| `-VideoBackend` | x86 | x64 |
| --- | --- | --- |
| `WGL`（默认） | `xonotic-x86-wgl.exe` | `xonotic-wgl.exe` |
| `SDL` | `xonotic-x86.exe` | `xonotic.exe` |

```powershell
./tools/game-test/run-xonotic.ps1 -GameDirectory '<游戏目录>' -Architecture x86 -Native -Preflight
./tools/game-test/run-xonotic.ps1 -GameDirectory '<游戏目录>' -Architecture x64 -VideoBackend SDL -DisplayMode DesktopFullscreen -Native -Preflight
./tools/game-test/run-xonotic.ps1 -GameDirectory '<游戏目录>' -Architecture x86 -CandidateDirectory build/dev-control/Release -CaptureSeconds 10 -Reflex -Preflight
```

- `-Native` 只做原生对照。桥接时可加 `-BridgeSupport` 核验桥接版宿主，`-CarrierReShadeIni` 指定配置。`-BridgeStats` 和定时采集均要求 DEV 候选。`-CaptureSeconds` 取 1–900 且小于 `-TimeoutSeconds` 时自动开启统计，`-Reflex` 要求定时采集。`-CaptureWindow` 单独采集窗口图。
- 桥接测试中省略 `-SourceDepthGL` 或指定 `1` 均优先 FP16，允许 FP32 后备。指定 `2` 做 FP32 对照。它仅写入源端 `[NR-Nexus-Bridge]`，不能与 `-Native` 原生对照同时使用。仅当 Carrier 请求且实际采用 EXTERNAL_D3D12 路径、同帧源深度有效时传输；验证 Present 超分时开启统一 DLSS 超分、关闭 VSR，确认输出宽高均大于源图，并核对 Carrier 的 `depth=bridge_native`。缺少运动时按需估算。全屏设置本身不证明源图分辨率低于输出。验证 NR 时可关闭 SR 和 FG，核对 Carrier 的 `NR source observation` 中 `nr_depth=discovered` 和同一输出的消费计数。
- DEV 版在源进程 `ReShade.log` 中按秒记录 `NR-BRIDGE depth_gl`。`source_export` 的 `export_stage` 为 0 未尝试、1 无同帧来源、2 无目标 plane、3 转换失败、4 已成对导出。源端导出和 Carrier 实际消费分别核对。
- `cpu_events` 中 `clears/draws/whole_*` 是上次报告以来的累计值。`frame_clears/frame_writes` 只统计当前取样帧截至首次拒绝的同尺寸清除和已认可的整景深度绘制调用，不计实际覆盖像素。`first_reject` 记录首次拒绝条件，`none` 表示未触发拒绝。`reject_target/same_target/fbo` 标识事件目标、是否与已选目标相同和帧缓冲（−1 未取得）。`compare` 是 GL 比较函数，`expected` 为清除确定的方向（1 正向、−1 反向、0 未确定）。
- `limit` 给出未满足整景条件的首项。`values` 中 `scissor/viewport` 依次为 x、y、宽、高，`range` 为深度下限和上限，`clip` 为原点和深度模式，`subresource` 为层级和分层标志。仅按对应项解释有效值，`none` 或未查询的值不作判断。用 `tests/cross_api/depth_events_gl.ps1` 回归 x86/x64 普通和 DEV 的模拟 GL 状态。
- 默认 timedemo 跑三轮。`-BenchmarkRuns` 调整轮数，多轮时排除首轮预热再汇总。`-BenchmarkPackets` 为 0 使用完整录像，正数只跑开头指定包数。引擎在 timedemo 中跳过限帧并关闭垂直同步，成绩只用于比较回放吞吐量。
- 比较 `-VSync on` 和 `-VSync off` 时使用 `-Realtime` 单次正常速度回放，可加 `-SourceFps` 请求源端限帧。在 `result.json` 中分别核对 `playback`、`gl.vsync`、`source_rate` 与实测回调速率。`bridge-metrics.json` 汇总整段诊断，`carrier-capture/bridge-metrics.json` 只看采集窗口。WGL 的 x86 和 x64 均已实机采集正常速度回放。驱动强制同步可覆盖游戏请求，单独记录实际交换间隔。
- SDL2 2.0.10 的 x86、x64 回放均录得 4K 客户区、NR 和 HDR 接收、生成帧提交、硬件刷新及自动退出。核对 `result.json` 的 `video_backend`、`gl.sdl`、最后一次 GL 初始化和视频模式，以及 `source-modules.json` 的实载驱动。原版内置 SDL2，拒绝额外的 `SDL2.dll`。临时上下文像素格式不能归给游戏窗口。
- `-DisplayMode DesktopFullscreen` 沿用桌面分辨率，不计作独占虚拟化。用 `-DisplayMode Fullscreen -FullscreenMode Auto` 请求游戏独占并验证自动转无边框，或用 `-FullscreenMode Borderless` 验证强制模式。Auto 的 Windowed 对照不要求虚拟独占或替换像素格式。核验同位数 WGL 组件、同一显示器的 `virtual-enter`／`virtual-leave`、源端首次交换及 Carrier 可见交接。对照可用 `-NoWglProxy`。窗口覆盖范围、实际显示模式和上屏回执分别验收。DEV 可从 Follow 真正独占开始，用 `-HotSettings '5:NRFullscreenMode=2'` 调用同一个正式设置入口；状态回读与采集首尾的实际源窗、当前显示器模式、源日志及硬件送显分开判断，不把设置已改即视为实际退出独占。

#### 早期图形 API

[run-legacy-portable.ps1](run-legacy-portable.ps1) 仅用于核定过文件写入范围的 x86 便携样本。游戏位于项目 `tmp/cross-api/legacy/games/`，先用 `-Preflight` 检查路径、冲突与转换组件，核定外部写入及已有保护后再用 `-PortableVerified`；只有已登记的 TR2 Demo 使用专门的注册表保护。只向 `-MutableFile` 指定的可写文件应用受保护恢复。绑定 Carrier 前若启动缩放导致客户区暂时不可用，执行器在原时限内重新计时，继续核对同一进程、前台窗口和源端代次。

| 样本 | 源 API 与转换层 | 观察点 |
| --- | --- | --- |
| Cave Story 日版 | `ddraw` · dgVoodoo → DX11 | 通过 `-ExpectedCloseStatus` 单独核对已知退出码 |
| Tomb Raider II Venice Demo 原版 | `dx2`（DirectX 5.0） · dgVoodoo → DX11/DX12 | 仅核定 SHA 的原始 TOMB2.exe：保护 HKCU 两个视图下原本不存在的游戏设置键。首启使用原版 setup 选择已确认的 dgVoodoo 硬件3D与窗口模式；未知对话保留给实机执行者。实际渲染窗、DDraw（原版通过 `IDirect3D2`，不要求独立 D3DImm DLL）、DX11/12 转换和 Carrier 单独核对；原版独占读取 `DATA/BOAT.TR2`，只为该素材建立独立私有副本并持续保护原件、前后核对两份哈希。采集成功后按原版包 readme.txt 的 ALT-F4 快捷键退出，仅对已绑定前台源窗派发并释放按键。原渲染窗销毁后若同一原版进程留下资源 #129 的「Available Now」广告（唯一 IDOK 与 1096 图像控件），确认一次 IDOK，再核对原始进程句柄退出和实际退出码 0。超时、未知通知、普通关闭回退与强退均不计通过。证据见 `exit.json` 的 `tr2_exit`、`tr2-window-history.json`、`tr2-registry.json`、`tr2-level-input.json`；Alt-F4 与原版广告已实机观测；广告确认的完整退出链路待实机复验。 |
| Tomb Raider IV: The Last Revelation 1999 原版 | `dx6`（DirectX 6.1 / IDirect3D3） · dgVoodoo → DX11/DX12 | 仅核定 Steam 原版 EXE 与 title.tr4 的 SHA，玩家安装独立复制至 D 盘 fixture。保护原本不存在的 Tomb Raider IV HKCU 设置；原版 #109 setup 只确认已核实的 dgVoodoo 适配器、硬件与窗口模式。实际模块、场景、退出码及恢复独立验收，未知对话留给执行者；实机待验。 |
| Unreal Tournament 348 Demo | `dx7` 或 `glide2` · dgVoodoo → DX11 | `-UnrealTournamentDemo` 与 `-RequireModule` 确认实际渲染器、场景及重建 |
| Live for Speed 0.2F | `dx8` · dgVoodoo、d3d8to9 或 DXVK | `-AdapterOnly` 做单层对照。区分 9 与 `-UpgradeD3D9` 的传输方式，DXVK 分开保留冷启动和 `-DxvkCacheFrom` 复用结果 |

当验证 DX8 经 d3d8to9 转为 DX9Ex 的真实深度时，可组合 `-UpgradeD3D9 -SourceDepthDX9 1`（2 为强制 R32F）以及 Carrier 的 `-CarrierReShadeIni` 中的 `NRUnifiedDLSSSR=1`，配合 `-FullscreenMode Borderless`。`SourceDepthDX9` 只写入源端临时 INI；用 DEV 源日志 `NR-BRIDGE depth9` 与 Carrier 的 SR `depth=bridge_native` 实际执行记录分别验证。LFS 0.2F 已在这条转换路径实测由真 SR 消费游戏深度，转换层样本仍与直接 DX9 游戏分别记账。

DEV 源端的 `NR-BRIDGE depth9_bound` 按清除事件记录首个拒绝条件（如 `depth_unsupported`、`color_not_backbuffer`、`extra_rt`）；同一帧可多次发生，不是帧数或成功使用深度的次数。`color_known=0` 表示在核验资源身份时已返回，没有额外查询颜色描述。

DEV 源端的 `NR-BRIDGE depth9_segment` 汇总同一深度在后续清除前的绘制段。`segment` 以本帧发生次序编号，`count`、`draws`、`vertices` 为窗口累计。`conflicts`、`empty`、`first_rejection` 用于区分资源冲突、空段和首个失败原因。`attempts` 与 `captured` 分别统计尝试和已保存到私有纹理的次数。`depth9` 的 `relay_busy` 统计无空闲颜色槽，`idle` 表示未请求深度，`no_ticket` 表示已请求但未取得本次交付所需的采集票据。仍需检查原槽交付和各功能的实际输入。最后一个未被清除的区段看 `depth9`。

DEV 的 `NR-BRIDGE depth9_cause` 与 `depth9` 共用 `generation/first/last` 窗口。按 `reason` 分别累加非零 `count`，应与主行的 `conflict`、`no_write` 对应。每次请求只计一次，完整清除重置此前可恢复的内容冲突，跨线程或资源销毁仍使整帧失效。

- `conflict` 记录首个冲突。`direction` 为深度比较方向与清除值相反，`compare` 为不支持的比较，`z_mode/state_query` 为深度模式或状态读取异常，`viewport/scissor` 为覆盖不足或查询失败。`rebind` 为回到原目标后校验失败。切换颜色附件本身不否决仍有效的深度。`clear/clear_bind` 为清除范围、值或绑定不符，`copy/retired/thread/busy/device` 分别指覆盖、销毁、线程、重叠采样或设备问题。
- `no_write` 记录首个被跳过的绘制。`test_off/mask_off/test_reject` 表示深度测试或写入关闭、已知比较不产生新深度，`other_depth/stream` 为其他深度或仅处理顶点。没有观察到这类绘制时记 `no_draw`。
- `previous_draw`、`other_color`、`pure_unset` 是同一原因下可重叠的子计数，分别表示此前已有合格绘制、首因发生时绑定其他颜色、纯设备未观察到全部测试开关、写掩码和比较状态。状态缺失本身不阻止交付。日志记录 CPU 观察结果，无法证明像素实际写入。

纯设备或设备检查未通过时，DEV 源端每队列每秒至多记录一条 `NR-BRIDGE depth9_device`。其中 `pure_present` 用于核对纯设备的当前表面，`unsupported_present` 记录设备检查失败。先查看 `ex_hr` 和 `creation_hr`，两者成功时 `pure=1` 表示纯设备。`dsv_hr`、`desc_hr`、`texture_hr` 分别对应 Present 时的深度绑定、原生表面描述和纹理容器查询，`8000000a` 表示未查询。仅在描述查询成功时解读 `depth_format`，其中 `5a544e49` 是 INTZ，`0000004b` 是 D24S8。该样本只反映 Present 时的绑定，无法确认更早绘制所用的深度。

传入 `-AdapterDirectory`、对应目标 `-Api` 及适用的 `-AdapterConfig`。开启处理时同时指定 `-CandidateDirectory` 和 `-ReShadeBridgeDirectory`。核对原始分辨率、实际源纹理、物理目标和已加载模块，避免把转换层或桌面缩放计为 Nexus 超分。

#### 通用 API 测试

- 用 `./tools/run-tests.ps1 -Suite scene-legacy -SoftwareOnly -DevControlMode Off` 运行旧 API 的 CPU、Mock 和 WARP 夹具，改为 `On` 验证 DEV。单测可选 `scene-legacy-graph`、`scene-legacy-camera`、`scene-legacy-controls`、`scene-legacy-snapshot`、`scene-legacy-layers` 或 `scene-legacy-dx10`。结果与设备证据见各套件的 `result.json` 和 `test.stdout.log`。
- DX9Ex 使用真实硬件，须单独指定 `./tools/run-tests.ps1 -Suite scene-legacy-dx9 -LegacyDx9Vendor nvidia -DevControlMode Off`，AMD 改为 `amd`。
- OpenGL 用 `./tools/run-tests.ps1 -Suite scene-legacy-gl -DevControlMode Off`。检查 `test.stdout.log` 中的 `NATIVE_GPU bits=`、渲染器及 GL 版本，并核对 `PASS route=1`、`2`、`3`。三条路径分别经外部 D3D12、NV D3D11 和键控互斥 D3D11，每条 9 帧，验证运动、深度、界面前颜色和 GL 状态恢复。
- 两个硬件套件均默认 x64，单测 x86 可通过 `-VcVars64` 指定 MSVC 的 `vcvarsamd64_x86.bat` 完整路径。`all` 和 `scene-legacy` 默认跳过这两项。夹具使用测试接收端，跨进程交付及实际算法消费另由下方脚本验证。

[pipeline.ps1](../../tests/cross_api/pipeline.ps1) 用合成源独立验证跨进程路径。[identity.ps1](../../tests/cross_api/identity.ps1) 的 `-QueueOnly` 在 x86、x64 的真实 Win32 线程消息队列分别测试输入钩子派发与并发卸载，结果见 `queue-x86.log` 和 `queue-x64.log`。去掉该开关再覆盖跨进程身份测试。两类测试各自记账，游戏接入须另验。

验证 Carrier 跨启动复用时，先在新目录运行带运动场的样例（如 `-Api vk -SceneFields`）。将退出后 `NR-Nexus-Carrier/ReShade.ini` 的 `[SceneFeed] LearnedMotion` 值原样传给另一次新目录运行的 `-LearnedMotion`。省略参数即不预填，传入值记在 `request.json` 的 `learned_motion`。按两次实际 Carrier PID 对照 `SceneMotionReading` 的首次提示、复验和消费者回执。已过期的读法应重新学习，不能按命中统计。

```powershell
./tests/cross_api/pipeline.ps1 -Architecture x86 -Api dx10.1 -DevControl -Seconds 20 -CaptureSeconds 10 -Reflex
./tests/cross_api/identity.ps1 -QueueOnly
./tests/cross_api/wgl_host.ps1 -NativeBootstrap
./tests/cross_api/carrier_recovery.ps1 -Mode Close -Fixture <x86源程序> -ReShadeBridgeDirectory <官方目录>
./tests/cross_api/carrier_startup.ps1 -Fixture <x86源程序> -ReShadeBridgeDirectory <官方目录> -Settings $settings
./tests/cross_api/pipeline.ps1 -Architecture x86 -Api dx11 -ModeProbe -IdleProbe -DevControl -Seconds 22 -Fps 60
python tests/cross_api/source_idle.py <上一步输出目录>
./tests/cross_api/pipeline.ps1 -Architecture x86 -Api dx11 -DepthScene -DepthGapAt 240 -DepthGapFrames 90 -ResizeAt 540 -SourceDepthDX11 1 -DevControl -DevDepthDX11Gpu -ModeProbe -Seconds 18 -Fps 60
```

- DX9Ex 查询交接对照用 [sources.ps1](../../tests/cross_api/sources.ps1) 的 `-Architecture x86 -Api dx9 -Transfer -Route 9ex -Dx9ABBA -TransferFrames 900 -TransferWidth 3840 -TransferHz 120`。同一测试程序交错运行原策略 A 和生产策略 B。先取自然时序，再单独用 `-BeforePresentUs 400` 制造延后或用 `-HoldPresent` 覆盖慢 Present。核对 `accepted`、`delayed_timed`、`delayed_run_max`、`recovery_flushes`、`cpu_p95`、`source_p95`。后两项单位为毫秒，传输测试止于接收端，不测显示延迟。
- [carrier_startup.ps1](../../tests/cross_api/carrier_startup.ps1) 在合成 DX11 源与 Carrier 冷启动时同步采集两路 PresentMon。在 `startup/capture.json` 核对各自 PID、交换链、首轮接管和可观测扫描间隙。保留两份 NPM1，不把采集开始前的时间或 `gap_available=false` 当作零延迟。`-StageOnly` 只检查部署与收尾。
- `-IdleProbe` 用合成 DX11 源在继续处理窗口消息时分别暂停提交 1.6 秒和 3.2 秒。配合 `-ModeProbe -DevControl` 单独运行 10–120 秒，不混用其他采集或切换尺寸。[source_idle.py](../../tests/cross_api/source_idle.py) 联合源帧、前台窗口采样和 Carrier 回执核对短暂停留、超时隐藏、恢复和显示代际。它验证窗口及 Present 行为，硬件刷新需另采。
- `-DepthScene` 在单窗口 DX10、DX10.1 或 DX11 源上附加 D24S8 深度绘制，颜色图案不变。每帧先全幅清到 1，再以 LESS 写近景 0.2 和远景 0.8。示例中从 0 开始计帧，240–329 帧解绑深度并继续提交颜色，330 帧恢复，540 帧随缓冲区重建深度。核对 `source.csv` 的 `depth_bound` 和 `depth_generation`，以及 `source.stdout.log` 的 `depth_scene` 事件。DX10.1 可用 `-Dx10FeatureLevel 10.0` 明确请求 FL10_0，默认请求 10.1。以 `source.stdout.log` 中的 `dx10_feature_level_requested` 和 `dx10_feature_level` 核对实际值，40960 和 41216 分别对应 10.0 和 10.1。FL10_0 选多采样、启用诊断和 SR 时必须有颜色送达且无深度导出。DX10/10.1 可用 `-DepthSamples 4 -DepthReversed` 对照多采样反向深度，诊断用 `-DevControl -DevDepthDX10`。DX11 加 `-DevControl -DevDepthDX11` 观察源端绘制，改用 `-DevDepthDX11Gpu` 复核 `depth11_gpu` 在 Present 的原始 D24 样点，预期范围约 3355443–13421772。性能对照关闭采样。
- DX12 和 Vulkan 可用 `-DepthScene -DepthGapAt 540 -DepthGapFrames 60` 验证同一资源停供和恢复。Vulkan 的主深度需要在渲染通道结束时保留。使用 `-DevControl` 时，源端 `VulkanDepth` 统计命令提交、有效候选和取用，`VulkanDepthTarget` 记录采样区间绘制最密集的主画幅深度附件，包含格式、采样数、用途、方向和清除。方向 0 未知，1 正向，2 反向。绘制可发生在获取交换链图像之前。借图、提交和实际消费分开核验。
- `VulkanDepthLease` 中 `leased_msaa` 标记已租出的多采样深度，`camera_requested/camera_owner/camera_active` 表示有请求、观察器所属设备、正在观察，`camera_maps/camera_sets/camera_draws` 对应映射、描述符绑定与绘制，`camera_calls/camera_answers` 分别为快照候选和实际取得的绝对相机。`VulkanDepthCopies` 的 `a` 和 `b` 是本次按提交顺序送入深度选择器的前两次多采样快照尝试，`same_batch/same_key/same_segment` 是同批、同图和同一清除段，`winner` 从 1 起计。`seal_jobs` 统计下游已接受的封存提交，`camera_submits/camera_queries` 是送入观察器的命令缓冲及查询次数。比较同一会话两个报告点的增量，按 QPC 对齐 Carrier。
- `VulkanDepthHistory` 区分录制、进入候选和最终租用。`a_ready/b_ready` 只表示参与选择时存在未租用的副本。`msaa_submitted` 累加已提交的多采样候选，`paired_key/paired_segment` 累加同图与同一清除段，`won_a/won_b/won_later` 分别对应第一、第二和更后面的候选胜出。`a_to_b` 记录第二个替代第一个的次数，`a_to_b_equal` 是其中同分次数。`msaa_no_buffer/msaa_no_resolve/depth_pool_busy` 分别记录录制时缺缓冲、解析失败与深度池忙。`msaa_reused` 累计同一次录制复用解析图和缓冲的次数，`msaa_slots` 是采样时已分配解析图的深度槽数量。复用存储不减少实际解析次数。`camera` 表示当前学习状态，`watch/retries` 表示观察次数和重新学习次数。`c0/c1` 分别报告两个候选的观察次数、参与帧和混合帧，有重试时来自最近一次未通过的观察窗口。
- DX11 和 Vulkan 可用 `-SceneFields` 代替 `-DepthScene`，通过正常渲染生成 M/D。DX11 使用时域历史，Vulkan 写入双通道浮点运动附件，随测试编译器从锁定的 Slang 工具生成着色器。DX12 的 `-SceneFields` 单独使用时只输出运动和颜色，加 `-DepthScene` 同时写深度，深度中断期间照常绘制运动。DX12 加 `-SceneMotionSnorm` 时生成 RGBA16_SNORM，核对导入格式、运动与深度各自的消费情况。复用 Vulkan 源程序时先用 `source_build.ps1 -Architecture x86 -VulkanSceneFields -ToolRoot .local/shader-tools`。核对 `source.stdout.log` 的 `scene_fields_frames` 和 `scene_fields_resets`。用 [scene_audit_dx12.ps1](../../tests/cross_api/scene_audit_dx12.ps1) 的 `-DebugLayer` 在 WARP 核对 RG16F、RG32F 和 RGBA16_SNORM 的重投影审核和解码。实际发现结果查 Carrier 逐帧消费。
- D3D11.1 干预测试沿用上述帧段，移除 `-DevDepthDX11Gpu`，另加 `-DepthGapAction discard-view`、`discard-resource` 或 `swap-state`。此时持续绘制深度，绘制后分别丢弃 DSV 内容、丢弃其资源内容，或切到无 DSV 的临时状态再恢复。核对 CSV 的 `depth_action` 和 `depth_action_qpc` 至 `depth_action_return_qpc` 位于 Present 前。三种情形的 `depth_bound` 均应为 1。丢弃后内容未定义，不按采样值判定有效；交换状态本身不丢弃像素，单独核对状态跟踪和恢复。
- DX10、DX10.1、DX11、DX12 和 Vulkan 的默认 SDR8 移动图案可加 `-DepthCamera`。DX12 使用实际分段写入的图形根常量，不读取映射缓冲区。Vulkan 的顶点着色器从游戏侧常量缓冲读取视图和投影，复用已编译测试程序时先用 `source_build.ps1 -Architecture x86 -VulkanDepthCamera -ToolRoot .local/shader-tools`。随源端绘制上传视图、投影矩阵，颜色、近远景和相机平移一致。`depth_camera_frames` 只证明源端绑定。结合 `-Reflex` 检查每个消费者的 `reconstructed/discovered` 区间，断档后应先恢复 D，重新取得一对相机后再恢复重建 M。
- 提前整清测试在 `-DepthScene` 上加 `-DepthClearBeforePresent -DepthViewportMax 0.98`。视口上限可设 0–1，默认 1。上限为 0.98 时，近远值约 0.196 和 0.784，写完后在 Present 前整面清回 1，颜色不变。配合 `-DepthGapAt 240 -DepthGapFrames 90 -DepthGapAction rewrite` 仅在这一段清后重绘全屏近景，检查歧义期间的回退和后续恢复。核对 CSV 的 `depth_viewport_max` 回读及 `depth_clear_qpc`、`depth_clear_return_qpc`、重绘和 Present 顺序。源端清前内容看 `depth11_gpu` 的 `point=before_clear` 与 `write_vp`。
- 在清除前测试上加 `-DepthComplementary`，要求 `0 < -DepthViewportMax < 1`。左右半屏绘制分别使用全尺寸 XY 与相邻深度范围 `[0,c]` 和 `[c,1]`。`c=0.98` 时深度约 0.196 和 0.996。核对源 `depth_complementary_frames`、视口回读、`depth11_gpu` 取样与 SR 记录，动态时域稳定性另验。
- DX11 源可在 `-DepthScene -DepthCamera` 基础上加 `-MappedDepthCamera`。重新用 `source_build.ps1 -Architecture x86` 生成夹具。相同 VS b1 视图和投影由 `UpdateSubresource` 改为动态常量缓冲的 `Map(WRITE_DISCARD)`、写入和 `Unmap`。核对源启动的 `mapped_depth_camera=true`、结束时的 `depth_camera_frames` 及下述两端记录。可与深度停供或 `-CameraPhase` 各自搭配；做时相对照时所有组使用相同的上传方式。
- DEV 的 DX11 源端 ReShade.log 中，`NR-BRIDGE scene11` 记录深度需求和来源。启用 Scene Feed 后，用 `observation` 定位已结束的观测帧，核对候选数量、所选表面的写入数、画面关联、复制与归一化。每 61 次观察抽样一次，避免固定抽中 2×、3× 跳过的相位。`graph=idle` 只表示这帧没有独立 D 的观测记录。`posted` 只确认颜色帧提交，仍须查接收端的 NR、SR 或 FG 实际绑定。
- 在相同源序号上核对 `scene11` 的 `preclear`（覆盖前复制）、`vs_armed`（随深度取相机）以及十六进制 VS 槽掩码 `vs_bound / vs_map / vs_read`。三者分别累计该深度段实际绑定过、已知被写映射失效过、存在可读上传范围的槽位，可能交叠。`vs_bytes` 是最大绑定字节数。`vs_pick=1` 时 `vs_slot / vs_offset / vs_saved` 指向所选槽、浮点偏移和是否来自已保存的上传。写映射无法直接读取，`vs_gpu / vs_pending` 分别记录 GPU 采样和等待学习的槽掩码。学习只记布局，源端在提交和 Present 结束时非阻塞读取当前绘制对应的矩阵。使用 GPU 副本时，`vs_slot / vs_offset` 指向已学会的位置，浮点偏移相对当前绑定起点。
- `pose_direct / pose_finish` 累计在槽首次发布前、实际 Present 后还未被领取时分别取得并写入的相机数。`pose_busy / pose_claimed / pose_invalid` 对应最终仍忙、槽已无写入权、映射或解析失败。仅计写映射等需要读取 GPU 副本的情形，CPU 上传不计入。
- 开启 DEV 统计（`NR_NEXUS_BRIDGE_STATS=1`），按会话、`sequence` 和 `display_epoch` 查 Carrier 的 `NR-Nexus-Bridge.jsonl`。排除 `redraw` 后，逐帧对照以下字段，再核对 NR、SR、FG 消费回执和画面。可用 `tests/cross_api/memory.ps1` 验证合成记录、字段隔离与脱敏。

  | 阶段 | frame 行字段与含义 |
  | --- | --- |
  | 源端 | `source_depth / source_depth_camera` 表示槽带深度、深度带绝对相机。`source_scene_camera` 单独统计绝对相机或场景矩阵。`source_jitter_known` 含已知零值，`source_jitter_declared` 为游戏声明，`source_jitter_mixed` 表示同帧存在不同偏移。`source_game_reset` 记录收到的游戏重置信号。 |
  | 运动与副候选 | `source_motion_candidate` 表示主原始 M，`source_motion_key_known` 只记录键是否存在。`source_motion_format`、`source_motion_width`、`source_motion_height`、`source_motion_reference` 分别记录 DXGI 格式码、有效宽高和源参考帧。未提供候选时数值为 `null`。`source_decoded / source_decoded_reference` 单列源端已解码 M。`source_other_motion / source_other_depth` 为源端副候选。 |
  | 接收端 | `carrier_motion_loaded / carrier_depth_loaded` 和 `carrier_other_motion_loaded / carrier_other_depth_loaded` 分别表示主、副原始 M 和 D 在当前帧可访问。`carrier_imported` 为直接导入已解码 M，`carrier_decoded` 为本地审核解码产出，`carrier_depth / carrier_hudless` 为实际交给 Present 的 D 与无 HUD 纹理。 |
  | 深度解释 | `carrier_depth_raw_reversed / carrier_depth_raw_known / carrier_depth_raw_bottom_up` 分别表示所选 D 的原始 Z 方向、方向是否已确认及源图是否自下向上。方向未知时采用统一兜底。无交付 D 时方向和行序为 `null`。交付纹理均已转成自上向下、近端为 1。 |
- 按源 API 选择 `-SourceDepthDX10 1` 或 `-SourceDepthDX11 1`，允许按需传输 FP16，格式不可用时后备 FP32。改为 `2` 强制 FP32 对照。省略精度参数仍按需传输。省略 `-DepthScene` 及两个 `-DepthGap*` 参数可测全程无深度。检验相机重建时在 Carrier 开启 `NRSceneFeed`。单测 NR 或需要深度的补帧算法时可关闭超分，分别核对对应功能的深度来源。验证超分接收和回退时，通过 `-Settings` 设置 `NRUnifiedDLSSSR=1`，关闭 VSR。测试放大时确保输出宽高都大于源图，测试 DLAA 时保持等尺寸并取消缩小渲染尺寸的请求。按源 Present 的 QPC 区间匹配同一会话的 Carrier 帧，另查 Carrier 的 `ReShade.log` 中 `Present DLSS SR` 的 `depth=bridge_native`（Present 时有效）、`depth=bridge_before_clear`（清除前快照）、回退和恢复记录，DEV 状态快照看 `present_sr.depth`。该读数只归属 SR。源端绑定与 GPU 样点只验证源图。
- DX10/10.1、DX11 的合成源加 `-AutoResizeClient -ModeProbe -FullscreenMode Borderless`，用小于桌面且同宽高比的 `-Width`、`-Height`。再次运行加 `-PreserveSourceSize`。对照源日志 `size_scoped`、`size_observed`、`size_filtered`、夹具 `wm_size_count`、`auto_resize_count` 与实际交换链尺寸。`-ResizeAt 195 -ResizeRestoreAt 395` 验证两次主动重建。加 `-SourceBorderless` 覆盖原有弹出窗口，或以 `-UseStartupResizeStyle` 建立原带框样式与新实际客户区错配的反例。正例核对每次主动变化只收到一次通知、没有再次升到桌面分辨率、退出恢复及逐代实际送帧。切换到 `-FullscreenMode Follow` 时去掉 `-PreserveSourceSize`，配合 `-ClientResizeAt` 和 `-ClientRestoreAt` 验证窗口消息。`bridge_deploy.ps1` 的 `-PreserveSourceSize` 用于对应 DXGI 游戏实测，单独核对源、客户区和真实输出尺寸。
- [depth_events.ps1](../../tests/cross_api/depth_events.ps1) 和 [depth_observer.ps1](../../tests/cross_api/depth_observer.ps1) 默认检查 x86、x64 的普通及 DEV 观察路径。运行 [depth_convert.ps1](../../tests/cross_api/depth_convert.ps1) 时，`-CpuOnly` 仅编译和校验参数，`-Warp -DebugLayer` 和 `-DebugLayer` 分别验证 WARP 和实际 GPU 的格式、方向、视口归一化、清前快照、谓词与计算状态恢复。`-VendorId` 选择硬件厂商。使用已准备的编译器、宿主和普通构建的 `embed_file.exe`。
- [wgl_host.ps1](../../tests/cross_api/wgl_host.ps1) 默认只测 ABI。`-NativeBootstrap` 另起 x86、x64 原生进程，比较临时上下文销毁前保存的驱动与代理函数能否在新窗口选择并设置相容格式。检查 `*-native-bootstrap.stdout.log` 的 RGBA、深度、模板、`applied=1` 和 `cleanup=1`。
- [carrier_recovery.ps1](../../tests/cross_api/carrier_recovery.ps1) 只对合成 x86 DX11／DX12 源的第一代测试 Carrier 注入受控退出。`-CpuOnly` 检查回执拒绝逻辑，`-StageOnly` 仅暂存。`Close` 和 `Abort` 分别请求正常关闭和异常退出。核对 `recovery.json` 两代进程和会话、退出码、间隙内源提交数以及第二代可见 Present 延迟。两种模式均已在 DX11 实测，可见提交与实际硬件刷新分开统计。
- `-Architecture` 可选 `x86`、`x86-laa`、`x64`。`-Api` 可选 `dx9`、`dx9ex`、`dx9on12`、`dx10`、`dx10.1`、`dx11`、`dx12`、`gl`、`vk`。按场景选择 `-Vendor`、`-VSync`、`-Signal`（`sdr8`、`sdr10`、`scrgb`、`hdr10`）和 `-NoVulkanSemaphore`。`-ReShadeBridgeDirectory` 指向官方四文件目录或含 `stage` 与 `stage32` 的自编目录。定时采集要求 DEV，`-Seconds` 至少比 `-CaptureSeconds` 多 6 秒。
- 用 [direct.ps1](../../tests/cross_api/direct.ps1) 对照 x64 原有单进程 DX11、DX12 和 Vulkan。用 `-FullscreenMode Follow` 保留游戏偏好，`-FullscreenMode Borderless` 强制无边框。DXGI 首建与重建分别核对独占查询、窗口和实际桌面。Vulkan 通过 `-VkFse` 选择扩展请求，按交换链代次检查重建、实际尺寸和 HDR 元数据。
- 用 `source_build.ps1 -Architecture x64` 的产物运行 `direct.ps1 -Fixture <exe> -Api dx12 -EmbeddedFsr2 -Width 960 -Height 540 -Settings @{NRSceneFeed=1;NRUnifiedDLSSSR=0;NeuralUplift=1;NRHookPoint=2;NRIndependentFG=0}`，核对合成的 640×360→960×540 内嵌计算链保留原输出。省略 `-Signal` 使用 scRGB（RGBA16F）。加 `-Signal sdr8` 时最终锐化和背缓改用 RGBA8，`fsr2_output_dxgi` 记录实际格式。固定尺寸的 DX12 测试可加 `-ExplicitBufferSize` 直接给 DXGI 传入宽高，默认由窗口确定。将 `NRUnifiedDLSSSR` 改为 `1` 并加 `-ExpectFsr2Replacement` 要求替换结果进入背缓。`-Fsr2Faults` 每 64 帧插入错误组数和错误常量，核对原输出和恢复，需至少 48 帧。`-Fsr2Snorm` 使用 RG16_SNORM，另加 `-Fsr2Rgba` 改用 RGBA16_SNORM，可叠加 `-Fsr2Typeless` 以对应的无类型纹理创建有符号视图。`fsr2_snorm_frames` 统计经运动扩张 Pass 回读确认的前景 XY 帧数。`source.stdout.log` 的 `fsr2_sample` 记录累积和继承绑定的半精度位值，`shown` 保留背缓的半精度位值或 8 位通道码，`finished` 汇总原始、改变和恢复次数。SDK 评估、M/D 消费和实际送显分别用插件日志、DEV 回执与 PresentMon 核对。该夹具复用上游多 Pass 结构，不执行完整 FSR2 算法。
- 普通 x64 的 `direct.ps1 -Api dx11 -SceneFields` 和 `pipeline.ps1 -Architecture x86 -Api dx11 -SceneFields` 使用同一份 UE4 风格时域场景。用源端 `scene_fields_frames/resets` 核对提交；可用 `-SceneCutAt <帧>` 让现有窗口内的原时域着色器在指定帧丢弃历史，并记录该帧 Present 的 QPC，无需调整分辨率或重建 Carrier。再分别核对插件实际采样、绑定及送显。对 DX12 独立源 DLL，在 `pipeline.ps1 -Architecture x86 -Api dx12 -EmbeddedFsr2 -Signal sdr8` 使用相同的内嵌 FSR2 夹具。此时源端被动识别，原应用各帧最终输出应不变；M/D、Jitter 及历史的实际跨进程交付须从 Carrier 回执另验。
- 内嵌 FSR2 的直接和跨进程夹具都可加 `-SceneCutAt <源帧号>`。例如选择 DX12、`-EmbeddedFsr2 -Signal sdr8 -SceneCutAt 300`，使该基础帧的 FSR2 内部 frameIndex 从连续值归零，同一纹理、窗口和源序号连续。源端 `scene_cut` 有 Present 与返回 QPC；与 `fsr2_reset_probe` 中帧号及完成读回对应，分别核验 cut 时未读旧历史、下一帧恢复正常 prior-read，并验证当前物体运动像素不因内部计数重置消失。另可独立加 `-Fsr2DepthDirection Forward` 或 `Reversed`，按 AMD FSR2 有限投影契约填 CBV、实际 DSV 分别写远/近 1/0.25 或 0/0.75；`fsr2_depth_sample` 与 `fsr2_depth_frames` 记录真实 GPU 深度回读。缺省仍保留旧样本的方向未知，不将两项绑定。两种证据分别属于受控源端；Carrier 的同一源序输入、真实 NR/SR/FG、可见输出仍需独立核实。
- 在上述 DX12 SDR8 测试中加 `-Fsr2SourceSwitch -DevControl -Seconds 18 -Fps 60 -CaptureSeconds 3`，保持 `NRUnifiedDLSSSR=1`。先从 `NRSceneFeed=0` 冷启动。前段运行完整时域链，中段用相同的锐化程序和输出纹理做空间缩放，末段重建输出并恢复时域链。用 `source.stdout.log` 的 `fsr2_segment` 和 `capture/capture.json` 的 `fsr2_samples` 对齐每段的 QPC 时间和真实输出，核对三段均无 Scene Feed 调度、识别、接管，独立 Present 的 written 与 accepted 均有增长。夹具不调用游戏 SDK。开启场景输入的对照另加 `-ExpectFsr2Replacement`，仅首末两段由接管交付，Present 只在空间缩放段写入。采样和夹具通过后仍需核对 SDK 及同帧消费者。
- 核验 Streamline 先启动的 DX12 共用 NGX 会话时，在上述接管用例加 `-Signal sdr8 -ExplicitBufferSize`，设置 `NRIndependentFG=1`、`NRIndependentFGBackend=3`、`NRIndependentXeFGStreamline=0`，关闭 VSR 和 HDR。记录驱动 SR 覆盖及实际加载的模块。无驱动覆盖时，核对随包 `NR-Nexus/nvngx_dlss.dll` 的加载和真实 SR 评估，防止仅凭驱动额外提供的模型判定运行库路径正确。
- 复核直连 VFG 启动时，在上述直连命令中加入 `-DevControl -Seconds 33 -CaptureSeconds 21 -VfgTrace`。ETW 早于正式采集开始。对照 `capture/capture.json` 的 `vfg_trace` 及 `capture/vfg-timeline.json` 中同进程、同链的工作线程事件、调度与 Present 尝试。以正式窗口 QPC 筛统计，排查首 G 时另看窗口之前的数据。用同窗 PresentMon 上屏回执区分生成提交与显示。原始 ETL 按测试生命周期清理。
- 在同一源场景用 `-HotSettings '3:NRSceneFeed=0','7:NRSceneFeed=1'` 对照场景发现，读取独立的 `scene_feed.requested` 开关回执。配合 `-Reflex` 分开检查 M、D 的实际消费。关闭期间检查 Bridge 发现的深度和运动是否停用，重新开启时确认消费对应新的源帧。
- 测试 Carrier 热切时给定 `-HotSettings '2:NRIndependentFG=1','12:NRDLSSMFGModel=3'` 等按采集秒数递增的操作。模型编号对应 0 DLSS-G、1 XeSS-FG、2 VFG、3 Frayxel。需使用 Streamline 路径并预留足够的初始化时间。`-ObserveRebind` 通过同一个 DEV 控制和配置回执跟踪交接，和 `-Reflex` 分轮采集。核对 `capture.json` 的请求、状态、输出代次及每段硬件显示。仅有配置回执不能确定实际运行的模型。双进程旁路见 [PresentMon 工具](../presentmon/README.md)，源窗接管期单列，隐藏阶段从稳态统计中排除。
- **Frayxel 增强 HUD 保护。** `-DevControl -Reflex` 时查看 `capture.json` 的 `reflex.frayxel`。模型 3 的 `NRIndependentFGFrayxelQuality` 为 0 标准、1 均衡、2 性能。用 `-HotSettings '3:NRIndependentFGFrayxelHudProtection=0','8:NRIndependentFGFrayxelHudProtection=1'` 对照。`states` 的 `requested/supported/applied` 分别是请求、运行库支持和应用状态。缺少接口时应用状态为 `null`。`setter_calls` 只计实际调用。`verified_groups` 核对同一来源的源批次、GPU 退役和 SDK 组，`hot_settings[].observed_groups` 只计设置回执后的匹配组，`display_groups` 另需上屏证据。无有效组时保留未验收。HUD 画质另验。
- Direct3D 桥接可用 `-SourceWindowed` 向源端交换链请求窗口模式。`-Windowed` 走游戏自己的启动选项。`-SourceSyncInterval` 省略时继承，可指定 0 或 1，保留已明确设置的间隔。查源端日志 `native_windowed`、`native_sync_interval` 和 `hr`。DXGI 在 Present 时提供间隔，交换链状态读回为 `unknown` 时不能推断实际同步。
- `-SourceMaxFrameLatency` 适用于合成 DX10／10.1／11 和 Steam 的正当防卫 2、Crysis DX10、古墓丽影及阿卡姆之城 DX11 桥接。默认 0 保持原策略，1–16 只请求下调源设备的 DXGI 排队上限。共享设备多链、可等待交换链或缺少 `IDXGIDevice1` 时不接管。释放时仅在值仍等于本轮写入值时恢复。核对源端日志 `SourceMaxFrameLatency` 的原值、读回值和 HRESULT，实际排队深度与延迟需另测。

- **送显端排队。** `-Settings @{NRCarrierQueueLimit=1}` 设置 Carrier 应用交换链上限，默认 1，可选 2。DEV 用 `-HotSettings '4:NRCarrierQueueLimit=2','9:NRCarrierQueueLimit=1'` 往返。对照 `hot_settings[].readback.observed` 的 DXGI 回读、交换链代次和逐帧 `pacing`。上限不等于实时排队深度。A/B 保持源端 `SourceMaxFrameLatency`、同步和负载一致。
- **长稳。** 非独占且不切桌面模式的合成会话可用 `-Seconds 1800 -CaptureSeconds 60`。会话最多 3600 秒，计时采集最多 900 秒。短窗 CPU、功耗和显示速率不能外推到全程。

#### 跨进程 XeSS-FG 时相对照

在支持 Tensor XeSS-FG 的设备上，用同一份 DEV 候选、同一份 x86 源程序和同一套 ReShade 做四次短采集。源程序按 60 Hz 目标绘制 960×540 SDR8 移动图案及近远深度。A、B 绘制偶数时相，C、D 独立绘制奇数时相。A、C 开启 Scene Feed，核对重建运动和发现深度。B、D 关闭 Scene Feed，核对 NVOF 和平面深度。将 `$official` 指向官方 ReShade 四文件目录，准备含 NumPy、Pillow 和现有采集依赖的 Python。

```powershell
$fixture = ./tests/cross_api/source_build.ps1 -Architecture x86
$id = [guid]::NewGuid().ToString('N')
$runs = @('a','b','c','d') | ForEach-Object { Join-Path $PWD "tmp/cross-api/pipeline/$id-$_" }
$score = Join-Path $PWD "tmp/cross-api/pipeline/$id.json"
$nrSr = 0
$options = @{
    Fixture=$fixture; ReShadeBridgeDirectory=$official; Architecture='x86'; Api='dx11'; DevControl=$true
    DepthScene=$true; DepthCamera=$true; Width=960; Height=540; Fps=60
    Seconds=28; CaptureSeconds=12; Reflex=$true
}
$settings = @{
    NeuralUplift=$nrSr; NRUnifiedDLSSSR=$nrSr; NRHookPoint=2; NRPasses=1; NRVideoSRMode=0
    NRIndependentFG=1; NRIndependentFGBackend=3; NRDLSSMFGModel=1; NRDLSSMFGMultiplier=2
    NRDLSSMFGDynamic=0; NRIndependentFGOutputFps=0; NRIndependentXeFGTensorCore=1
    NRXeFGTensorCoreConfigVersion=1; NRIndependentXeFGFrames=1; NRMotionEstimator=1
    NRFrameGenerationInput=0; NRHdrBackend=0; NRResolutionScale=1; NRPreset=1
}
foreach ($i in 0..3) {
    $settings.NRSceneFeed = 1 - ($i % 2)
    ./tests/cross_api/pipeline.ps1 @options -CameraPhase ($i -shr 1) -Settings $settings -OutputDirectory $runs[$i]
}
python -B tools/game-test/carrier_phase_quality.py @runs --output $score
```

- 核对每组 `arm[].motion` 和 `arm[].depth` 的实际消费。两组同时改变运动和深度来源，差异只能归于这两条完整路径。`requested_source_depth_dx11` 保留原始请求值，0 表示未指定。`different_source_depth_settings` 只比较精度偏好。
- 复查曾在关闭 Scene Feed 时独立传输深度的旧采集，评分命令加 `--legacy-source-depth`。此时 B、D 必须有显式的源端深度请求和实际发现深度回执，报告中 `arm[].legacy_source_depth` 为真。
- 采集保持 12 秒。示例让测试源运行 28 秒，给设备初始化、采集结束和核验窗口留出时间。评分记录各组的 `fixture_seconds`，以相同图案编号、实际消费者、提交和送显时序核对样本。
- `$nrSr=0` 单测 FG。两组前后基础帧都要在采样区 RGB 字节一致，C、D 同时存在时还要求两幅参考基础帧完全一致。也可只采 A、B、C 并按该顺序向[评分器](carrier_phase_quality.py)传三个目录。将 `$nrSr` 改为 1，换新目录重测 NR、Present SR 等尺寸和 FG 整链。整链的基础帧可能不同，两套参考各有独立历史，应并列报告同一时相交集的两组结果。
- 每次最多 12 组。按源端 `source.csv` 的 `stamp` 对齐颜色、相机和深度，核验两端 Present 的 QPC 嵌套、实际消费者、SDK 记录和同一 Token 的硬件 G→B 顺序。读回顺序为右 B、G。跳号、缺失和歧义不插补。对照 `common_midpoints`、`arm[].rejected`、`excluded` 与源端和 Carrier 实际间隔。图案的中点不等于显示时间中点，帧率及调度差异也会影响时域处理。
- 评分范围为左上角 (384, 222) 起的 192×96 SDR8 RGB 区域。`psnr_db` 越高越好，`mae_8bit` 及近景左边界两侧各 8 像素的 `edge_mae_8bit` 越低越好。完全相同的像素用 `identical` 标记，PSNR 留空。`a_minus_b` 为重建减 NVOF。该比较仅覆盖合成源的局部生成图，不单独评定 NR、SR 或实机游戏画质。
- 核验报告后，对本轮各目录执行 `foreach ($run in $runs) { ./tools/game-test/complete-carrier-phases.ps1 -RunDirectory $run -ScoreFile $score }`，按登记和哈希释放本组 `planes.raw`，保留时序和回执。追加 `-WhatIf` 可预查。回归用 `python -B tools/game-test/test_carrier_phase_quality.py`，只查时序可用 `python -B tools/game-test/carrier_phase_quality.py --links-only @runs`。

#### 采集和分析

**受保护的画面采集。** 从仓库根运行 `$reader = ./tests/cross_api/hdr_region.ps1`，将 `-HdrRegionDll $reader` 传给支持的场景。Desktop Duplication（DDA）只读取本轮游戏的可见客户区或指定区域。核对源进程、前台 HWND、客户区、目标显示器和遮挡。跨进程时还要核对 Carrier 身份及唯一输出 HWND，确认输出窗口位于源窗口上方、完全不透明、允许输入穿透且不抢焦点。截图与同名 JSON 保存在 `capture-review/`，查看源端和输出端身份、`desktop_qpc`、色彩格式及 SHA-256。预览图不能证明显示器实际亮度。

**原生与仅 ReShade 对照。** 在支持上述采集的 DX9／DX10／DX11 场景选择 `-Native` 或 `-ReShadeOnly`，加 `-HdrRegionDll $reader -CaptureScript tools/game-test/bridge_control_capture.py -CaptureSeconds 65`。[bridge_control_capture.py](bridge_control_capture.py) 在保护期内复核游戏模块和前台，不发游戏输入。检查 `control-capture/capture.json`、`capture-review/control-client.png` 和同名 JSON。该回执只证明单次非纯色客户区采集，不能用来计算帧率或补帧倍率。

Steam 受保护采集可在 `bridge_deploy.ps1` 增加 `-DevControl -CaptureScript tools/game-test/carrier_capture.py -CaptureSeconds 60`。[carrier_capture.py](carrier_capture.py) 启动时要求剩余保护时长至少 25 秒，启动前预检要求本脚本的保护预算至少 30 秒，预热 30 个不同源帧后采集 10 秒，同步采集 DEV 状态、PresentMon 和 Reflex。这里的 60 秒是 runner 保护预算。只有同一轮 `capture-complete.json` 与采集器零退出码同时成立，才放行后续退出。

**Carrier 首次补帧未交付。** DEV 下检查 Carrier 的 `ReShade.log`。首次 `HOST_GUI_FAILED` 会留下 `Carrier DX12 host GUI failed`。首次发布图层及首次排入生成帧时记录 `Carrier DX12 host GUI published`。`generation/attempt` 标明对应的交换链缓冲代次与尝试，`engine` 为实际入口，`frontend` 为接收阶段，`capture` 为同一前端的图层采集阶段。`capture_missing` 表示有票据却没有收到图层，`no_precision_pso` 表示已绑定管线缺少精度副本。`last_clone`、`last_caller`、`host_ps` 分别记录最近一次管线处理进度、调用方及宿主 GUI 像素着色器匹配结果。`first_read` 与 `scheduled` 是这次尝试的颜色读取提交和生成排程状态，最终送显查同帧 B/G 回执。

**Carrier 场景数据。** 需使用同一套构建中的源端、对应位宽的 Vulkan WSI（如适用）、Carrier、主插件和时域组件。示例在关闭超分时切换场景输入。

```powershell
$settings = @{ NeuralUplift=1; NRSceneFeed=1; NRUnifiedDLSSSR=0; NRIndependentFG=0; NRHookPoint=2 }
./tests/cross_api/pipeline.ps1 -Architecture x86 -Api vk -SceneFields -DevControl -Reflex -Settings $settings -Seconds 28 -CaptureSeconds 10 -HotSettings '3:NRSceneFeed=0','7:NRSceneFeed=1'
```

Xonotic 和早期 API 的桥接测试指定 `-CaptureSeconds` 后也会自动调用同一采集器。查看 `carrier-capture/capture.json` 的 `dev_before.scene_feed` 和 `dev_after.scene_feed`。核对 `requested` 中的统一 SR 开关，再对照同一输出和代际的 `outputs[].consumers.nr`、`fg`、`sr` 的 `sequence`、`count`、`recent`、`motion` 和 `depth`。源端导出只说明已发送。两次只读快照可核查消费进展，不能推算区间内每种深度的占比或显示帧数。旧版不支持或超时可查同级 `observations.scene_feed`，缺测不按零次计。

**Carrier 逐帧消费。** Xonotic 用 `-CaptureSeconds 10 -Reflex` 复用现有 ETW 跟踪。查看 `capture.json` 的 `reflex.scene_consumers`，分段时看 `reflex.segments[].scene_consumers`。`reflex.json` 同样保留该节。仅统计各段从首次提交至末次呈现前输出进程的 `SceneConsumer`。按输出、设备、视图、代际、epoch 和消费者分组，`sources[]` 按运动和深度来源列出连续序号闭区间 `sequence_ranges`。`events` 保留每次消费，`unique_frames` 按场景基础帧序号去重。同帧多个来源的帧数可能重叠，不能相加当作显示帧数。`rejected` 记录无效数据，`available=false` 表示缺少有效事件，不影响原采集判定。

同一窗口的 `reflex.scene_layers` 分别统计导入候选的探测原因、发布的快照和实际 SDK 图层。按后端、格式和色彩空间查看 `deliveries`，其中 `layer` 表示带图层，`linked` 表示同代次、源帧及纹理地址能关联到该快照或同一颜色版本的 NR/SR 编辑结果，`sdk_success` 表示 XeSS-FG 接受标签或 FSR 成功调度。缺少关联时保留 SDK 实际结果。物理显示另查 PresentMon。

`deliveries[].frames[]` 按代次、输入图层有效位 `input_hudless` 和来源状态 `guide` 压缩有效帧序号，`sequence_ranges` 为闭区间。仅按同代次、同序号、同颜色版本的 XeSS-FG 源事件记录 NR 编辑、颜色变更及各阶段图层是否存在。来源未匹配或冲突时 `guide` 为 `null`，缺失字段也保留为 `null`。

**Carrier 插帧回执。** 同一 DEV `-Reflex` 采集在 `reflex.json` 的 `streamline_receipts`（分段时在 `segments[]` 内）使用上述时间窗。`available` 和 `events` 对应宿主事件，`confirmed` 仅计 `Result=0` 且 `Confirmed=1`。`states[]` 按实际标签、原生推理、重置、SDK 报告及录制结果分组，`unconfirmed[]` 保留宿主 `Epoch/Sequence/Token`，可按令牌核对 `groups` 的实际显示时相。两次显示仍可能包含重复的基础图。`guide_samples` 和组内 `guides[]` 仅统计 `Tagged=1` 且 `ColorOnly=0` 的有效观测，标签成功与插帧确认分别统计。`GuideJitterX4096/Y4096` 除以 4096 得到像素偏移，`GuideMotionJittered` 表示运动是否带抖动，`GuideClipToPrevious=1` 时 `GuideClip8Q` 除以 4096 为实际相对矩阵的第 8 号元素（从 0 计）。缺失或不适用的量为 `null`，旧事件可能没有 `guides`。该摘要不影响原采集判定。

| 角色 | 必须核验的证据 |
| --- | --- |
| 游戏源端 | 实际 EXE、PID、创建时间、前台窗口、回调帧序号。`source_callback_fps` 是源回调速率，`retained_sources` 统计处理端接收的有效源帧 |
| x64 处理端 | Carrier 身份、父子关系、资源代际和会话 QPC。DEV 前后计数差可能含窗口边界外的调用，需另验 GPU 完成 |
| 物理输出 | 绑定当前可见输出窗口、交换链和显示代际。仅统计归属于这条链的 PresentMon 回执，排除源端及内部链 |

独立观察已运行的会话时给采集器传 `--source-pid`、`--source-created`（十进制原始 FILETIME）、`--carrier`（EXE 绝对路径）和 `--output`（项目 `tmp/` 下新目录）。按需指定 `--generation`、`--seconds`、`--warmup-frames`、`--dev required`、`--reflex`。此入口不负责启动或退出游戏。

- **Carrier 超分尺寸。** DEV 采集的 `dev_after.present_sr.carrier` 保留受理的源帧序号、窗口、资源代次、显示代次及时间。`size_confirmed` 与菜单共用有效性检查，只有当前可见且对应的输出才可将 `present_sr.input_width/height` 和 `output_width/height` 分轴相除。对照两次 `accepted` 增量，排除退出后仍留存的记录。请求设置另读同次标记的 `dev_after.sr_settings`，旧版或缺失值按未知处理。NR 工作尺寸另读 `stages`。
- **同窗口核验。** Steam 每次尝试在 `carrier-capture/` 写 `capture.json`、`presentmon.npm1` 及 Reflex 证据，合成源使用 `capture/`。Steam 包装脚本在 runner 返回后，按同一会话、物理链和 QPC 左闭右开区间关联归档的 `NR-Nexus-Bridge.jsonl`，在 `-BridgeRoot` 下写 `bridge-metrics.json` 和 `bridge-analysis.json`。分别看 `metrics`、`capture_verified`、`normal_exit`、`guard_verified`、`deployment` 和 `passed`。即使数据可用且保护恢复成功，非正常退出仍记整轮失败。
- **上屏。** [bridge_metrics.py](bridge_metrics.py) 按基础帧 B、生成帧 G、重复帧 R、未知 U 分列。`clock_domains.hardware`（H，硬件整刷新）和 `os_only`（O，仅 OS 时间）互斥。纯 H 用硬件时钟，混合时显示 FPS 统一用 OS 时间。`hardware_fps` 仅按同一可见段内、硬件时间和 ID 递增的 H 计算，排除 R。混合时只反映 H 采样覆盖。时钟无效时保留计数，证据不足留空。`cadence` 排除 R，有 U 或覆盖中断不报基础帧 FPS。1% Low 取最慢 1% 间隔均值的倒数，至少需 100 个间隔。`complete_sdk_groups` 只计同一 token 下阶段齐全的连续组。
- **输入延迟。** `reflex.json` 的 `software_probe` 跟踪 NVIDIA PCL 软件探针。按 Ticket 关联源端从消息队列取出探针、采帧、Marker 8 和硬件整刷新的 B，对已核验 G→B 的组另报首个 G 至 B。源端取消息缺证时对应分段留空。检查 `counts.linked`、拒绝原因和 DXGI 关联，未关联不能按零延迟计。该口径不含物理鼠标和面板响应时间。
- **离线比较。** [bridge_summary.py](bridge_summary.py) 接收 Steam 临时部署根目录（多次尝试时指定单次目录）、Xonotic 或合成源目录。给每轮唯一短标签，写入新文件。仅对同场景、候选、时长和时钟口径做单变量对照。CPU 以单个逻辑处理器满载为 100%，整卡功耗、频率和利用率含其他进程。
- **尺寸。** `route.width/height` 是源共享纹理，`output_width/height` 是 Carrier 应用交换链。`client_size` 统计合格可见帧的客户区尺寸、缺测和段内变化。这些尺寸均不能确定物理送显缓冲区大小。`processing_snapshots` 只列 DEV 活动的 Present SR、VSR 输入输出及其前后 NR 遍数，`accepted_total` 累计到查询时，不能按段分摊或证明 GPU 完成。
- **热切。** E 标识可见输出代次，命令发出至回读之间、隐藏交接和跨段帧均排除。段内仍可能有预热或排队尾帧。核对 `hot_settings[].runtime` 和同段显示回执，勿把设置回读当作整段生效。
- **内存。** `resources` 看采集窗口或热切段，`memory_trend` 从 DEV 逐次采样核对同一进程、会话和资源代际的全段变化。退出样本单列。检查覆盖时间、样本数、最大间隔和第 60 秒起至少两个有效样本的增量。关注 x86 地址空间最大空闲块、碎片率（‰）、两端 Commit、工作集与进程显存（MiB）。增长本身不能判定泄漏。

```powershell
python -B tools/game-test/bridge_summary.py --run A=tmp/cross-api/a --run B=tmp/cross-api/b --json tmp/cross-api/ab.json --markdown tmp/cross-api/ab.md
```

需要单独重算时用 `python -B tools/game-test/bridge_metrics.py <诊断.jsonl> --wire <原始.npm1>`，按 `capture.json` 指定 `--source-pid`、`--processor-pid`、`--generation`、`--session-qpc`、`--chain`、`--start-qpc` 和 `--end-qpc`。不传 `--output` 时写到标准输出。

定位 NR 长帧时，DEV 设置 `NRTelemetrySeconds=1`。`nr_cpu_peak` 记录窗口内最慢一次 NR 命令录制的起止纳秒、模型调用次数、累计和最长耗时（微秒）及最长调用区间。普通 Present 与 Carrier 经统一 SR 前端执行的 NR 都取本轮录制中的模型计时。按 QPC 和源帧核对 CPU 调用、GPU 完成和显示。`unavailable` 表示缺测。Carrier 引导日志分别看运动 `nr_motion`（`native/nvof/amd/neutral/unknown`）与深度 `nr_depth`（`native/temporal/plane/neutral`），不能由估算运动推断使用原生深度。

**驱动垂直同步对照。** 用 64 位 Python 运行 `carrier_capture.py --profiles <游戏EXE绝对路径> <CarrierEXE绝对路径>` 只读查询 NVIDIA DRS。[bridge_vsync.py](bridge_vsync.py) 的 `--preview --vsync on --image <EXE绝对路径>` 只读预检，可重复 `--image`，关闭用 `--vsync off`。改用 `--probe` 在未保存的会话中试设后丢弃。仅在另有驱动配置授权时去掉预检选项并追加 `--run <项目tmp下新目录> -- <测试命令及参数>`，创建并在命令结束后回收本轮临时配置，不修改全局或已有配置。若中断，核对 `vsync.json` 后用 `--recover --run <原目录>`。驱动策略和物理送显分别核验。

### Stray 示例

在仓库根目录运行。通常保持当前 Steam 会话，关闭正在游玩的 Stray；无需打开 Steam 属性、
预先改启动选项或直接启动游戏 EXE。先跑无启动的预检，确认实际 Steam 库、游戏路径、
候选哈希和采集脚本。

```powershell
./tools/game-test/run-steam-game.ps1 -Game stray -Scene window -Preflight
./tools/game-test/run-steam-game.ps1 -Game stray -Scene dead-city
```

- 参考图默认读取私有 `.local/game-test/stray-reference/`，也可传 `-ReferenceDirectory`。
  放同一布局下已确认的 `start-game.png`、`slot.png`、`continue.png`、`gameplay.png`；
  `dead-city` 对应玩家本地的死城 Slot 1。换语言、布局或存档后需要对应参考图；
  验识失败时停止导航，不靠盲按重试。项目不分发游戏截图或存档。
- `-CandidateDirectory` 可选，核对该候选与游戏实际安装的 add-on／候选自带 companion
  一致；省略时记录当前安装。包路径与游戏中已映射的模块路径分开取证。
- `-LaunchArgument @('-novsync')` 按本次测量条件可选；默认沿用当前设置。
  `-OutputRoot` 只接受本项目 D 盘 `tmp/` 下的输出路径。
- `-CaptureScript <path> -CaptureSeconds <10..360>` 自动启动同一受保护采集壳；
  脚本得到本轮目录，读取 `target.json`、`owned-process.json` 和 `capture-ready.json`，
  持续核对同一 PID、FILETIME、实际前台。采集成功时写同一 PID 的
  `capture-complete.json`（`completed: true`）并以 0 退出；两个条件同时满足才确认完成。
  功能是否执行、真实上屏、帧率／帧节奏均以实际采集和所选指标为准。
- Stray 默认优先已有真机读回的虚拟手柄。使用本机已配置的、与 4807 Stray /
  FFXV 05 实机一致的 XInput helper（私有 `.local/game-test/xinput-readback.exe`）
  及 `stray-reference-pad/` 菜单模板；可通过 `-ControllerPath` 和 `-ReferenceDirectory`
  显式指定。工具不安装 ViGEmBus，也不分发其驱动。进入下一画面前会核对同一
  XInput 槽的按下、松开和归中；进场后先结束本轮设备，再按原采集流程继续。
- 显式要求手柄（`-InputMode controller`）时，缺依赖在预检失败；auto 仅在手柄私有
  输入尚未配置时选已验证的键盘路线，结果会记录实际导航方式。已尝试连接但读回失败
  时当轮停止，不继续盲发按键。11 月 24 日 4807 已用 A 三次进死城并采集和退出；
  该局自动制图失败。原始导航／采集、后续离线图、迁入代码的软件回归分别记录。
- 物理手柄与虚拟手柄并存时，可用 `-ControllerPath` 显式指定已核定的两段式 helper。它在游戏还未启动时识别本次虚拟槽，
  然后只绑定本次游戏已确权的前台窗口并送键。默认 helper 和菜单验证保持原样。

墙内二档使用 `-Scene inside-wall-slot-2 -ReferenceDirectory <本地 D 盘参考图目录>`。目录提供同一场景与菜单布局实拍的
`slot2-title.png`、`slot2-left-focus.png`、`slot2-middle-focus.png`、`slot2-continue.png`、`slot2-actual-unpaused.png`。
预检核对唯一的 `Slot_2/Data.sav`、墙内 `ZoneName` 和原档 SHA-256。主菜单淡入时，需连续两帧匹配「开始游戏」，且该区域灰度均值、标准差的相对变化均不超过 5%，才按一次 A。虚拟手柄从左卡移到中卡，确认中卡的「继续」后加载。
同一前台窗口连续两次匹配墙内世界地标且无菜单提示后才放行，手柄保持连接至采集结束。
画面归一化至 1280×720 后，左侧地标识别区从 x=224 开始，与左上角 NR Nexus HUD 覆盖区（x=0–215）相隔 8 像素。
`scene.json` 记录档位、存档散列和窗口身份，`capture-review/` 保留导航实拍，可沿用 `camera_sweep.py`。
已在 Steam DX11 实机验证墙内二档自动进场、采集、退出和存档复核。

### 原生补帧画质参考帧（FG Quality）

[统一画质标准](../../tests/fg-quality.md)需要连续真实原帧。现有 Steam runner 的 `-NativeCaptureEncoding srgb|pq` 选择 [native_capture.py](native_capture.py) 并沿用受保护的进场、自动前台和退出路径。预检锁定实际已安装候选、采集程序和临时配置。runner 先备份原 ReShade.ini，再临时关闭 Nexus NR、独立补帧、Scene Feed、统一 DLSS SR、VSR 和监视器，退出后恢复原字节。历史采集仍按原回执中的旧引导开关核验。所选参考场景应关闭游戏或其他插件的帧生成及无关特效。编码选项仅声明本次实际 SDR 或 HDR 画面，不切换 Windows HDR 或游戏显示模式。

对需要彻底移除插件干扰的 Stray 原生画面（例如游戏 HUD），也可使用同一 Steam runner 的 `-NativeGameControl -CaptureScript <场景采集脚本> -CaptureSeconds <秒数>`，不与 `-NativeCaptureEncoding`、候选安装或外部 Add-on 同用。预检仅接受已验证的 Stray 死城/墙内存档与明确的采集入口；独立保护游戏目录已有的 ReShade `dxgi.dll`，在启动前暂时移除它，仅当本次真实游戏与采集器退出后恢复原文件及哈希。采集前检查游戏实际映射的系统 DXGI、无本地图形代理和 Add-on；`native-loaded-modules.json` 及旁置 `*-native-restored.json` 分别记录实际映射与恢复。该方式已在 Stray 两个存档取得原生 HUD 色帧；当前专用场景回调按原流程调用采样器，真实提示内容仍逐帧核对。

本采集器当前支持物理 **3840×2160 完整客户区、最多 37 帧/段**（两段为既有慢速、快速转镜），4 格式 RGBA8/BGRA8/RGB10A2/scRGB FP16；不裁图、不录音。实际可用帧必须经同局物理扫描关联及连续性核验，37 个采集槽并非 37 个必然有效真值。非 4K、窗口不符或保护状态异常时采集器返回具体失败，不能用于不了解实际尺寸的游戏。

从 D 盘仓库根目录 PowerShell 7 执行；使用已核定该游戏存档和输入方式的本地参考资料：

```powershell
$task = (New-Item -ItemType Directory -Path tmp/fg-quality-native-01).FullName
$env:TEMP = $env:TMP = $env:TMPDIR = $task
$py = (Resolve-Path .local/game-compare-venv/Scripts/python.exe).Path
./tools/game-test/build-native-frame-sequence.ps1
$reader = Join-Path $task 'read-vfg-etl.exe'
./tools/game-test/build-filtered-reader.ps1 -OutputPath $reader
# $refs/$pad 指向本机已验证的 Stray 墙内二档参考图、虚拟手柄。
$argsNative = @{
  Game='stray'; Scene='inside-wall-slot-2'; ReferenceDirectory=$refs
  ControllerPath=$pad; InputMode='controller'; LaunchArgument=@('-novsync')
  NativeCaptureEncoding='pq'; CaptureSeconds=125; OutputRoot=(Join-Path $task 'runs')
}
./tools/game-test/run-steam-game.ps1 @argsNative -Preflight
./tools/game-test/run-steam-game.ps1 @argsNative
# $run 为本次 RUN_DIRECTORY= 的完整路径，核对 result.json 和 guard-complete.json。
& $py -I -B tools/game-test/decode-native-quality.py --capture-receipt "$run/vfg-capture-receipt.json" --reader $reader --out "$task/decoded"
& $py -B tools/fg_quality_prepare.py --capture-receipt "$run/fast-native.json" --decoded "$task/decoded" --scene reference-fast --encoding pq --out "$task/reference-fast"
```

`capture-review/{slow,fast}` 暂存完整原始像素和逐帧 QPC CSV，最坏约 4.91 GB；后台 ETW 另有 192 MiB 上限。采集前核对磁盘余量。保留 `native-settings.json`、`acceptance.json`、各 `*-native.json`、`vfg-capture-receipt.json`、runner 保护回执及原始 ETL；离线解码读取同一 PID/HWND 的 DXGI、目标窗口提交序列和实际 SyncDPC，拒绝额外 Nexus/Intel 生成特征、跟踪丢失或歧义。解码后留取有效连续样本及来源哈希，方可按公共采集复核生命周期释放本轮已消费的重复资料。工具不依赖旧任务 tmp 脚本。

验收状态：原实现已在 RTX 5090 D 上两次 Stray 4K/120Hz 实测，原件已恢复。公共入口改造后实际 Stray 只读预检通过且原 INI 哈希保持一致；新 sampler 编译和 CPU 自检通过，备份→暂改→正常/异常恢复离线通过，原两局 ETL 公共解码与原 SyncDPC 及 DXGI 序列逐项一致，原有留出参考可重建为相同像素哈希。未为了迁移入口重复启动游戏。

## NVIDIA Alt+R PC 延迟取证

只读 Alt+R 的采集脚本应在已放行的采集轮次调用
`nvidia_pc_latency.capture(run, window, "alt-r-observed-0", spec=target.get("pc_latency_roi"))`，
不用全画幅截图接口。`phase` 可用 `initial`、`toggled` 或 `observed`；显示或切换 NVIDIA
叠加层仍由原用例处理。4K 横向布局的默认物理像素区域为 `[2420,28,3070,70]`（650×42）。
其它布局在本轮目标提供物理客户区尺寸、DPI 和左／上／右／下坐标，例如
`{"pc_latency_roi":{"client_size":[3840,2160],"dpi":96,"box":[2420,28,3070,70]}}`。
所选区域应包含完整标签、数值、单位；中文界面显示短标签「延迟」时，也保留相邻的 NVIDIA FG OVR。
尺寸或指定 DPI 对不上时，只写明原因的回执，不截图。

每样本只保留 `capture-review/alt-r-*.png` 的原尺寸无损小图和配对 JSON（运行 ID、QPC 起止、
实际窗口与采集区域、图像哈希）。优先直接拷贝区域；回退至 Pillow 时也只在内存裁剪。
运行结束后按公共采集流程复核和结案。NR 画质、游戏场景等原有全图证据照常采集。

需要读数时，复用 [WinRT OCR](build-ocr.ps1) 生成的本地工具：

```powershell
python -B tools/game-test/nvidia_pc_latency.py <运行目录> --ocr <本地 OCR.exe>
```

输出按阶段给出可读样本数、PC 延迟中位数及每份回执；找不到有效标签或单位、显示 N/A、布局不符时留空。
这是 NVIDIA 叠加层的「PC 延迟」，和 ETW 按输入／扫屏重建的 PCL 分开记录。

### FrameView 官方桌面：管理员窗口与采集目录

[frameview-output.ps1](frameview-output.ps1) 专供 **已提升权限的 NVIDIA FrameView 桌面客户端**。只在游戏/基准未运行时切换目录，游戏与采集 runner 保持普通权限；不要停止 FrameView SDK 服务，也不要关 UAC。已有 NVIDIA 叠加层和 ETW 归约不会生成桌面版的官方逐帧 CSV。

在可信的 64 位 PowerShell 7 中执行。先在项目 `tmp/` 建好两个独立的空目录，分别用于本轮状态与官方输出。先核实客户端空闲；PID 和创建时间从本轮实际客户端取得，无需填历史值：

```powershell
$p = Get-Process -Name FrameView_x64 -ErrorAction Stop
$session = (Resolve-Path .\tmp\my-fv-session).Path
$out = (Resolve-Path .\tmp\my-fv-csv).Path
.\tools\game-test\frameview-output.ps1 -Action Prepare -SessionDirectory $session -OutputDirectory $out -ClientPid $p.Id -ClientCreated ($p.StartTime.ToFileTimeUtc()) -IdleConfirmed
# 游戏与采集全部退出后，原样使用同一个 session 恢复。
.\tools\game-test\frameview-output.ps1 -Action Restore -SessionDirectory $session -IdleConfirmed
```

普通权限发起时，工具以系统标准 `RunAs` 启动已签名的 PowerShell 7。验证 NVIDIA 签名和窗口身份，以 WindowPattern 正常关闭桌面 GUI，备份原 INI，仅切换输出目录，再正常启动并独立读回 GUI 与 INI。Prepare 最小化新 GUI，并确认实际前台已是普通进程；仅 `ready.json` 成功才交给游戏 runner，runner 仍须自己核对目标游戏和前台。采集结果以该次 D 盘新增的官方逐帧 CSV、目标游戏 PID、有效指标为准。

Restore 只操作本轮重新启动的 PID/创建时间，按原备份、应用时快照和当前文件恢复目录及已知的退出写回（`OverlayBlackBackground`），保留其他设置的新改动；无法区分的冲突保留关闭前后两份快照并报错。核对 `restored.json` 和实际原目录；失败时查会话目录里的错误回执，不要覆盖整份旧 INI。离线测试：`pwsh -NoProfile -File tools/game-test/test-frameview-output.ps1`。原流程已在 W3 实机核实最小化后仍生成官方逐帧 CSV 与 Summary；本通用入口的完整实机恢复待验。

### Reflex / PCL 同窗归约

[reflex_timing.py](reflex_timing.py) 在离线分析时调用 `analyze(frames, events, pcl, periods, hz, multiplier=3)`，省略倍率可按每组实际张数统计。先按采集回执核对同一 ETL、PID、HWND、QPC 频率与无丢事件。传入按目标窗口和提交序号唯一关联的 `frames`（`tid/native/dxgi_start/dxgi_end/swapchain/screen_corrected/screen_basis`），Nexus 和 NVIDIA PCL 完整解码的 `events`、`pcl`（`pid/tid/qpc/name/properties`），以及 `name/start/end` 表示的左闭右开 QPC 窗口。校正依据为 `sync_dpc` 或 `nvidia_flip_request`，不以原始 MMIO 时间代替缺失值。运行 `python -B tools/game-test/test_reflex_timing.py` 验证合成样本。

`unbatched_oob` 单列有 11/12 却缺 Marker 22 的 FrameID。按最早可见 OOB 记录归窗，完整组从 Marker 9 开始。`incomplete` 表示 9→11/12→10 边界或线程不完整，`unmatched` 表示无法唯一核对物理提交。传入同 PID 的原始 DXGI Present 42/43 事件后，逐对确认同线程、同交换链及 S_OK 后记为 `submitted`，所有提交均匹配校正送显才记为 `displayed`。仅有唯一成功主机回执时才比较 `submitted` 和 `reported`，前者较少则 `short=true`。此类组不推断 B/I，不进入 `groups` 或 `samples`。窗口 `unbatched_oob_tokens` 列出 ID，并令 `base` 节奏留空。`group_coverage_complete` 要求存在 Marker 22、每批完整匹配且无缺口。

`periods` 按窗口名给出统计。每个 Marker 22 批次须有同线程同 FrameID 的 11/12 对，各自夹住唯一 DXGI 提交并逐相确认校正显示时间。按 Marker 8 划窗。单发送者下，前次回传至本次之间只有一个 PCLStatsInput 且能关联同帧后续批次时计入 `linked`。按实际倍率查看 `input_to_outputs`，`input_to_base` 以 Streamline 组末为基础帧位置。`groups/samples/rejected` 分别保留帧组、有效样本和排除原因。输入事件是 PCL 软件探针，标记区间反映调用点，是否包含实际游戏模拟需独立验证。帧组时序不能确认像素内容、面板发光或鼠标响应。

游戏和 Nexus 同时运行 PCL 时，`inputs` 和 `pings` 包括双方。只有一方按窗口消息 `MsgId` 发送、另一方按线程 `IdThread` 发送，且 DEV 记录能逐次确认私有通知取走、同代同源回送和主机成功交付，才将私有样本计入 `linked`。这类 `samples` 另有目标线程 `ping_thread` 和窗口取走时刻 `removed_qpc`。游戏回送、缺少回执或无法区分来源的探针不计入。两个时钟各有自己的模拟起点，跨来源比较需先核清帧归属。

在这些已核实的双路样本中，`intervening_game_inputs` 统计私有发送之后、私有 Marker 8 之前的游戏 `MsgId` 发送次数。恰有一次时，`game_input_delta_ms` 给出游戏发送比私有发送晚多少毫秒，其余情况为 `null`。这两项只描述发送时序，不能据此确认 FrameView 的配对方式，也不改变 `input_qpc` 或延迟统计。

`base` 和 `display` 分别按 Marker 22 和原生 Present 归窗，以校正显示间隔计算帧率和 1% Low（最慢 1% 间隔均值的倒数）。缺失、重复或倒序时该窗口对应节奏留空。毫秒分布给出样本数、均值、中位数和最近秩 P95/P99，缺测值为 `null`。

DEV 的 `NRNexusXeFGGpu` 提供者还可核对下列输入事件。采集方式与下文 Streamline 阶段计时相同。普通构建不需要开启这些事件。

- `StreamlineWindowInput` 记录窗口线程已取走的消息。`Message=0` 时，非零 `Token` 标识调度唤醒，非零 `PingThread` 标识窗口已取走从私有 PCL 线程转来的通知。`PollBeginQpc` 是这次处理在锁内检查等待条件前的 QPC，事件时间是处理结束时刻，差值包含等待与少量记账开销。`SubmittedOnRemove` 和 `Submitted` 分别是进入和离开这次处理时已开始提交的最大源序号。255 和 256 分别是原始输入通知和按键按下消息，不记录键值或鼠标数据。直接由窗口接收时，`Message` 非零且等于 `PingId` 才是 PCL 探针。`Started / Completed / Submitted` 是生产者的源序号，分别对应提前开始等待、分离线程成功唤醒并标记、开始提交。`Trial` 是最近探测的源，`Lead` 为 0 未定、1 独立完成等待、2 独立提交、3 未见进展或 4 仅观察到下一次等待开始。`MotionVotes` 的 +2／−2 表示两次动作的运动矢量或相邻基础画面的颜色变化分别支持后一帧／首个可用帧，单次或无结论时沿用生产者的进度判断。
- `StreamlineInputMotion` 记录已完成回读的运动幅度，按 `Epoch`、输入源 `Pair` 和源序号 `Sequence` 区分两张候选画面。单次输入比较 `Pair`、`Pair+1`。连续输入结束后，以末次输入为 `Pair`，比较 `Pair+1`、`Pair+2`。`LastInput` 表示最近输入可对应的最早源，`Metric=0` 时 `Magnitude` 是半精度归一化运动幅度的原始位，`Metric=1` 时是统一到 10 位范围的 RGB 差值，均为采样区域的中位数。`GuideValid` 表示同一源是否另有可用的运动矢量，`GuideMagnitude` 使用与 `Metric=0` 相同的单位。直接模型在两次 RGB 差值均小于 16 且同源引导均有效时才改用这一对引导，`Metric` 仍描述主采样。`MotionVotes` 为处理该次回读后的值。该事件不包含原始图像或输入载荷。
- 以相同 `Epoch` 及 `PingSource` 对应 `StreamlineLatencyPing.Sequence`，确认 `Result=0` 后，再按 `Token` 核对 PCL 的 Marker 8 和呈现批次。不要从窗口通知或运动采样推断哪些像素已经响应输入。

### Streamline 分相画面取证（DEV）

DEV 采集启用现有 `NRNexusXeFGGpu` ETW provider（Verbose）后，`FrayxelSourceBatch` 每个实际录制帧组报告源编号、请求插帧数、SDK 状态、输出掩码及前后真实帧 ID。零输出表示只更新历史。用 `Epoch/Sequence` 对接对应 `StandaloneXeFGStreamline`，再按同一物理输出核对驱动与显示事件；SDK 掩码仅描述已录制的图像。
- 同一 DEV provider 的 `FrayxelWindowPrepare` 记录输出会话收到的原帧、生产 fence、准入结果及是否排入真实消费，`FrayxelWindowDisable` 明确区分前端主动禁用和 SDK 自身失败。 SDK 返回错误时，`FrayxelSourceBatch.SdkError` 保留上游的真实报错及该批次的输入尺寸、格式和命令列表类型。 该 SDK 会话的首次采集失败还会发出 `FrayxelDeviceFace`，分别核对创建队列、评价列表、输入及输出的 GetDevice、IUnknown 和适配器 LUID。

DEV `status.state.streamline` 仅报告当前独立 DXGI 输出的新鲜回执，`submitted_multiplier` 为最近完整的驱动异步提交组倍率，`sdk_group_multiplier` 为 SDK 当组回报（1 为仅基础帧，未确认为 null）。F11 优先显示提交组，在提示中区分来源。DEV 事件 `StandaloneXeFGStreamline` 的 `SubmittedToken` 和 `SubmittedMultiplier` 指向前一组，游戏原生输出用 `NativeGameMfgSubmission` 的同名字段。计数为 0 表示本次无可用样本。`dynamic` 包括驱动动态模式，`driver_dynamic` 来自设备的动态控制状态（查询不可用时为 null），`startup_maximum` 记录私有插件启动时读取的 Nexus 上限（0 表示未提供），`reflex_limit_us` 为应用的 Reflex 间隔（可能沿用游戏设置），`reflex_limit_refused` 标明附加限制被拒绝。`tensor_requested` 表示请求 XeSS-FG 的 Tensor Core 加速，`tensor_active` 仅在同组记录到内核启动且 SDK 确认生成输出时为真。游戏侧的 `state.output_framerate.sdk_group_multiplier` 单独来自当前输出的 Streamline 状态，只有一次查询间隔覆盖单个已知基础帧时才显示组倍率。两者均不替代帧率窗口内的 `observed_multiplier`，实际送显仍须核对 ETW。

[phase_capture.py](phase_capture.py) 供受保护的 CaptureScript 在独立画质时段调用。先按上文核实 DEV 候选、场景、前台窗口及设置，在封存目标前写入 `phase_capture.sha256`（该模块的 SHA-256）和 `phase_capture.steps`。每步指定唯一的 `name`、`phase_frames`（1–12 个源帧组），可同时指定 `phase_x`、`phase_y`，默认截取中心 192×96 区域。`continuous=true` 为连续慢转，省略或为 `false` 时急转。仅限《女鬼桥》DX11／DX12 和《迷失》已验证进档的 3840×2160 客户区。采集会转镜、增加 GPU 拷贝和管道传输，避开性能和延迟对比时段。

在已有 `vfg_capture.trace` 中传入 `providers_text=scene_feed_performance.PROVIDERS`，同时采集 PCL 批次和显示标记。仅使用默认提供者时可以回读区域图像，但缺少逐组显示关联。创建受管理的 `capture-review/`，每步由外层脚本设置并稳定后执行下列调用。`out` 为本次 runner 输出目录，`settings` 为需逐项匹配 DEV 当前值的非空设置字典。外层继续负责跟踪、采集完成回执、退出和恢复。

```python
periods.append(phase_capture.capture_phases(out, __file__, step, settings))
runner.dump(out / "periods.json", periods)
```

客户端通过 `dlss_mfg_phase_probe` 发送同一 `capture_id` 的 `arm`、`status`、`read` 和 `cancel`。从 `recording` 到 `draining` 后，只有每次相关命令录制均有一次有效提交并完成，才进入 `ready`。按平面编号和 24 KiB 对齐的字节偏移读取，结束后确认释放。失焦、超时、未退役或身份变化按采集失败处理。不要启用管道原文日志。每步的 `<name>_phases.json` 保存身份、时序、输入、阶段和哈希，像素只写入 `capture-review/<name>_phases/planes.raw`，随本次复核收尾。

保护恢复完成后、释放原图前调用 [phase_report.py](phase_report.py) 的 `analyze(out, events, timing, etl_sha256=..., periods_sha256=...)`。传入已核对无丢事件、同一 PID 和目标交换链的上文 `events`、不限制倍率的 `reflex_timing.analyze` 返回值，以及解码时记录的 ETL 和 `periods.json` 哈希。依赖 NumPy，可选 `preview(name, image)` 回调接收 Pillow 内存拼图。ETW 开始与停止可能超出采集时间。报告用 `excluded_events`、`excluded_groups` 记录时间窗外的同进程事件和不完整落在窗口内的显示组。按同代连续源序号比较前一基础帧、各插帧、当前基础帧。`repeats_previous` 和 `repeats_current` 列出区域 RGB 完全重复的时相，忽略 Alpha。静止区域本身可能相同。`exact_group` 核对唯一的源、Token、请求、记录掩码和实际送显张数，不能证明合成前 ROI 等于面板最终像素。

按[读取器构建步骤](build-filtered-reader.ps1)生成过滤读取器，用同一份 ETL、目标 PID 和新 XML 路径调用。核对原件哈希和单交换链后，可在分相报告附上实际资源记录。

~~~python
trace = fg_timing.read_vfg_trace(xml_path, receipt["pid"], include_scene=True)
phase_report.attach_guides(report, trace, receipt)
~~~

其中 receipt 是完成保护恢复的 vfg-capture-receipt.json。每组 guide_events 保留各 Pass 的模型求值、拷贝和 XeSS-FG 输入，可比对绑定、Fence、颜色和完成状态。DX11 NR 事件包含物理输出与源帧身份，能将相应 SceneConsumer 记录放入 scene_consumers。其他路径可直接读取 trace["scene_events"]。相同帧的多次读取消费记录各自保留。缺少关联时列表为空，不改变送显和区域比较结果。旧版本记录里的 NativeMotion 为假也可能表示使用了重建运动。

原型已在《女鬼桥》DX12 的 DLSS-G、XeSS-FG、NVIDIA VFG 固定及动态倍率下完成慢转和急转实机采集。公共脚本已在同一 DX12 场景用双 Pass NVIDIA VFG 复核固定 3× 和动态 4×。另在《迷失》DX11 的 4K 场景复核 XeSS-FG 经 Streamline 固定 2×，慢转和急转各 5 组有对应的送显记录。运行 `python -B tools/game-test/test_phase_probe.py` 检查替身采集、异常退出和分组归约。

## 通用大转镜采集

《女鬼桥》DX11 和 DX12 的 `continue` 均须在同一窗口确认实际 API 与存档检查点。指定采集脚本时，即使未启用 FSR 2，`scene.json` 也会分别记录本次 Present 日志中的 `api` 和启动参数指定的 `expected_api`。转镜采集要求实测 API 与目标一致。已进入自带验收脚本核准的世界场景时，可直接用 `-CaptureScript tools/game-test/camera_sweep.py`。例如：

```powershell
./tools/game-test/run-steam-game.ps1 -Game stray -Scene dead-city -CaptureScript tools/game-test/camera_sweep.py -CaptureSeconds 15
```

同一前台窗口内采集起始、三次 +180 鼠标增量后的转镜、三次 -180 反转后三张图，同时记录每次输入的 QPC。沿用巫师3已实际采集过的相对移动序列；此通用版已做软件验证，首次跟随场景实机待验。目录只保留三张检查图和回执；该工具不启动 ETW、不报告帧率或显示延迟。窗口／标题场景拒绝发移动。

## Scene Feed 采集（DEV）

[scene_feed_capture.py](scene_feed_capture.py) 复用受保护的游戏进场、采集和恢复流程。可用模式随游戏和场景变化。先按上文核对 DEV 候选、游戏配置、参考图和存档。默认沿用现有画质、NR 和超分设置。

用已核验的 Python 生成计划。下例在同一受保护窗口内分别录制静止与持续转镜，`prepare` 只返回绑定计划内容的输出目录。先执行预检，核对后去掉 `-Preflight` 运行。

```powershell
$script = 'tools/game-test/scene_feed_capture.py'
$out = & $pythonPath -B $script prepare --mode dx11 --samples static turn --frames 8 --output-root tmp/scene-feed/stray
if ($LASTEXITCODE -ne 0) { throw 'Scene Feed plan failed' }
./tools/game-test/run-steam-game.ps1 -Game stray -Scene dead-city -CandidateDirectory build/dev-control/Release -CaptureScript $script -OutputRoot $out -CaptureSeconds 40 -Preflight
```

| 模式 | 用途与条件 |
| --- | --- |
| `--mode census` | 在 Stray、《女鬼桥》DX11／DX12、《巫师 3》或 RE4 DX12 的 `checkpoint` 普查同帧资源与 Pass。每段取 3 的倍数，3–48 帧。默认 3 帧用于核对采集，运动分析建议连续转镜 27 帧。RE4 将计划目录传给 `re4_deploy.ps1 -DevControl -Scene checkpoint -CapturePlan $out`，沿用其候选核验与 Mod 隔离。 |
| `--mode dx11` | 调用 [Client.scene_feed](../dev_control.py) 的 `arm`、`status` 与 `read`。每次 1–32 帧，默认 8 帧。`--shader` 接收十进制或 `0x` 开头的 CRC32，默认 0 自动选择。`--crop-width` 和 `--crop-height` 默认 1280×720，同时传 0 取全帧。 |
| `--mode dx11 --sparse-guides` | 在原 DX11 录制期间启用 DEV 稀疏运动采样，同时保留性能采集的送显事件，用同一进程的引擎输入、消费者和围栏回执关联真实输出。逐像素对照使用同栅格的解码和导引，裁切范围须包含下述采样区。 |
| `--mode replay` | 《女鬼桥》DX12 用 `-Game bridge-curse-dx12 -Scene continue -ReferenceDirectory $refs`，按需加 `-BridgeCurseFsr2`。复用 `Client.upscaled_replay_capture`，需已配置两个 1:1 Upscaled Pass、原生运动与 jitter，物理面至多 1920×1080。每次 24–48 帧，默认 24 帧，详见[回放条件](../offline/README.md#时域稳定逐-pass链尾-ab)。 |
| `--mode read` | DX11、DX12 默认只读 `scene_feed.outputs`，对比每段开始和结束时的来源、选择与消费状态，不保存逐帧原件。 |

**DX11 游戏图层与 HDR。** 使用 DEV 和已有 `--mode read --measure` 入口。采集教程等实际有 UI 的场景，正常退出后用 [build-filtered-reader.ps1](build-filtered-reader.ps1) 构建的当前读器读取 ETL。调用 `fg_timing.read_vfg_trace(..., include_scene=True)` 查看以下事件。

- `SceneLayerDx11Take` 按应用缓冲及其实际绘制顺序记录绑定、绘制、复制、清屏、原生 RTV、首次叠加前保存及最终 `BeforeUi`。观察重定向时对照 `ApplicationColor`、`FirstTarget` 和 `SaveTarget`。`ProxySaved` 表示已保存重定向的原图，`ProxyInput` 是显示转换实际读取的资源，`ProxyRendered` 表示已用当前显示着色器绘制无 HUD 候选。`OffscreenClean` 表示离屏图层已随末次复制或绘制送至私有输出。使用下游探测和 SDK 标签核实实际消费。地址可能循环使用，不能单独作为帧号。
  - `Opaque1`、`Opaque2` 仅在 DEV 采集时记录前两次不透明绘制的真实目标、几何和着色器，以及已有图像读取所见的前四个大纹理槽。`inspected=0` 表示该绘制未进入读取，`reflected=0` 时槽位只说明绑定。`accepted` 记录颜色格式判定，`tracked` 指生产跟踪器已认识该资源。
  - 多图合成时，`candidate` 表示在跟踪该输入，`clear/transparent/black` 描述本轮整图清除及其 alpha 与 RGB。`laid/solid/filled` 分别记录平面叠加、使用深度的绘制和整图覆盖。`score` 是合成时的评分，`joined` 是识别出的独立界面资源。结合 `OffscreenClean`、`BeforeUi` 和同帧 SDK 资源确认从重绘到消费的实际结果。
- `SceneLayerDx12Take` 记录同一代次和基础帧的实际候选与提交。`Origin` 取 0 无独立候选、1 直接背缓、2 离屏原图、3 末次绘制重放、4 独立界面重绘。`Quiet` 记录完整无叠加帧。`Submitted` 指提交探测命令，`Handoff` 才表示已发布图层纹理。未提交时不沿用上次探测原因。
  - `LastWrite` 和 `InputWrite` 对应实际提交的最后一次输出写入和所选输入的写入。`read=gathered` 表示完成绑定收集，需结合 `reflected/declaresReads/reads/pictures` 判断能否解析、声明读区间、读取纹理及入选图像。未能解析时，零条记录不能推断游戏没有读取图像。每次最多列出四张图的采样视图。`TrackedInputs` 列出已有跟踪槽位中的资源格式、本帧计分前的分数和清除、叠加情况。
  - `Route` 区分无对应提交、当前列表、合并输入前缀、保留直接快照和其他队列（`none/list/display/direct/foreign`）。比对 `Queue/PriorQueue`、`Local*`、`Prior*` 和合并后结果定位跨列表交付。`selection=transform` 表示需要显示转换，`redraw=recorded` 仅说明命令已录制。
- `StandaloneFsrGenerate` 在 FSR 插帧回调记录实际调度结果。用 `Frontend/Epoch/Sequence/ColorVersion` 关联源帧，按 `BackendSequence` 对齐后端。`SourceHudless` 是转换前图层，`Hudless` 是后端使用的图层，零值表示未提供。对照 `Base`、三种格式、`ColorSpace`、`TransferFunction`、`Transformed` 和 `SeparateGui` 判断交付方式。`SdkResult=0` 表示调度成功，GPU 完成与送显另查。
- `SceneLayerStagedProbe` 记录跨设备候选纹理、实际格式、检测原因和交付目标。按对应代次、序号和资源继续核对 `StandaloneXeFGGuideSource` 的颜色变化及可用图层，再核对 `StandaloneXeFGGuideAccepted` 的输入、实际标签、格式和输出色彩空间。未提供色彩空间时为 `UINT32_MAX`。采集、识别、SDK 接受和物理送显分别统计。
- `StandaloneXeFGIngressPrepare` 中的 `HudlessConverted` 表示输入队列已将 scRGB 无 HUD 原图直接转为私有 PQ 快照。按同一进程的 `Epoch/Sequence/PresentId` 和资源对应 `HudlessSource`、`HudlessSnapshot` 与后续 SDK 标签。转换失败或仅有复制时，继续查提交和标签结果。
- `SceneMotionReading` 记录运动读法的开始、直接采用、当前画面确认及失效。按同一 PID、`StartQpc/Layout/Format` 关联，用 `ObservedQpc - StartQpc` 除以 QPC 频率计算该候选的实际复验时间。对照 `Hint`（`none/engine/stream/config/database/local`）、`Turned`、`Expected/Best`、`Pairs/Skipped` 与 `FlipKnown`。`direct` 表示直接采用，可独立出现，不能据此计入图像审核通过数。比较冷暖启动时先记录受保护的游戏配置，冷启动不带 `[SceneFeed] LearnedMotion`，暖启动沿用上次真实写出的值。核实进程已更换，启动后使用同一场景与转镜。运行中也会更新配置缓存，单条 `config` 记录不能证明跨启动命中。无 GPU 审核需求的原生调用无需产生这些事件。
- `SceneCameraOwners11` 按 `Observer` 记录 DX11 源端的相机观察。独立 Bridge 需读取游戏 PID。每 61 个活跃窗口或 `Alone` 变化时上报，`WindowFrames` 为本次跨度，`Resources/MappedResources` 为窗口内不同候选数及其中映射过的数量，`GpuCopies/GpuBytes` 为实际录制的复制数及字节。用 `KnownBytes/Owners/Alone` 查看已知分配尺寸、来源数及收窄状态，`Misses/Turns/Recoveries` 对应未找到的窗口、轮询与恢复。`Skipped` 统计去重前被跳过的请求，不能直接换算为节省的 GPU 复制或耗时。

**稀疏运动的实际消费。** 使用带 NumPy 的项目 Python，先用 [build-filtered-reader.ps1](build-filtered-reader.ps1) 构建当前读器。在已核对的 Stray 4K 同尺寸、墙内第二存档上，可用以下计划配合上面的受保护入口和 `-Scene inside-wall-slot-2`。保留要验证的实际设置，例如游戏内统一 SR、Present 单 Pass NR、独立 XeSS-FG。选项仅启用观测，采集按原流程正常退出并恢复后再归约。

```powershell
$out = & $pythonPath -B $script prepare --mode dx11 --sparse-guides --shader 0x3DE48FAE --samples static turn --frames 3 --crop-width 512 --crop-height 1024 --output-root tmp/scene-feed/sparse
# 完成受保护采集后，$runDirectory 指向含 scene-feed.json 的本轮目录。
& $pythonPath -B tools/game-test/scene_sparse_guides.py $runDirectory
```

查看 `scene-sparse-guides.json`。源帧的 [decoded](../scene-feed/README.md) 记录 t3 对应区域的 RG16F 运动和 R8 掩码，2 为游戏写入，1 为相机重投影，0 为未提供。原 RGBA16_UNORM 的 R=0 是空洞，RG=(32767,32767) 是已写零。整个裁切区的统计与 SDK 小块分开核对。DEV 以实际导引宽度的中心为横轴、实际高度的 2/3 为下沿取 64×16 像素（3840×2160 对应左上角 1888,1424），在实际队列围栏完成后读取导入运动、掩码、归一化结果及 XeSS-FG 标记。按 PID、帧号、资源及相应代次和围栏关联。场景输出代次与导引代次分别核对。以记录中的实际区域为准，标记深度的范围来自完成的 R16F 回读。

- `sr` 为该 Pass 的真实 NGX 评估及 M/D 绑定，`consumers` 记录实际交付来源。`transfers[].nr` 区分模型接受与桥回写。`fg` 是 SDK 资源接受，`tag_sample` 是同一标记批次围栏完成后的像素。
- 源运动分辨率低于输出时，`scaled_ingress` 按生产着色器的像素中心映射，将源运动及掩码与同一导引围栏对应的 XeSS-FG 入口回读比对。只有 NR 绑定同一运动资源时才关联其回写。`changed_supplied_at_ingress` 统计已覆盖位置出现差异的输出像素，`unique_source_pixels` 单列对应的源像素数。此时没有单独的导入及归一化回读，`normalized` 保持为空。
- `counts` 分开记录已写零、相机补全和剩余空洞。`changed_import`、`changed_mask`、`changed_supplied` 分别统计导入、掩码及已覆盖像素在归一化时的变化。`examples` 保留实际坐标与向量。前景扩张可能改变 XeSS-FG 最终标记值，`tagged_unchanged` 按来源列出仍一致的像素。缺失项留空或给出原因，不能从计数推断物理送显、模型内部计算或主观质量。离线验证运行 [test_scene_sparse_guides.py](test_scene_sparse_guides.py)。

用 `Client.scene_feed("read")` 查询场景数据识别和消费情况。以下计数跨多个基础帧累计，比较同一进程内两次读数的差，并核对输出代次、序列和 `recent`。

`database` 记录本进程的游戏、API、路径、离线版本、待下次启动生效的版本及读写状态。用 `fields` 中的 `layout`、`route`、`field` 和 `method` 区分查到的读法，`source`、`state`、`score` 和 `missing` 分别反映证据来源、学习阶段、工程分和持续缺项信号。版本 0 表示没有载入共享快照，本地仍可学习。表内可能包括本次会话之前见过的布局，当前帧实用的资源需对照 `outputs` 和对应消费者回执。

| 字段 | 如何判断 |
| --- | --- |
| `requested`、`outputs[].demand` | `NRSceneFeed` 默认开启，`NRUnifiedDLSSSR` 控制统一超分，`NRDLSSSRMode` 是模式请求（整数 0–7）。`NRHookPoint` 和 `NRPass2Stage` 到 `NRPass4Stage` 保留请求的执行位置。`nr`、`sr`、`fg` 分别声明当前输出的场景输入需求。`allow_estimation`、`prefer_estimated_motion` 分别表示允许估算和 DEV 对照优先估算运动。`sr_at_present` 表示 Present 阶段，兼容字段 `sr_requires_flow` 仅在该阶段 SR 确实需要补估运动时为真。`NRPresentGuides` 只用于旧配置往返。 |
| `comparison` | DEV 进程内的运动来源对照。用 `Client.scene_feed('compare', source='estimated')` 请求估算，也可传 `'native'` 或 `'auto'`。核对回复 `ok` 和 `scene_feed.comparison`，再用 `read` 独立复核。该字段不写入配置，所选来源与实际交付分开核实。 |
| `dx12.scene_depth` | 进程内的 DX12 场景深度计数，覆盖直接绘制和同一 Direct 命令列表内经一次整图复制送达的颜色。`armed` 记录武装下一帧，`closed` 记录符合条件的游戏命令列表，`registered` 是读回登记量，其中 `reused` 复用了已退役的快照资源。`forwarded` 记录队列实际提交并取得 fence 的数量。`rejected_pending` 指读取时尚未完成，`rejected_content` 指采样未证实真实场景内容。`confirmed` 已核对当帧视角、资源与内容，`delivered` 已交给共享引导。具体 NR／SR／FG 消费仍看 `outputs` 的同帧回执。 |
| `dx12.sr.windows[].ordinary_depth` | 使用 `--sr-status` 并对照同一输出代次。普通 Present 上 `attempts` 为进入按需检查的次数，`admitted` 通过观察准入，`active` 续持观察，`armed` 为下一帧挂载，`confirmed` 确认当前快照。`owner`、`misses` 和 `pause` 是此刻状态。`last_unarmed` 保留上次未挂载的帧、视图数、提示选择与钩子状态，空值表示缺少同帧证据。`status` 对应 `CaptureStatus`（0 无帧，1 无深度绘制，2 歧义，3 不完整，4 抖动未知，5 待验证，6 就绪）。 |
| `ordinary_depth.last_unarmed.submission` | 单次未挂载窗口内的提交记录。`first_failure` 是首个拒绝的原生提交，`unmapped`、`open`、`wrong_device`、`incomplete` 和 `unordered` 分别指未登记、未闭合、异设备、录制不完整和提交失序。`known` 仅计可重放列表。`host_flush=true` 表示该线程至少刷新过一次已识别的宿主即时列表。连续刷新仍按原规则校验，保留一次系统 DXGI 资格，其他提交会消耗该资格。`dxgi_calls` 计系统 DXGI 进入次数，`ignored_dxgi` 计符合条件的系统私有列表。`depth_draws` 包含失效后仍观察到的绘制，不能当作有效深度或实际消费。 |
| `submission.first_unmapped` 与 `turn_end` | 同一观察区间内，前者定位首个未登记列表所在的调用和批内 `index`，后者定位消耗 DXGI 单次资格的调用。`call` 和 `index` 从 1 开始，`count` 为原始批大小。`pending` 为调用前仍有资格，`dxgi` 只核对直接调用地址属于系统 DXGI，`same_thread` 对照区间发起线程，`single` 为完整有序转发的单列表，`host` 指该单列表匹配宿主即时列表。`turn_end.neutral` 为其中已标记不影响相机而跳过的列表数。空值表示无对应证据。 |
| `ordinary_depth.last_unarmed.depth_views` | `scope=matched` 记录真正通过视图匹配的首个表面和触发歧义的第二个表面，`draw_states` 计重放绘制状态，`same_resource` 表示二者是否引用同一资源。`scope=observed` 只取区间首尾直接绘制样本，可能发生在提交证据失效后。`format` 和 `resource_format` 分别是绑定时的 DSV 与资源格式编号，`allocation` 为资源尺寸，`viewport` 为 x、y、宽、高。缺少描述时省略；均不证明深度已读取或被模型使用。 |
| `ordinary_depth.last_armed` | `--sr-status` 下最近已封帧的观察请求，按窗口代次、`epoch` 和 `sequence` 去重，缺少同帧证据时不更新。`rtvs` 依次计受观察 D 绑定 0、1、2、至少 3 个颜色目标的次数。`unmatched_size` 含无法核验尺寸的绑定，`paired_clears` 为与原生清除配对的整幅 0/1 清除次数。`draws`、`qualified` 和 `first_draw_reject` 记录该 D 的原生绘制次数、通过绘制检查的次数和首次拒绝条件。 |
| `last_unarmed.impact`、`last_armed.impact` | 同一 `--sr-status` 回执中，`foreign_unproven` 表示外部提交无法核实。`indirect` 复用选定视图的间接命令检查，`depth` 指同深度资源，`unknown` 指未识别资源，`both` 指两者都有，`none` 指均未影响，空值表示未进行此项检查。命令可能是间接计算，不能据此断定写深度。已挂载时 `same_surface` 表示当帧选定表面与挂载目标是否匹配。 |
| `last_armed.queue` | 仅汇总本次挂载目标在同队列重放的已观察列表。`lists` 是列表次数，`unobserved` 另计未知或缺少本次录制身份的列表。`clears`、`draws`、`transitions` 分别计配对的整幅 0/1 清除、非空原生直接绘制和涉及深度平面 0 的传统转换。`last_lists` 按以上顺序给出各自最后一次所在的列表序号，从 1 起，0 表示未观察。`last_clear` 为末次清除值，`last_after` 与 `last_flags` 为末次转换声明的状态和标志，均在有对应事件时提供。`color`、`backbuffer` 计绘制时能解析出主颜色和该颜色属于登记输出的次数。以上观察不判断实际写入、最终可读状态或消费。 |
| `last_armed.tail` | 同队列按提交顺序汇总最后一次清除、覆盖或状态失效之后的证据。`draws` 计匹配视区的非空直接绘制，`directions` 为本段清除与写深度比较方向的位掩码（1 正向，2 反向，3 冲突，0 本段未知）。`written` 记录写入管线或转换前深度写状态，`state` 存在时为最后已知的深度平面状态。`foreign_depth` 表示已观察到异队列涉及目标 D 或提交无法核实。 |
| `last_armed` 的录制与交付 | `closed` 计涉及目标 D 的录制关闭检查次数。`invalid`、`transitioned`、`direct`、`copied` 分别计已有失效或待清除、观察到可读终态、直接绘制到输出、整幅复制到输出的录制，可重叠且可能未提交。`producer` 与 `submitted` 标明是否选出并观察到生产列表提交。`after_submit`、`foreign`、`invalid_window` 分别表示其后又有提交、观察到异队列、窗口失效。`seal`、`registered`、`forwarded` 分别表示私有复制请求、注册及带回执转发。`confirmed` 表示已确认本帧可用的深度，其中 `borrowed=true` 表示同一 Direct 队列已提交的深度平面可直接读取，无需私有复制。提交前仍须复核资源和队列顺序。实际 NR 消费看 `nr_stages`。 |
| `nr_stages` | 计时窗口外的边界读取遇到运行时忙时，最多读取三次，保留最后一份完整回执。`before_evidence` 和 `after_evidence` 中的 `scene_reads` 记录次数，`nr_stages_available` 标明是否取得阶段计数。 分别比较进程内 Render（Before SR）、Upscaled（After SR）、Present 的 `accepted` 增量和末次 `sequence`、`observed_ns`。`guides_accepted` 有效时 `motion` 与 `depth` 是该次 D3D NR 模型调用接受的输入。无回执、特征已释放或运行时忙（`nr_stages=null`）时不推断当前来源。该记录不归属某条交换链，GPU 完成、输出消费和实际送显另查对应凭据。 |
| `nr_stages.<阶段>.passes` | 按全局 Pass 1–4 列出该阶段的进程累计成功次数 `accepted`。同一采样窗口内逐项核对两端增量及 `sequence`、`observed_ns`。仅本阶段最近一组中实际调用、配置仍匹配且来源未释放的行有调用详情，`succeeded` 为 Evaluate 成功返回，`guides_accepted=true` 时才列出该次的 `motion` 和 `depth`。缺项不能沿用旧值。阶段的 `group` 为本阶段执行序号，`source_generation` 是末次调用的来源代次（0 为未知）。计数跨槽累积，切换并保存后重新取起点。不能据此拼接跨阶段同帧或推断 GPU 完成。 |
| `nr_dx11_bridge` | DX11 跨设备 NR 的 DEV 观测，与阶段计数共用读取时机，忙时为 null。按进程比较累计的 `count` 与最近 12 次涉及创建的录制 `recent[].sequence`。用 `sr_token`、`source_generation` 和 `layout` 对齐 SR 及共享资源代次。`first_resolution` 指首次应用工作尺寸，`rebuild_existing` 表示尺寸、配置、HDR 或标志触发重建时原有模型仍在，具体见 `dimensions`、`configuration_changed`、`hdr_changed`、`flags_changed`。`new_surfaces`、`new_workset` 和 `recycled_workset` 分别记录新建共享表面、新建或复用工作集。`extent` 为 NR 送入创建的输入宽高和输出宽高，`preset` 是 NR 请求。`started_ns`、`duration_ns`、`result`、`created` 记录该次录制的末次创建调用起点、CPU 耗时、返回值及成功与否。`issued` 只表示已调用队列执行。`waited`、`wait_ns` 是当次录制的 CPU 完成等待。顶层 `waits`、`wait_ns`、`failures` 为桥接完成等待和失败累计值。`render` 与 `upscaled_or_present` 沿用现有 CPU 计时，采样需 `NRTelemetrySeconds` 非零。比较窗口增量，录制及创建可能计入输入阶段，均不可代替 GPU 时间或送显凭据。 |
| `dx11.engine`、`dx11.graph` | 分别记录引擎证据与显示链候选。引擎有竞争或模块不完整时，单靠布局无法接管。已有有效输入时图可不活动。 |
| `dx11.graph.probes`、`matches`、`confirmed` | 依次累计检测到时域候选的次数、通过相邻帧验证的次数和最终显示链确认的帧数。`commands` 累计观察窗口内的间接绘制（`draw`、`draw_indexed`）、间接计算（`dispatch`）、二级命令列表（`secondary`）及剩余未知类型。 |
| `dx11.graph.last_probe` | 最近一个包含候选且已收图的基础帧，未出现时省略。暂停观察时仍保留，先核对 `epoch` 和 `sequence`。这里的 `probes` 与 `commands` 仅计该帧。`first_command` 非空时，`before_probe` 表示该命令早于首个候选。`previous` 显示选中候选（未选中时取首个）的历史输入、深度、运动、着色器及布局匹配。`accepted` 是执行时判定，`confirmed` 是当前显示链复核。`globals_registers`、`view_registers` 是着色器反射的寄存器数，不等于实际缓冲分配。若 `incomplete`，查看 `reason` 和 `commands`。`after_probe` 从首个候选后统计可排除的辅助读取 `auxiliary` 和读取缺口 `gaps`，并记录首个缺口的 Pass、着色器和原因。这一统计涵盖后续各 Pass，需另查它们是否在显示链上。若链路完整，结合 `visited`、`temporal`、`leading_depths`、`motion_tied` 检查是否有唯一来源。 |
| `dx11.audit` | `depth_direction_known` 是远近方向，`depth_orientation_known` 是相对当前时域颜色的行序。运动编码审核、相机相位 `phase_known`、运动是否含抖动 `motion_convention_known` 分开判定。只在对应判定成立时解释 `depth_flipped` 和 `raw_includes_jitter`。 |
| `dx11.audit.motion_checks`、`motion_receipts`、`motion_deliveries` | 依次为尝试非阻塞读取、取得当帧覆盖回执和发布给下游的次数。可用时 `coverage` 按像素区分游戏、重建和未知。缺少回执时不沿用上帧计数。 |
| `dx11.ue4_phase` | 用 DEV 的 `Client.scene_feed("read")` 或 `scene_feed_capture.py prepare --mode read` 比较同一进程 `before`、`after` 的差值。当 UE4 历史连续且 b1 只能由 GPU 校验时，`checks` 累计 Present 为后续读者核实相位的次数。同帧重复读取只计一次。`pending` 表示 CPU 尚未读到相位结果。GPU 已校验的去抖动运动可继续交付，不能据此推断已改用光流。SR 条件写回和 NR、FG 实际消费分别看 `dx11.commits` 与 `outputs[].consumers`。 |
| `dx11.ue4_phase` 的互斥结果 | `prepare_failed` 为准备失败（包括前次占用同一槽），`not_queued` 为其他未排入原因，`pending` 为当帧查询或映射未就绪，`failed` 为其余读取失败。`invalid_view` 返回非有限值（着色器未通过视图校验时保留清除值），`mismatch` 为有限相位与上一帧实测值不符，`verified` 为匹配。七项之和等于 `checks`，缺字段表示该版本没有这组统计。 |
| `dx11.sr_changes` | DEV 用 `Client.scene_feed("read")` 读取 DX11 转译和场景 SR 生命周期。`count` 累计变化次数，`events` 按 `serial` 从旧到新保留最近 12 项。比较转镜前后读数，按 `observed_ns`（进程单调时钟）定位；两次计数差超过 12 时，中间事件可能已覆盖。 |
| `dx11.sr_changes.events[]` | `begin` 开始新 `lifetime`。同一生命周期的 `key_changed` 对照 `old_token`、`previous_key`、`key` 和 `changed`。`requested` 为事件时的设置快照，仅 `changed` 中的项属于本次键差异。`preset` 为请求提示，`game_mode` 为来源档位（255 未知）。动态分辨率键宽高为 0，实际创建输入另看 `input` 和 `previous_input`，`inferred_quality` 按尺寸推得。`created` 的 `token` 已登记，`create_ns` 是创建调用的 CPU 耗时，不能据此推断 GPU 交付。`retire`、`disabled`、`device_expired`、`token_lost` 区分显式退役、关闭、设备过期与注册失配。`prepare_failed` 的 `retry_after_ns` 是重试下限，`retry` 为实际重试，`create_failed`、`unregistered`、`evaluate_failed` 分别指创建失败、登记缺失和评估失败。原生游戏 NGX 及其他 API 可更新全局 token，不能只按其增量推算 DX11 重建次数。 |
| `outputs[].consumers` | 在 NR、SR、FG 各自的消费点记录实际使用的运动和深度。图命中、发布和准备引导均不能代替消费记录。 |

采集拒绝时检查 `samples[].rejected.scene_feed.error`。DX11 最多排队 4 个未完成的 GPU 样本，暂存和待写数据共用 512 MiB 预算，单次文件数据上限 2 GiB。遇到 `texture_budget` 时缩小区域或减少帧数，完整重采后再分析。对照臂保持有效区域和规则一致，保留证据不足的独立样本。

进档后验证单项热切时，准备 `--mode read --toggle feed --samples static`。每个样本只切换一项再恢复，不能同时使用 `--measure`。

| `--toggle` | 对照内容 |
| --- | --- |
| `feed` | 反转 `NRSceneFeed`。旧命令 `taa` 是 `feed` 的别名，生成新计划时统一写入 `feed`。 |
| `sr` | 反转 `NRUnifiedDLSSSR`。对照游戏 TAA 时保持 `NRSceneFeed=true`，用统一 SR 开关控制接管。 |
| `motion` | 通过 DEV `compare` 在 `auto` 和 `estimated` 间切换。初始值为 `native` 或来源缺失时停止，保留初态。 |
| `picture-layers` | 仅反转 `NRScenePictureLayers`，对照画面运动分层。 |
| `interface-stands` | 仅反转 `NRSceneInterfaceStands`，对照静止界面识别。 |

在同一进程内取 `refinements` 的阶段增量。`picture_layer_requests` 统计向支持分层的合成器发出的分层请求，`picture_layer_bindings` 只计实际绑定分层 M 的次数。`hudless_submissions` 为干净图层提交数，`standing_hudless_submissions` 是其中开启静止界面识别的次数。它们按进程累计，不能据此认定某个像素是静止 UI 或 SDK 已消费、已显示。没有适用场景时保留零增量。

Stray 的 `inside-wall-slot-2` 可用 `--stray-meow-prompt` 重放已观察过的游戏内喵叫提示路线，可用于上述两个分层开关，也可与 `--measure` 同用，在已有教程 HUD 画面上采一条有界 ETL，把实际 Intel 图层绑定与源帧关联。沿用本局受保护的 Slot 2 存档、同语言和分辨率的菜单参考图；进档后核对存档和窗口归属，依次按 W 1.7 秒三次、1.9 秒一次，不按喵叫键。每阶段保存原始客户端图、QPC、SHA-256、开关状态及窗口起止 Scene Feed 计数。建议单项运行：

```powershell
$out = & $pythonPath -B $script prepare --mode read --toggle interface-stands --stray-meow-prompt --samples static turn --output-root tmp/scene-feed/stray-prompt
./tools/game-test/run-steam-game.ps1 -Game stray -Scene inside-wall-slot-2 -ReferenceDirectory $refs -CandidateDirectory build/dev-control/Release -CaptureScript $script -OutputRoot $out -CaptureSeconds 70 -Preflight
```

核对预检后去掉 `-Preflight`。另一次独立运行可将 `--toggle` 换成 `picture-layers`，不强制丢弃实际游戏深度。`stray_meow_route` 记录存档 SHA、路线输入和图像；每个 `before/after/restored` 的 `*_window_begin` 与该阶段结果用于比较稳定设置下的 `refinements` 增量，`*_evidence.image` 记录对应客户端图。实际截图中的语言和提示存在性须逐张离线观察（初始 `prompt_visual_review=pending`），没有提示或没有适用分支的样本如实保留；输入完成或画面提示存在都不是 SDK 消费凭据。此可选路线采集合同为 CPU/MOCK 验证，当前引擎候选实机提示和分层触发待验。

DX11 局部运动可沿同一帧核对覆盖掩码。Bridge 的 `source_motion_coverage` 表示提交覆盖图，`carrier_coverage_loaded` 表示对应图已在 Carrier 打开，`carrier_depth_flipped` 单独报告深度与颜色间实际采用的行序校正。普通 DX11 和 Carrier 的 `refinements.masked_motion_submissions` 只计已随 R8 掩码提交并返回可用 M 的引导帧，`masked_motion_compositions` 是其中同时采用运动补全结果的帧数。逐像素空缺、静止和运动的区别用相应引导图回放核对。

核对 `scene-feed.json` 每个样本的 `before`、`after`、`restored`，以及 `set` 和 `restore` 的业务回执。每个阶段的 `*_evidence` 记录开始、读取和结束 QPC、累计计数及 `inputs` 中从零起算的 `first_input` 与 `input_count`。选 `turn` 时各阶段均转镜一次。脚本只恢复已获成功回执、且读回仍为本次目标的项。丢失回执时只查询原请求。缺少完整请求值、其余算法／输入／后端发生变化、失去保护或恢复未确认均无法完成。实际交付另查累计变化与输出记录。

若需进档后再启用 NR，初始配置保持 NR 关闭，准备 `--mode dx11`（含稀疏运动采样）、`--mode replay`、`--mode read` 或 `--mode read --measure` 时加 `--enable-nr-after-entry`。脚本核对场景和关闭初态，用 DEV 业务命令开启 NR 并单独读回。`scene-feed.json` 的 `pre_enable_state` 记录开启前状态，`initial_state` 使用生效后的读回作为采集基线。完成或失败时，在进程和前台保护仍有效的条件下关闭 NR 并再次读回。检查 `enable_nr` 和 `restore_nr` 的命令回执及读回，恢复未确认时采集失败。

仅 `replay` 要求预设 `NRHookPoint=0`、`NRPasses=2`，第二层选 Upscaled（`NRPass2Stage=2`）或继承第一层。配合 `--enable-nr-after-entry` 时，转镜在录制获准后立即开始，避免高帧率下错过短录制窗口。

`--samples static` 不送转镜输入，`turn` 连续发送每次 +4 的相对鼠标增量并记录 QPC。可用 `--samples turn turn` 取得同局两次独立录制。要求独立进档时按同一计划分两局运行。输入时刻可核对操作过程，实际相机位移与物体运动须结合画面核实。

本局 `scene-feed.json` 记录进程、初始设置、请求 ID、样本目录、帧清单及失败信息。DX11 的 `first_passes` 保存首次发现的候选，核对 `status` 中 `captured`、`saved`、`requested` 一致，`pending` 与 `ready` 均为 0 且 `error` 为空。DX12 还核对源、时钟与连续帧号。原件在本局 `capture-review/`，复核结束后用 `cleanup_artifacts.py --root $runDirectory --close-reviewed` 收尾。另查本局退出、恢复和采集脚本零码回执。

离线执行 `& $pythonPath -B tools/game-test/test_scene_feed_capture.py`。采集合同已做 CPU／MOCK 验证。进档、实际录制、模型使用和画质分别核对本次运行证据。

#### 隔离六槽与场景切片

仅在受保护的 Stray、《女鬼桥》或《博德之门 3》Vulkan DEV 试验中使用。部署端在本轮独立 D 盘测试目录创建 `reshade-runtime/nr-nexus-dev-isolated-output`，使其与重定向的 ReShade.ini 同级，并在该副本的 `[NR.Nexus.Development]` 设置 `IsolateProfiles=1`。启动前封签计划原始字节的 SHA-256，核对实际执行的 DEV 版本、隔离目录归属和无链接；保护持续至游戏和采集进程退出。将 `ordinary_runtime_directory` 和 `profile_slot_scope` 交给 runner，后者包含 `plan_sha256`、`volume` 和 `file_id`，分别对应计划文件摘要及隔离目录的 `st_dev`、`st_ino`。缺少本轮 runner、配置或目录证据时停止。普通部署和游戏同级的旧隔离目录均不能授权本项写入。

```powershell
$out = & $pythonPath -B tools/game-test/scene_feed_capture.py prepare --mode read --sr-status --profile-slots status switch:1 switch:2 switch:3 restore:1 --confirm-restore --samples static turn --output-root tmp/scene-feed/profiles
```

每个动作执行一次，保存完成后依次采集所选 `--samples`。仅在需要本地画面核对时加 `--slot-images`，在每段读取后再核验前台游戏并保存一张客户区原图。`slot_image` 记录采集时钟、尺寸、亮度统计与图像 SHA-256。不同段的图片不保证同一时相。`switch:1` 到 `switch:6` 可使用已填充槽，`restore:1` 到 `restore:3` 还需明确 `--confirm-restore`。未修改的官方槽只记 `unchanged`。可加只读的 `--sr-status` 核对同一实例的调用增量、尺寸与模型回报。不能与设置切换、进档启用 NR 或性能采集混用。`scene-feed.json` 的 `profile_steps` 记录每步的起止 QPC、原始状态、变更回执和保存读回；每个样本的 `profile_step` 从 1 起算，关联 `profile`、`configuration` 及 `before`、`after` 实际观测。配置回执同时保留基础帧计数、独立 FG、Streamline 与输出帧率，缺失时记为未知。`independent_fg` 仅记录当前输出最新窗口回执，`disabled` 是前端返回的禁用状态。`first_color_read_submitted` 和 `generation_scheduled` 区分颜色首读提交和排帧。动态倍率下 `streamline.sdk_group_multiplier=1` 表示该组仅基础帧。没有新鲜回执时不推断具体原因。Windows 虚拟环境按 runner 验证的启动器父子关系核对采集进程。版本不符、失焦、取消或超时不继续操作。保留隔离末态供重启核对，测试结束后的文件恢复由部署端负责，不向玩家目录复制。

《博德之门 3》仅用 [Vulkan Continue 入口](BG3.md)。沿用指定存档校验，外置候选固定在本次输出根的 `fixture` 目录，核对实际加载模块、文件摘要和隔离配置。准备计划时使用 `--mode read --sr-status --profile-slots status switch:1 --samples static static static static static static`。只看普通 Present 时省去 `switch:1`。采集器用扩展状态请求记录 `configuration.vulkan_stage_execution`。`groups[].motion` 和 `depth` 是各阶段最近一次完成录制的模型组所用的输入。按同一配置下相邻采样的 Vulkan 提交、SR 成功数和各消费者的增量判断实际阶段。缺少回执时记为未知。不能仅凭槽号或请求位置确认执行。

查看 Vulkan 深度回退时，用同一份扩展状态的 `attachment_depth[]`，按 `output_generation` 和 `size` 分开各输出。缺失项、空值或采样时已复用的记录均按未知处理。

- `device_classic_pass_seen`、`device_copyable_depth_seen` 表示同设备在当前配置下观察过经典渲染通道开始、或满足附件复制条件的场景深度。两者都是设备范围，后者只在启用扫描时检查。
- `tracking` 表示该输出有当前配置的观察状态。`sdk_depth_fed` 表示上一已接受基础帧收到 SDK 深度，`sdk_silence_remaining` 兼容旧记录，当前为 0。缺 D 时下一帧即可恢复采集。`submitted_uses` 是最近一次已接受图像（`accepted_acquire`）送入学习的已提交用途数。`tracked_targets` 和 `selected` 分别给出保留的候选数和是否已选中目标。
- `copy_requested_acquire` 是最近一次请求复制的图像序号，零表示尚无请求。`copy_direction_known` 记录该次能否自动判断深度方向。`snapshot_recorded`、`snapshot_submitted` 分别表示最近一次已接受图像有快照录制、截至采样已有预期队列的提交凭据。实际模型采用的深度仍看同一配置的 `groups[].depth`。

- `device_game_queue` 表示设备已识别游戏队列。看 `accepted_acquire` 对应的学习输入时，`recorded_uses` 统计检查过的同序号录制，`foreign_uses` 统计其中有其他队列提交且没有当前预期队列凭据的录制。未进入学习时两项均为零。

用同一个 `--mode read --sr-status` 请求查看 `device_sites`。这是当前配置下同一设备观察到的通道，不能据此归属到某次提交。`exact` 的渲染区域与匹配输出同尺寸，`scaled` 是其他通过场景尺寸检查的区域，`other` 包含未扫描或未匹配的区域。各组优先保留走得最远的样本，同一步保留面积最大者。读 `reached` 时按以下顺序判断。

- `begin` 已进入经典通道回调，`scan` 已进入扫描，`area` 已匹配活动输出区域。若停在此处，尚未查到通道声明。
- `pass` 已有声明，`depth` 已有深度引用，`registered` 已通过通道登记，`framebuffer` 已取得对应附件，`view` 已取得视图与资源描述，`copyable` 已通过复制条件。
- `area` 依次为 x、y、宽、高。`depth` 给出首个深度引用及附件的 Vulkan 原值，`*_next` 记录对应扩展链首个 sType，缺失为 -1。`view.layout_ok` 按附件格式、最终布局与视图的 aspect 掩码检查。`resource.usage` 为 ReShade 的资源用途掩码，`copy_source` 表示含复制源用途。


<a id="the-forest-unity"></a>

### The Forest (2018) Steam / non-VR DX11, passive Scene Feed

This is the original Steam game [242760](https://store.steampowered.com/app/242760/The_Forest/), not [Sons of the Forest](FOREST.md).
The [upstream Scene Feed example](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/docs/scene-feed.md)
and its engine fingerprint tests identify the original game as Unity Built-in. Verify the actual loaded game and render API.
The protected profile currently has a passive window only, with no save or game-menu input required.
If Unity presents its initial configuration dialog, it records the actual native Play button and waits for the owned rendering window before capture.

Install the game normally with Steam and install the selected candidate through the normal Nexus installation process.
Check the candidate before running; this runner verifies an existing installation, it does not install one.

```powershell
$pythonPath = (Resolve-Path .local/game-compare-venv/Scripts/python.exe).Path
$script = (Resolve-Path tools/game-test/scene_feed_capture.py).Path
./tools/game-test/run-steam-game.ps1 -Game the-forest -Scene window -CandidateDirectory build/dev-control/Release -Preflight
$plan = & $pythonPath -B $script prepare --mode read --sr-status --samples static static --output-root tmp/scene-feed/the-forest
./tools/game-test/run-steam-game.ps1 -Game the-forest -Scene window -CandidateDirectory build/dev-control/Release -OutputRoot $plan -CaptureScript $script -CaptureSeconds 60
```

For a separate static resource census, use `prepare --mode census --samples static --frames 27`, a fresh plan and the same protected runner.
Repeat `static` in the plan for observations over a longer interval. Use `--warmup-seconds 25` to place the first read after a cold startup/loading interval; the delay is not scene evidence. This entry does not inject camera input, select a save,
or change game settings; if manually observing a single-player scene during the protected window, do not save.
It protects existing original-game save files and the candidate/configuration using the runner's existing lifecycle.

The receipt is labelled `scene_evidence: window_only`. Check actual Unity identification (`dx11.engine`),
temporal attempts/commits (`dx11`), actual SR evaluation/success/selected dimensions (`before_dlss`/`after_dlss`),
and an actual submitted output. The independent low-resolution UI screen requires a separate traced scene graph:
camera color to a different low-resolution UI target, UI writes there, then the actual screen texture sampled into the displayed backbuffer.
A window-only receipt or a generic SR count is not that validation. The DEV Unity event log is emitted through
OutputDebugString; actual registration/callback and manual gameplay/visual verification remain to be established in the game.
Runner/profile and static capture tests are synthetic only.

<a id="re4-scene-feed"></a>

#### RE4 Steam DX12 的临时隔离部署

[re4_deploy.ps1](re4_deploy.ps1) 复用 Steam 受保护执行器与当前构建树。指定已核定的官方 ReShade 输入目录。省略 `-Launch` 仅预检。候选与 Runtime 在临时目录中以只读方式复用，游戏只临时部署宿主与配置。游戏目录和项目测试目录须同卷。

```powershell
$re4 = @{
    ReShadeDirectory = $officialReShadeDirectory
    DevControl = $true
    Fsr2 = 3
    WindowMode = 2
    Settings = $settings
}
./tools/game-test/re4_deploy.ps1 @re4 -Scene continue-probe -Samples 26 -CaptureSeconds 62 -Launch
# 从上次已核实的存档关卡选取含 re4-window-after.png 的 capture-review 目录
$plan = & $pythonPath -B tools/game-test/scene_feed_capture.py prepare --mode read --measure --samples static turn --output-root tmp/scene-feed/performance
./tools/game-test/re4_deploy.ps1 @re4 -Scene checkpoint -ReferenceDirectory $review -CapturePlan $plan -CaptureSeconds 62 -Launch
```

- `$settings` 为本轮 Nexus 数值设置表。游戏的 `-Fsr2` 为 0 关闭、1 质量、2 均衡、3 性能、4 超级性能，`-WindowMode` 为 0 窗口、1 独占、2 无边框，省略则沿用。暂时隔离已知的 REFramework、SCSKiller、DLSSTweaks 加载入口和游戏 RenoDX Add-on。核对 `preflight.json`、`re4-modules-*.json` 和 `verified.json`。现有存档只读，系统文件和临时部署在退出后还原。若出现驱动接管日志，只有本轮新建、匹配本游戏且仅记录原有限帧已关闭的状态可归档。其他接管记录原位保留并报告。
- `window` 只检查窗口和加载。`title-probe`、`story-probe`、`continue-probe` 用虚拟手柄逐级操作简中菜单，最后一项选择继续游戏，需检查关卡画面。仅 `checkpoint` 在继续游戏后匹配经审阅的参考图才能转镜，支持 `--sr-status`、`--measure` 或 `--toggle feed`／`--toggle sr` 只改变并恢复指定设置。正式候选省略 `-DevControl` 和 DEV 采集计划。
- 已在 Steam build 22377325 验证性能档、无边框、存档关卡与静止／转镜采集。对照时固定游戏 FSR2 和驱动覆盖，仅切换统一 SR，用下文离线工具读取同一场次的 ETW。检查录制、SDK 评估、各消费者与显示节奏。独占模式菜单实测未进入 Streamline FG，不能按请求倍率推算输出。
- 在同一 `checkpoint` 核对图层时，可给 `--mode read --measure` 指定 `--samples static pan-right pan-left static`。保留原 `turn` 相对鼠标样本。两个 `pan-` 样本各用一次已核定的右摇杆脉冲，测量结束后卸下本次手柄。实测质量档 4K 无边框可见小幅双向位移。核对 `scene-feed.json` 中的 `camera_pad`、各段 `inputs`、`capture-review/camera-pad/pad-events.jsonl` 和实测前后画面。摇杆回中只证明手柄动作，游戏内转动幅度以画面为准。与 `--layer-pixels` 同用时取样在每段操作前。

#### 同一游戏实例的超分回执

`--mode read --sr-status` 只读 Scene Feed 与当前 SR 状态，可用于上述两款游戏及《巫师 3》Steam 版的脚本进档。测试《巫师 3》时将 `prepare` 返回的目录直接作为受保护的 `run-fg-acceptance.ps1 -RestoreInstallation -Scenario smoke` 的 `-OutputRoot`，并传入同一采集脚本、候选和存档。该入口不启用标记绘制或 ETW。
- DEV 的 scene_feed.dx12.embedded_fsr2 按进程累计启用观察期间的计算调度、绑定可读次数、亮度图、成对输入、累积、可读常量块、解析出 FSR2 数值的链数、完整匹配和已录制替换次数。使用同一次运行的前后差值。`layouts` 为已登记根签名数。无法取得绑定时依次检查 `listed/owned/armed/eligible/shadows/rooted/heaps/bindings`，对应列表、设备、观察、调度范围、计算状态、根签名与流水线、描述符堆、匹配的布局。`reflected` 和 `input_views` 分别统计读出着色器资源声明和具备读写图像的调度。可读常量按块计，单帧可以有多块。最后一步仍需用实际背缓、消费者和送显回执核对。

```powershell
$script = 'tools/game-test/scene_feed_capture.py'
$out = & $pythonPath -B $script prepare --mode read --sr-status --samples static turn --output-root tmp/scene-feed/sr
```

`scene-feed.json` 的 `game_upscaler` 记录可用的进档脚本查询，`before_dlss` 和 `after_dlss` 记录采样时刻、实例、成功计数、实际尺寸和模型来源。核实同一 PID、实例和有效输出后比较计数。仅有游戏设置、创建参数或驱动覆盖时，不据此推定游戏实际执行的模型。

只在《巫师 3》的受保护 `smoke` 存档中，可在上述 `prepare --mode read --sr-status` 后加 `--native-view`。先确认 NR 已关闭，观察统一 SR 时保持其开启。该选项不改设置，不能与进档启用 NR、配置槽、设置切换或性能测量并用。每个样本通过现有 DEV `native_ui_alpha_preflight` 独立观察，遇到正在采集的实例或代次变化即中止。采集期间不要从另一客户端启停同一探针。

`scene-feed.json` 的 `samples[].native_view` 保存 `before`、`arm`、`status` 及必要时的 `stop`，按 `generation` 对照本轮游戏日志中的 `NR_UIALPHA`。最多采集 12 次消费者调用或 256 个事件，达到上限时保留自动停止原因。用停止后的 `stop`（已自动停止时用 `status`）的 `events` 和 `consumer_calls` 核对实际观察量。`reshade_present` 给出物理回调识别到的 SDK 决策和输出代次，`consumer` 的颜色资源记录给出全部已注册后缓冲的匹配或冲突。资源标签、CPU 调用、提交和物理呈现分别核对，不凭帧号或计数认定窗口归属。

普通 `--sr-status` 采样也可按同一输出代次比较 `dx12.sr.windows[].present_work` 的累计值。即使 Scene Feed 已退役，仍能核对 SDK 物理回调排除次数 `sdk_physical`、其中用新游戏调用更新基础帧间隔的次数 `sdk_base`，以及 Present DLAA 选择次数 `selected`、共享导引发布次数 `guides`、写色成功次数 `written` 和实际 Present 返回成功的次数 `accepted`。导引可能由其他消费者使用。缺少窗口、字段或可比区间时不能断言没有额外处理。

同一 `--mode read --sr-status` 可在 `scene-feed.json` 每个样本的 `before/after.dx12.sr.windows[].present_work.nr_reader` 查看最近一次普通 DX12 Present NR 的有序读取决策，无需 ETW。没有到达该选择点时初值为 `null`。先看窗口代次、`fresh` 和 `same_sequence`。SDK 物理回调本身不产生该记录。`sequence` 是应用帧序号，`candidate` 与 `sr_sequence` 是候选捕获和 SR 序号，`in_window` 仅表示候选时间落在该帧区间。`sdk_frame` 单独记录本次成功的 Streamline 调用与当前交换链的 SDK 帧标记是否吻合，无此标记时仍可消费同帧游戏输入。此关联不授予 SR 分辨率控制权。`reason` 对应选择器，`selected` 是返回的捕获序号，`picked` 表示通过后续筛选。`forwarded` 表示私有读包随提交取得回执，结合 `same_queue`、`game_waited` 和 `submitted_writes` 判断队列与写入条件。游戏原生输入在 SDK 回调期间保存，`sdk_snapshot=true` 表示选择了已提交的本帧私有快照。`sdk_same_queue` 表示同队列，`sdk_game_waited` 表示游戏已有跨队列等待。`single_view_submit=true` 记录普通 NR 已选择唯一原生视图在同一 Direct 队列提交的私有读包。它与整图复制的 `ordered_scene` 分列。游戏仍可清屏、合成或直接绘制，快照不依赖最终整图复制。旧采集继续按原字段判断。实际 NR 引导绑定另查 `nr_stages.Present.guides_accepted` 及其来源。

### Scene Feed 同场性能采集

《巫师 3》Steam DX12 可用下方 `--measure --samples static turn` 计划，沿用受保护的 `run-fg-acceptance.ps1`、`-Scenario smoke -UnifiedSr -SrProvider DLSS -GameDlssG On`（或 `Off`）、`-RestoreInstallation` 和原有配置。指定 `-OutputRoot $out -CaptureScript tools/game-test/scene_feed_capture.py -CaptureHoldSeconds 45`。测量不与进档改设置、配置槽或 `--native-view` 并用。完整退出并恢复后，将本次 `acceptance-*/game-runs/<运行目录>` 传给同一离线归约器。归约会复核安装、配置、读档及恢复凭据，也会复核已有的本地封存记录。

对照时检查 `baseline.witcher` 的游戏设置和进档读回、`build` 的游戏程序哈希及 `modules` 的加载快照。它们会记录不同的额外插件或游戏选项。转镜使用相对鼠标输入，实际视角取决于游戏灵敏度和场景。审核测量窗外的前后截图。启动探测器卸载后，如果正式创窗阶段没有活动 LUID，脚本仅在测量前后短查本次进程的 3D 引擎计数。仅唯一活动适配器通过 PCI 与 NVML 匹配时保留整卡读数。证据不足时保留 CPU 与显示结果，整卡负荷记为不可用。

只在 `prepare --mode read` 时选用 `--measure`，沿用上方受保护入口。单组静止与转镜建议 `-CaptureSeconds 45`，多组按实际时长留足预热和截图时间。普通 `read` 保持短观察。性能采集在 10 秒预热后开启一场有界 ETW 追踪，每段在测量窗外保存前后两张原尺寸截图与 DEV 读回。`static` 观察 10 秒，`turn` 复用 [VFG 固定转镜](vfg_capture.py) 的三次 +180 和三次 −180，实际时长与输入以 QPC 为准。

ETL 文件上限取 512 MiB 与每段 64 MiB 预算总和中的较大值，12 组静止与转镜共 24 段，上限为 1,536 MiB。实际值见 `vfg-capture-receipt.json` 的 `size_limit_mib`。归约时若有缓冲区或事件丢失，该次追踪不能用于帧时间对照。

```powershell
$out = & $pythonPath -B tools/game-test/scene_feed_capture.py prepare --mode read --measure --samples static turn --output-root tmp/scene-feed/performance
# 游戏退出和恢复完成后，$runDirectory 指向本次含 scene-feed.json 的目录
& $pythonPath -B tools/game-test/scene_feed_performance.py $runDirectory
& $pythonPath -B tools/game-test/scene_feed_performance.py $runDirectory --compare-with $otherRun --vary NRUnifiedDLSSSR
```

归约用 `.local/game-test/read-vfg-etl.exe` 和 DEV 的 [项目版 PresentMon](../presentmon/README.md#capture-and-replay) 离线读取同一 ETL。查看 `scene-feed-performance.json`，仅在同一 PID、HWND、唯一输出交换链及同窗时间范围内统计。独立 VFG 的 SDK 调用、DXGI 接纳与显示记录分别列出。缺事件标记为 `unavailable`。不要以应用或 SDK 的输出估计代替显示。

- `domains.hardware`（H）对应内核事件关联到适配器、输出源、图层和扫描 ID 的 VSync 帧时间。`os_only`（O）使用系统、驱动或合成器端点。两组分别统计，局部样本的节奏只描述该组。混合样本的 `content_cadence` 只使用完整且递增的共同 OS 时间，见 `clock_check`。屏幕像素实际发光时间不在此测量内。
- 同样在测量窗外查询一次 `hdr_status`，结果保存在 `before_hdr / after_hdr`，归约后查 `periods[].hdr`。以同一实例的实际状态、输出编码与接纳次数变动确认 HDR 转换，缺少回执保留空值。层资源和最终扫描另按同一帧的 ETL 记录核对。
- 脚本在测量窗外只读 `sr_output_marker status`，把请求设置、创建提示和预设报告分别存入本局样本的 `before_dlss`、`after_dlss`。归约后查 `periods[].dlss.before` 和 `after`。`settings` 是当前设置，`sr.requested` 是该功能绑定的请求，`sr.game_mode`、`sr.create_quality` 和 `sr.create_preset` 分别记录游戏模式、创建时的质量模式与预设提示。预设 0 表示自动，11 为 K，13 为 M。
- `sr.ngx_preset` 来自当前活动功能，`driver` 为 NVAPI 进程级反馈。分别核对 `ngx_override`、`driver_override` 与 `source`。驱动对模式或比例的覆盖单列，原始 `driver.reported_preset` 可能含选择器或与 RR 共用，不单独据此判定。两种报告不一致时保留双方值并标记 `conflict`。缺少有效报告或读取旧数据时标记 `unknown`。
- `stable_scene_feature` 要求两端均为已生效的 Scene Feed、同一 API 和同一进程内的非零创建序号。此时两端 NGX 预设相同且没有报告冲突，才填写 `scene_ngx_preset`。两端读回不能确认每一帧的内部模型。比对两次性能时，另查 `dlss_presets`，并保留预设证据缺失或冲突的说明。
- `cpu_percent_one_logical` 用测量窗两端的本次游戏进程累计 CPU 时间计算，一个逻辑处理器满载为 100%。`board` 通过活动设备 LUID 和 PCI 身份匹配 NVML，记录整卡功耗、频率与利用率。缺少 NR 运行库设备记录时，只接受当前插件实例中唯一的活动设备、对应游戏窗口和已发生的 Present。缺少唯一匹配时留空。功耗读数可能覆盖约一秒的重叠时间窗。逐帧 GPU Busy 缺少可靠来源，维持不可用。
- `--compare-with` 使用两份已保存报告，列出候选、场景、GPU、采集计划和设置差异。各边界的 `requested` 一致时合入 `baseline.settings`，另核对运动来源并单列 `baseline.comparison`。用 `--vary` 声明 `NRSceneFeed`、`NRUnifiedDLSSSR`、`NRDLSSSRMode` 或 `NRIndependentFG`。旧报告保留原有基线与旧键名，仍可按 `NRSceneTAA`、`NRNativeDlaa` 或 `NRSceneMotionPolicy` 比对。游戏 INI 的 `ScreenPercentage` 需另核，各比例分别保留报告。复核结束后按上节释放本场 ETL 与截图。

离线测试用 `& $pythonPath -B tools/game-test/test_scene_feed_performance.py`。Stray DX11 既有实机测量已取得静止与转镜的显示事件、进程 CPU 时间及整卡功耗，完成 H／O 分组。统一设置和 DEV 来源对照已做 CPU／MOCK 验证。新版单项热切和进档后启用 NR 的性能采集待实机核验。

### Scene Feed 离线成本与卡顿 / Cost and stutter

```powershell
& $pythonPath -B tools/game-test/scene_feed_cost.py --run $run --stutter-ms 33.333 --output $result
& $pythonPath -B tools/game-test/scene_feed_cost.py --run $on --windows $onWindows --compare-with $off --other-windows $offWindows --vary NRSceneFeed --output $pair
& $pythonPath -B tools/game-test/scene_feed_cost.py --run $bridgeRoot --observe $observerRoot --output $bridgeResult
& $pythonPath -B tools/game-test/test_scene_feed_cost.py
& $pythonPath -B tools/game-test/test_fg_timing.py VfgTimingTests
```

只读已恢复的原生 `--measure`、DEV 采集或 `bridge_deploy.ps1` 场次。输出到项目 `tmp/` 下的新 JSON，省略 `--output` 时打印结果。原生 ETL 用 `read-vfg-etl.exe` 和 `nexus-presentmon.exe --etl` 归约，可用 `--reader`、`--monitor` 指定版本，或复用同场 `trace.xml` 和 `display.npm1`。Carrier 用 `--observe` 或已有 `carrier-capture/work` 关联源端观察。仅存 `scene-feed-performance.json` 时按原区间重算送显间隔，匹配的 `scene-feed.json` 可补充边界读数。

完整记录可用 `--windows` 传入有依据的时间段。将报告 `identity` 的字段与 `windows` 数组放在 JSON 根级，例如 `{"pid":123,"qpc_frequency":10000000,"session":"example","windows":[{"name":"area-change","kind":"transition","scene":"outside","start":123400,"end":134500}]}`。还可标注 `load`、`shader_compile`、`stable`、`turn`。每段名称唯一，原始 QPC 区间左闭右开。`scene` 用于同场景对照。缺少的阶段列入 `missing_windows`，未测值为 `null`。

按 `periods.<窗口>` 查各段证据。`capture` 覆盖整场，三个 `first_*` 窗口在各自首条事件前后各取 `--focus-ms` 毫秒（默认 500）。它们可能来自不同视图，首次观测可能晚于实际启用。

| 口径 | 查看与判读 |
| --- | --- |
| 运动读法 | `first_direct` 取首条 `SceneMotionReading/direct`。`learning` 窗口取配对的 start 至 proven 或 lost，含等待及跳过的图对。报告顶层 `learning.predictions` 只对有提示、经独立审核、方向已知且非局部运动的候选统计 Expected 与 Best 不一致率，另列直接采用后的失效次数。 |
| 最终消费 | `first_observed` 取 NR、SR 或 FG 首次使用已发现运动、重建运动或已发现深度的回执。`first_targeted` 取首次观察到这些消费者实际使用 `direct=true` 规则的 `SceneConsumer`。查 `consumer_streams[].rules`，按 `binding` 分别核对运动绑定、运动解码和深度的 `field/method/layout/format/source/direct`。规则来源 `local/shared/combined` 与实际输入来源 `motion/depth` 分列。仅查库命中、引导准备或回退不能证明最终采用。 |
| 读法生效时间 | `learning.outcomes[].first_use` 按 PID 和 `SceneConsumer.DecodeStartQpc` 关联 `SceneMotionReading.StartQpc`，分别给出 NR、SR、FG 首次实际使用该解码的基础帧序号、深度来源、从开始识别及做出决定起的毫秒数。统计从该读法开始计时，游戏加载、进入场景及视觉正确性需用各自证据核对。旧记录无关联键、回退、存在歧义或失效后未恢复时留空。 |
| 对象速度输入 | 最终运动为 `reconstructed` 时，`binding=object_input` 单列已有游戏速度纹理参与合成的直接读取。它记录实际提交的输入槽位。要确认哪些像素由游戏写入、哪些由相机补全，使用 `scene_sparse_guides.py` 的同帧覆盖掩码核对。老回执缺少此项时保留未知。 |
| DX11 进程计时 | DEV `scene_feed('read')` 返回 `scene_feed.dx11.constants.cpu`。从同进程读数取增量，如 `dev.constants.stages.unmap` 的调用数、采样数与采样耗时。`new_peak_us` 仅在进程峰值升高时填写。阶段可能重叠。`dev.scope=bracketing_reads` 包含窗外准备与截图，不能按窗内帧数摊销。 |
| 应用与 Carrier | `source.cadence` 按成功应用提交或 Bridge 保留帧统计。`source.cpu_elapsed` 含等待，普通 DX11 对应 ReShade 开始至完成回调，`owner_elapsed` 对应唯一匹配的原生 DXGI 调用。Carrier 计源采集至 Post，`gpu_copy` 只计有查询回执的拷贝段，含段内审核。 |
| 送显 | `display.hardware_content` 取连续硬件时间的非重复送显，OS 单独回执或未解决的 Present 会断开样本。有硬件未知帧 U 时 `hardware_base` 留空。`os_content` 单用 OS 时间，`present_to_hardware` 计提交到硬件端点。原时钟、失败项和 NVML 整卡功率见 `performance`。 |

P50 至 P99.9（`p999_ms`）取最近秩，单位毫秒。严格超过 `--stutter-ms`（默认 33.333 毫秒）记一次卡顿。`stutter_ms` 计这些间隔总长，`excess_ms` 仅计超出部分。`intervals` 列出间隔内事件与重叠阶段。采集器已有截图起止时间时，`screenshot` 标记相交的长帧，全程统计保留这些间隔。`stutters_by_event`、`stutters_by_stage` 对同一间隔内的每类只计一次，重叠分类不相加，时间重合不能确定原因。

成对运行可用 `--other-windows`、`--other-observe` 指定第二场输入。`comparison.conditions` 核对上节通用基线，`comparison.scope_checks` 独立核对各窗口的游戏、版本、场景、消费者输入、有效尺寸与实际字段。窗口检查有明确冲突时省略该窗差值。条件未知或基线不同时，`second_minus_first` 仅供并列观察。`matching_readings` 只对照运动读法。

**DX11 资源读取对照与裁块回放。** [独立测试](../../tests/scene_database_capture_cost_tests.cpp) 用自建 Shader 和《迷失》原生 3840×2160 TAA 绑定布局，默认在 WARP 上运行合成输入，无需安装游戏、NGX 或插件。测试中的 [Luma 计算着色器资源读取片段](../../tests/scene_database_capture_cost_luma.hpp) 适用 [Luma 非商业许可](../../database/sources/luma-license.md)，不含游戏 Shader。

```powershell
$out = Join-Path 'tmp/scene-feed' ('capture-cost-' + [guid]::NewGuid().ToString('N'))
./tools/run-tests.ps1 -Suite scene-database-capture-cost-dx11 -OutputDirectory $out -UiPreview None -DevControlMode Off
$exe = Join-Path $out 'scene-database-capture-cost-dx11/scene_database_capture_cost_tests.exe'
# 可选回放。$frameJson 指向上文稀疏运动采集中的单帧 JSON，保留同目录配套 .bin 文件。
& $exe --capture $frameJson --hardware
# 只读一份或多份已通过的测试日志，也可与 --run 一起使用
& $pythonPath -B tools/game-test/scene_feed_cost.py --luma-reference $warpLog $gpuLog --output $fixtureResult
```

去掉 `--hardware` 可用 WARP 回放，去掉 `--capture $frameJson` 则使用合成输入。两者并用时 `--capture` 在前。回放仅支持原生 4K 计算着色器 `0x3DE48FAE` 的完整绑定，b0 和 b1 从零偏移起分别为 4096 和 8192 字节。b0 对 CPU 可见，b1 由 GPU 读取。选择无切镜、`decoded.camera_known=false` 的帧，须含同一区域的 t1、t2、t3、t5 原始裁块及同帧解码运动和覆盖掩码。回放保留裁块原坐标，其余像素、t0 曝光和 u0 内容由夹具生成。

| 输出 | 计量范围 |
| --- | --- |
| `cpu.shared.luma_cs_resources`、`cpu.shared.nexus_view_reader_subset` | 同一立即上下文和已知绑定下，读取并核对 t1 颜色、t2 深度、t3 速度和 u0 输出。Luma 请求 16 个 SRV 和 8 个 UAV，Nexus 的生产 ViewReader 按反射声明请求 6 个 SRV 和 8 个 UAV。交替先后顺序，共 32 批，每批 128 次。QPC 测量每批的单次均值，报告这些均值的 P50、P95，单位微秒。 |
| `cpu.separate.luma_repeat_initial_srv_scan` | 重复测量一次性的候选 SRV 签名识别，排除 DXBC 扫描、缓存登记和相机映射回调。 |
| `cpu.separate.nexus_observe_known_pass` | 已知 Pass 的生产 Observe，从 Shader 查找、输入输出和常量范围读取到测试回调核对。已含资源读取。 |
| `cpu.separate.nexus_guides_submit` | 生产解码器向已分配资源提交运动、深度与覆盖掩码，计至 CPU 返回。 |
| `gpu.separate.nexus_guides`、`warp.separate.nexus_guides` | DX11 时间戳和 DISJOINT 查询测量上述解码，硬件 48 次或 WARP 4 次。编译、分配与读回在计时窗外。WARP 仅验证测试通路。 |
| `crop` | 深度与掩码按像素核对，变化即失败。运动差异按未覆盖、相机、对象分组统计分量数，列出最大半精度间隔和单轴像素误差，不设运动误差阈值。 |

`dx11_fixture_references[]` 逐份保留 WARP 或 NATIVE_GPU 级别。仅 `shared_cpu.nexus_minus_luma_us` 比较两项 `cpu.shared`，均未启用 SR、NR、FG、图发现或全帧拷贝。独立 CPU 工作、Nexus 硬件和 WARP 时间分列。Luma 仅输出 RG32F 运动，Nexus 输出 RG16F 运动、R32F 深度和 R8_UINT 掩码，缺少等价的 Luma GPU 计时，`luma_gpu` 留空。游戏内卡顿和帧率仍按实际采集记录归约。

### DX11 运动学习与直取成本 / Motion learning and direct reads

从仓库根运行 [运动读法测试](../../tests/scene_motion_rule_tests.ps1)。保留 `-MeasureCost`、去掉 `-Hardware` 可在 WARP 上核对测试逻辑。两个参数均省略时沿用原有 MOCK 与 WARP 回归。

```powershell
./tests/scene_motion_rule_tests.ps1 -MeasureCost -Hardware -OutputDirectory (Join-Path $PWD "tmp/tests/motion-cost-$([guid]::NewGuid().ToString('N'))")
```

`ordinary.stdout.log` 和 `dev.stdout.log` 分别记录 4K 合成 RG16F 运动的首次交付、审核对数、计算线程数、全图运动与覆盖掩码误差。稳态在同一设备上交替提交 48 对同输入解码，另列预热和跟踪审核。每两个相反顺序的样本配对，`gpu.ab_ba_counted_minus_direct` 与 `cpu.submit.ab_ba_counted_minus_direct` 为保留统计减去直接读取的耗时，单位微秒。GPU 时间含生产路径的拷贝，`cpu.counted.poll_ready` 单列 GPU 已完成后的回收。计时不含夹具上传、等待、时间戳读取和逐像素校验。游戏时序和最终画质另用实际采集验证。

### Scene Feed 消费摘录 / Consumption receipts

```powershell
& $pythonPath -B tools/game-test/scene_feed_comparison.py --consumption @trials
& $pythonPath -B tools/game-test/test_scene_feed_consumption.py
```

Pass completed protected trial roots in argument order. This command reads only the receipts for `read` or `dx11`. It needs no INI map or ETL. In `scene-feed-consumption/1`, each `delta` measures activity between two DEV reads, including time outside the timed interval. `last` describes one observation. It cannot establish the source used by every frame, GPU completion or display.

按参数顺序传入各场已完成恢复的受保护根目录。仅输出 JSON，序号从 1 开始。拒绝项列在 `rejected` 并返回非零码。无需游戏、驱动调用、INI 比例映射或 ETL 归约。每个窗口是两次读回之间的计数差，热切另列切换到恢复的窗口。两次读回可能跨过测量窗边界，不能用增量计算窗内帧率。

- `stages` 分别摘录进程内 Render、Upscaled、Present 的 NR 接受次数，只有 `last.guides_accepted=true` 才列该次引导来源。阶段序号和输出序号各自独立。
- `outputs` 按唯一 generation 和 epoch 匹配，分别列 NR、SR、FG 消费。`no_demand` 表示两端均无需求且无增量。`not_observed` 表示未观察到增量。`busy`、`stale`、`unavailable`、序号异常或代次变化不能当作本窗消费。`last` 只描述末次回执，来源可能在窗口内变化。
- `stages.<stage>.passes` reports acceptance deltas per pass. Only fresh successful evaluations in the latest group can supply a `last` binding. `consumers.nr.plan` compares the output plan with the last NR binding on the same application sequence. `nr_reader_edges` shows the ordered reader at each boundary independently of NR execution or SR resolution control.
- 阶段的 `passes` 分列各 Pass 的接受增量。`last` 只给出最新一组中有新鲜成功回执的绑定，不能外推到整个区间。输出的 `consumers.nr.plan` 只在同帧比较计划来源和实际绑定，`mismatch` 表示来源不同，`estimated`、`fallback` 分别指出估算与回退。`nr_reader_edges` 按边界顺序报告有序读取的 `same_queue` 或 `game_waited` 证据，独立于 NR 实际执行和 SR 分辨率控制权。旧版缺少的可选回执不补推。
- 在受保护的多槽位采集中，`profile` 标明动作、活动槽号和保存版本。只统计该操作完成后且下次切换前的样本。顺序、进程、隔离目录或槽位版本不一致时拒绝对应试验。
- `sr_feature` 单列统一 SR 的实际 API、接入方式、已确认的输入输出尺寸与成功次数。游戏 FSR 等入口可能有成功调用但没有 Scene Feed SR 消费。功能重建、算法或入口变化时不跨代归因。配置请求、输出可用性和实际消费分别核实。

For a protected Witcher 3 DX12 `--sr-status` or `--measure` run with `-UnifiedSr -SrProvider DLSS -GameDlssG On` or `Off`, pass the plan, its parent or its single `acceptance-*` directory. The reader checks the standard restore, script, module and settings receipts. If present, local `seal.json` and `verified.json` must both verify. With `--native-view`, NR must be off. Counts come from the final stop or automatic limit in the same probe generation. A recorded busy status read allows one retry. In measurement mode the reader checks the closed trace receipt, camera interval, settings and ordered DEV calls. Only the final read and successful SR marker count, each with up to three attempts. No decoded performance report is needed. A still-busy edge rejects the trial without reporting deltas for that interval. Other verified observations remain available under `rejected`.

`native_call` separates RR and DLSS SR. NGX process successes and SR instance successes are sampled separately. The ratios describe the last call, with no implied backbuffer ownership or control. The configured preset and creation hint are requests. NVAPI feedback is process-wide (`driver_scope=nvapi_process`), independent of the SR token. If NGX reports no preset, `ngx` stays null and the actual model is unknown. Conflicting Present DLAA dimensions are reported under `rejected` as `native_window_conflict`. The game DLSS-G flag records a game query.

`rr_process` lists RR process deltas. Exact and mixed routes require `exact + device_only = routed`, matching NGX and Streamline success counts and zero reported failures in both. An exact route does not prove current backbuffer ownership. A failure rejects the trial as `rr_failed` and keeps only process counters for that interval. In `present_work`, `no_work_observed` requires native success, SDK physical callbacks and zero deltas for selection, guides, color writes and Present acceptance within one generation. A new base can settle outside the physical callbacks. Empty Scene Feed outputs mean `no_output_record` and leave demand unknown. Missing counters leave exclusion unverified.

《巫师 3》受保护 DX12 `--sr-status` 或 `--measure` 采集用 `-UnifiedSr -SrProvider DLSS -GameDlssG On` 或 `Off`。传入计划目录、其上级或其唯一的 `acceptance-*` 目录。工具核对标准恢复、脚本、模块和配置回执。若有本地 `seal.json` 或 `verified.json`，则两份均须通过。使用 `--native-view` 时须关闭 NR，取同代探针停止或自动达到上限时的最终计数。普通状态读取记录繁忙时允许重读一次。测量模式另核对跟踪停止回执、相机区间、设置与 DEV 命令顺序。读回和 SR 标记各最多尝试三次，只采用末次读回与成功标记，无需性能报告。若边界仍繁忙，拒绝该次试验并省略该区间增量，其余已核实窗口保留在 `rejected` 中。

`native_call` 区分 RR 与 DLSS SR，NGX 进程和 SR 实例分别采样。双轴比例仅对应末次调用，无法确认后缓冲区归属或控制权。配置与创建提示属于请求。NVAPI 是进程级回报（`driver_scope=nvapi_process`），未绑定 SR 实例。NGX 未回报预设时 `ngx` 保持 `null`，实际模型未知。Present DLAA 尺寸冲突列入 `rejected` 的 `native_window_conflict` 项。游戏 DLSS-G 开关来自进档脚本查询。

`rr_process` 列出进程级 RR 增量。精确及混合路由要求 `exact + device_only = routed`，与 NGX 和 Streamline 成功数一致且两者明确零失败。精确路由无法证明当前后缓冲区归属。任一失败将以 `rr_failed` 拒绝试验，该区间只保留进程计数。`present_work` 只在同代窗口有原生成功及 SDK 物理回调，且选择、导引、写色和 Present 接受四项增量均为零时标记 `no_work_observed`。新基帧可在物理回调之外结算。Scene Feed 空输出标记为 `no_output_record`，无法判断消费者需求。缺少计数时无法排除额外处理。

### Scene Feed 的 K、M 与游戏 TAA 对照

[scene_feed_comparison.py](scene_feed_comparison.py) 只读已归约的 Stray DX11 试验。传入各场包含 `test-inputs.json` 的受保护根目录，以及独立核定的游戏 INI 映射。映射为 JSON 对象，键是本场实际使用的 `GameUserSettings.ini` 小写 SHA-256，值为整数百分比。游戏默认比例经核定后也可登记，例如默认 100%。脚本优先核对本场暂存文件，沿用原件时核对原哈希。缺少匹配时拒绝该场。不要从试验名、DLSS 模式或输出尺寸猜测比例。

```powershell
$trials = @($trialK, $trialM, $trialTaa)
& $pythonPath -B tools/game-test/scene_feed_comparison.py --ini-map $mapPath @trials
& $pythonPath -B tools/game-test/scene_feed_comparison.py --ini-map $mapPath --format markdown @trials
```

默认向标准输出写 JSON。每场需有计划、`staged.json`、`verified.json`、恢复与防护回执、`scene-feed.json` 及 `scene-feed-performance.json`。声明过应用驱动配置变更的场次还需本场 `driver-ab/` 下的 `before.json`、`applied.json`、`restored.json`。工具不读取当前游戏安装，不调用驱动，不重放 ETL，不改已有报告。

- `rows` 保存每场每段的来源和测量值。`groups` 按同一 Steam 进程会话、GPU LUID、驱动、实际输出、场景与存档、构建、运行库、采集脚本、有效设置、INI、帧率策略、动作顺序、时段和时钟口径分组。应用层 K 与继承的 M 可配对，要求其余驱动项一致且恢复已核实。未记录驱动层次时只保留描述统计。
- 新版固定 `NRSceneFeed=true`、同一模式与同一运动来源。游戏 TAA 组关闭 `NRUnifiedDLSSSR`，要求 SR 未激活且窗口内无新增 SR 成功和 Pass 提交。K／M 组开启统一 SR，每段复核 NGX 功能身份、两端实际预设与驱动报告、SR 成功次数和游戏 Pass 提交增量，并核对渲染及输出尺寸。旧报告仍按 `NRSceneTAA` 判读。游戏 TAA 未报告的内部尺寸留空。只在同条件同输入的 K、M 组计算 `m_minus_k`，方向为 M 减 K。
- `endpoint_fps` 按各自时钟统计。OS 端点可高于显示器刷新率。`hardware_event_hz` 仅统计有硬件 VSync 回执的事件。关闭驱动 VSync 且帧率上限为零时仍可能有其他瓶颈。CPU 百分比以一个逻辑处理器为 100%，整卡功耗单位为 W。
- 同组重复场次给出中位数与中位绝对偏差（MAD），只有一场时跨场 MAD 留空。`endpoint_median_ms` 和 `endpoint_mad_ms` 单独描述场内端点间隔。核对 `separated` 的条件差异及 `rejected` 拒绝原因。有拒绝项时仍输出其余结果并返回非零退出码。

轻量离线测试用 `& $pythonPath -B tools/game-test/test_scene_feed_comparison.py`。

## 巫师3测试入口

本入口支持 Steam／巫师3 DX12。自动启动先用 OCR 确认片头／标题主菜单，再通过游戏脚本桥精确加载存档及正常退出；runner 在受保护会话中临时部署本仓库的 source-only bridge Mod，使用 -net -debugscripts 与本机 loopback 调试端口通信。现有存档／配置保护、进程归属、崩溃检查、恢复流程继续复用。它不是通用游戏驱动，不包含悟空无人选档。

客户端连接 `127.0.0.1:37001`；已验证的游戏调试服务监听 `0.0.0.0:37001`，外部可达范围取决于现有防火墙设置。调试服务随本次所属游戏进程退出而结束。

默认 smoke／menu／calibrate 在启动阶段构建并使用 OCR，选档和退出不以鼠标或键盘导航。标题确认保留“读取游戏／退出游戏／新游戏”组合；脚本后端遇到浮层遮挡“新游戏”时，也接受“读取游戏／退出游戏／游戏模组”及“更新亮点”或“制作人员”的组合，随后仍核对脚本桥回执。未知界面和普通暂停菜单不会仅凭桥能响应就算标题就绪。

Smoke 必须每轮传 -Save 和当前存档文件名；游戏通过 ListSavedGames 按唯一完整文件名载入，runner 先核对该存档 SHA-256，再连续两次确认 GetLoadGameProgress 非错误且玩家对象有效，才记为游戏态就绪。菜单退出调用游戏 API 并等待所属进程退出。首次启动观察／输入及 CaptureScript 采集边界均核对 HWND、PID、创建时间、路径和真实前台。确定性脚本错误立即失败，不拖到整段超时；默认自动重试为 0。

《巫师 3》脚本 smoke 在进档稳定后、采集前查询一次游戏当前的超分和补帧状态。仅当游戏公开脚本包含所需查询函数且未预装同名桥时，runner 才把只读 [查询脚本](mods/NRNXTestUpscaler.ws) 加入本次临时桥，随桥一起校验和移除。`target.json` 中 `witcher_upscaler_probe` 表示是否启用查询。
`game-upscaler.json` 的 `enabled` 记录游戏报告的 DLSS、FSR、XeSS、TAA、RR、各自的补帧和 PT／RT 开关，`fsr_version` 保留游戏报告的版本或空串，`graphics_aa_mode` 为 Graphics 菜单返回值。用 `request_id` 关联 `events.jsonl` 中的桥接回执。游戏所选的入口和 Nexus 接管后实际执行的超分分别核对。
在同一存档稳定画面前后各读取一次 `Client.sr_output_marker()` 与 `Client.scene_feed("read")`。`present_sr.clean_layer_accepted` 仅累计实际成功提交且由独立 Present SR 绑定 HUDless 并恢复界面的帧；`restored_ui` 表示本次已记录的对应路径，按 `state` 区分实际成功和未提交。它不是图层发现计数。`scene_feed.dx12.sr` 在运行时忙时为空。`ngx.successes` 仅累计有创建编号且成功评估的原生 DX12 超分；光线重建 `rr_successes`、Streamline 的 `sl.sr_ok`、看到内层调用的 `inner_seen` 和仅公共入口的 `public_veto_attempts` 分开统计。纯 RR 时对比 `sl.rr_ok`、`sl.rr_inner_seen` 与 `ngx.rr_successes`，用 `rr.generation` 对应 `windows[].rr_generation`。仅 `rr.size_valid` 时对照真实评估子区 `render` 与创建时声明的 `declared_output`。`route` 对照直接后缓冲 `backbuffer`、局部成对标签 `local_pair`、已知中间资源映射 `source_map` 和只能确定设备 `device_only`。`windows` 最多列四个应用输出，按 `generation` 和 `sequence` 区分。仅 `fresh`、`current`、`exact` 与 `native_token` 同时有效时将此条观察与原生执行对应。`path` 和 `detail` 使用菜单的当前路径规则，实际送显及生成帧另验。

`last_call` 标明最近一次原生调用，缺少当前窗口归属时不提供 `control_token`。用 `links.sdk` 对照 SDK Present 归还的物理后缓冲、视口代次和 marker，用 `links.tags` 对照成功提交的 Streamline 标签。`links.fg.ngx_bb` 仅统计原 NGX FG 成功且原后缓冲未被替换的调用，`links.preserved` 与 `links.late` 分别统计保留及延后确认的归属。计数用于定位证据中断位置，单独的 marker 或非零计数不足以推断窗口、比例或实际模型。
若游戏的 `engine/game.ws` 提供无参布尔查询 `GetDLSSGEnabledDynamic()`，本轮临时脚本会一并查询，`target.json` 的 `witcher_dlss_fg_dynamic_probe` 记录是否加入查询。`enabled.dlss_fg_dynamic` 只表示游戏请求动态倍率的开关状态。字段缺失表示未知，驱动覆盖及实际送显倍率需另行核实。

片头跳过只使用实际识别到的“跳过”提示及现有 Space 输入；没有提示时继续在原预算内等待，不安装或依赖强制跳过片头的 Mod。

两个 PowerShell 入口接受 `-CaptureScript 指向 tools/ 或 tmp/ 下的 Python 脚本`，同时指定非零 `-CaptureHoldSeconds`。入口在安装前校验参数，普通桌面上下文重启保留该绝对路径。runner 预检记录脚本 SHA256，在 `CAPTURE_READY` 后复核并仅启动一次，调用形式为同一 Python 的 `-B <脚本> <本次运行目录>`，输出写 `automatic-capture.log`。该选项不能与 `ManualImeSession` 或 `InstallOnly` 搭配。

采集器读取 capture-ready.json 的 automatic_foreground=true 和本次 owned-process.json，核对唯一进程／窗口身份并自动激活。动态采样与转镜期间持续核验前台和几何，失焦即停止，不在采样中反复激活。收到 capture-cancel.json 应停止输入；采集脚本退出前应先等本轮子采集器结束，失败时也一样。异常写 capture-failed.json，成功收尾才写匹配 PID 的 capture-complete.json。使用 CaptureScript 时还必须由父进程观察到脚本零码退出并写 capture-script-result.json，worker 才允许请求正常退出。提前完成、失败／损坏凭据或超时不能释放门禁。父进程已经观察到采集脚本自行退出时，失败仍记失败；确认游戏退出并恢复后可清理中间件，保留诊断和待复核原件。取消后的强制或未确认退出仍保留待处理产物。恢复前先结束采集器和 worker，文件保护保持到本次游戏退出并恢复完成。

静态阶段采证使用 `-CaptureScript tools/game-test/static_capture.py`（入口会解析为绝对路径）。采集器直接采用 runner 传入的本次目录，核对 `target.json` 哈希、脚本哈希和 owner／ready 身份，不限定 case 目录名。先生成本轮目标副本，原目标不改：

```powershell
& $pythonPath -B ./tools/game-test/static_capture.py --prepare-target $targetPath `
    --output-target "$taskRoot/target.json" --hold-seconds 600 `
    --exit-reserve-seconds 60 --stage-timeout-seconds 60
```

新准备的目标默认使用开发脚本接口，`--development-control` 保留兼容。ReShade／NR Nexus 界面的功能操作和参数切换调用与生产 UI 相同的业务入口，不通过 OCR／Computer Use 点按钮；缺少命令或开发接口时报告不可执行，不回退 UI。仅验收该界面的玩家点击流程时使用 `--ui-validation`，目标同时记录 `static_capture.ui_validation=true` 和 `dev_control=false`。游戏界面和启动过场沿用各自已验证流程。接口客户端 `tools/dev_control.py` 只依赖 Python 标准库，连接 `\\.\pipe\nr-nexus-dev-<pid>`；每帧为 4 字节小端长度和最多 64 KiB 的 UTF-8 JSON。连接等待、OVERLAPPED 读写、部分帧和确认往返共用有界 deadline。尚未打开管道时，遇到实例正在关闭（WinError 232）可在原时限内重新连接。进入传输后不重发变更，结果未知时只按原请求 ID 查询回执。客户端核对管道服务 PID，并在请求前后核对 `owned-process.json.created` 的原始 Windows FILETIME；`--process-created` 使用该整数的十进制字符串，不转换成 Unix 时间。接口需由开发候选显式启用；本说明不授予安装或游戏启动权限。

对重建／重启验收，使用 DEV `set NRIndependentFGBackend` 走补帧引擎菜单的持久化入口（0 AMD FSR、1 Intel XeSS-FG、2 NVIDIA VFG、3 NVIDIA DLSS MFG）。回执 `state.settings` 是已保存的下次选择，当前输出须看已安装的引擎和交付。受保护实机结束前恢复原设置。

定位状态超时时，可在同一命令附加 `--journal <新的本地JSONL路径>`，保留带UTC时间的请求、每次回执和最终异常栈。`status()` 会在原deadline内重试 `runtime_busy`／`configuration_changed`；最终超时不能单独解释为管道没有回复。请求记录表示客户端准备发送，不等于服务端已接收；按回执与异常位置区分忙碌重试、连接等待及读写阶段。Python采集器可直接复用 `Client(..., journal=callback)`；日志只保存本地，不覆盖已有文件或改变请求／确认语义。

开发候选使用 `tools/build.ps1 -ToolRoot <既有工具目录> -Configuration Release -DevControl -BuildDirectory build/dev-control`；该开关不能使用普通 `build` 输出目录。普通构建显式设置 `NR_NEXUS_DEV_CONTROL=OFF`，开发目录与普通目录的 DLL 分别核对哈希和实际加载身份。无面板／绘制请求时接口仍由选定 ReShade 帧回调执行。只读配置状态不建立 GPU 完成证据；区域遮罩的 `resolved_masks` 也只表示逐层解析参数。

```powershell
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 status
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 set NRHookPoint 1
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 set NRDLSSMFGMultiplier 4
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 reset-nr
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 profile-slot status
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 profile-slot switch 1
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 profile-slot restore 1 --confirm
```

只有在 DEV 受保护重定向已生效且实际槽位存储位于该目录时，`profile.isolated` 才为 true，`switch` 和 `restore` 才获准执行。其他会话仅可查询。`profile-slot` 对应 `Client.profile_slot(action='status', slot=None, confirm=False)`。关闭 Home 和管理对话框后，`switch` 按玩家入口应用第 1–6 槽。前 3 槽依次为 Lite、Balanced、Max，空槽和配置忙时拒绝。`restore` 仅恢复第 1–3 槽的官方画质默认值，恢复非当前槽不会切换槽位。已有修改时先返回 `confirmation_required`，`--confirm` 会按新提案回传同一槽位、配置身份和版本。无修改时返回 `unchanged`。

`accepted` 仅表示已受理。限时轮询 `profile-slot status` 的 `profile`，核实 `pending=false`、`saved=true`、`save_failed=false`，并确认 `serial` 和 `revision` 分别大于本次受理时的 `serial_before`、`revision_before`。切换后核对 `active` 与目标相同，恢复后核对 `modified[槽号 - 1]=false`。`populated` 按顺序列出六槽占用。`lite_requested` 和 `lite_effective` 分别记录 Lite 自动放置意图和有效配置，`lite_present_candidate`、`planned_stage` 表示 Present 候选和首个 Pass 的计划位置。模型实际执行另查阶段回执。超时仅查原请求和当前状态，不重发。

`reset-nr`（Python：`Client.reset_nr()`，协议：`reset_nr`）调用现有“Reset NR feature and clear failure latch”按钮使用的 `RecreateFeatures()`，不修改画质设置。需要包含此命令的 DEV 候选；旧候选的 `invalid_operation` 是未执行，不能用同值赋值、切换其他设置或按钮代替。回执表示业务入口已执行，后续模型创建、新锚点、刷新／复用和 GPU 完成仍须分别观察。结果未知时只查询原请求回执，不重复发送 Reset。

独立 FG 同窗口对照可用 `Client.set("NRIndependentFG", 0)` 关闭、`Client.set("NRIndependentFG", 1)` 开启，均调用正式的设置事务。先用开启配置启动一次，确认已建立所需窗口所有权；热切只改变生成请求，不将状态回执当成 FG 实际生成或显示。首次冷启动没有接管的窗口不会被事后热切替换。

在已进档的受保护 Steam runner 中，`-CaptureScript tools/game-test/vfg_capture.py -CaptureSeconds 80` 默认记录 3×、仅基础帧、2×、4×。部署配置的 `vfg_capture.output` 指定已安装的输出方式：`"nexus"`（默认）测试独立 VFG 的 2×–8×，`"streamline"` 测试 DLSS MFG 的 VFG 模型 2×–6×。两者分别通过 `NRIndependentVFGMultiplier` 和 `NRDLSSMFGMultiplier` 请求倍率；同一窗口代核对 SDK 与输出回执，物理实显另看同窗 ETL。`vfg_capture.multipliers` 可指定顺序，如 `[0, 2]`（0 为仅基础帧）。需要同步采样时提供 `pixel_sampler` 和 `pixel_sampler_sha256`，用 `runtime_sha256` 记录候选身份。独立 VFG 的物理接纳与显示见 [VFG 离线逐相时序](EVIDENCE.md#nvidia-vfg-原窗离线逐相时序)。

同窗 4× 限帧对照可在受保护部署配置中添加 `"vfg_capture": {"multipliers": [4], "cap_fps": 90}`，并保留本次已有的运行件校验和像素采样配置。采集器通过正式设置的 DEV 入口先把当前路径的上限设为 0，再切到 90：独立 VFG 用 `NRIndependentFGOutputFps`，Streamline 用 `NRStreamlineLimitFps`。旧版 DEV 若无此设置会报告缺失。选择低于本次 4× 自然吞吐的上限，保持原测试场景、双 Pass、Medium、HDR 和同步设置。已有两个约 4.4 秒像素臂的 ETL 用时约 10.5 秒，脚本另留 12 秒停采及收尾余量。只采本对时可为已进档的 capture hold 预留约 30–40 秒，首次实测仍沿用已验证的时段预算。

用同一 ETL 做逐相归约。用 `vfg-cap-stage.json` 的 `baseline_start_qpc` 在 `vfg-stages.json` 中定位 4×／0 对照臂，再用限帧回执自身的起止 QPC 定位限帧臂。限帧像素样本在 `capture-review/vfg-4-cap-<FPS>/`。`output_fps_setting_held` 记录保存设置读回，`same_presenter_generation` 检查两臂首尾的呈现代。另用 ETL 核对实际物理链、接纳与实显，用运行回执归因于主动限帧等待或容量返忙。

同一局比较多个倍率时，传入 `"multipliers": [2, 3], "cap_fps_by_multiplier": {"2": [116, 70], "3": [130, 110]}`。每档先采 0 上限，再依次采该档指定的上限。`vfg-cap-stages.json` 保留所有有限档的时间窗、实际读回和对应同倍率 0 上限起点。
若已有同场 ETL 大小可作依据，可用 `trace_limit_mib` 单独设置本次跟踪文件的大小上限（MiB）。回执记录实际申请值。准备磁盘空间时应分别计入游戏原件备份、ETL 和选用的转镜原始图像。按原 ETL 的丢失计数和采集起止核验各次结果。

跟踪启动前，`vfg-trace-intent.json` 记录进程、会话和 ETL 路径。每次停止前都要重新核对游戏身份、唯一会话名、查询返回的根目录及完整 ETL 路径。若 `logman query` 返回 `0x80071068`，在原有四次查询额度内复查，核实会话前不停止跟踪。若 `logman stop` 返回 `0x80071068` 或返回成功后仍查到同一会话，单次收尾最多再试两次。仅查询返回 `0x80300002`（会话已不存在）后写入 `vfg-trace-closed.json`，其中 `stop_codes` 保存各次停止返回码。采集脚本退出时若缺少对应的关闭回执，父级按同一规则复核和收尾。仍无法确认时，`guard-complete.json` 的 `collectors_stopped` 为 `false`，保留备份并核对 `trace_stop_error` 和 `vfg-etw-*.log`。

启用像素采样时，采集器在既有采样时间内先留转镜前画面。每个方向的第一笔输入与后续同方向输入间隔 450 ms，供首响应归因。`vfg-stages.json` 的 `missing_pre_turn_frame` 表示本段仍保留转镜输入和 ETL，像素样本缺少可用于首响应对照的转镜前画面。

空间取样对照用同一 DEV 接口提交 `set NRLookUpsample 2`（经典）和 `set NRFoveatedEnabled true|false`。
`set NRFoveatedCenterSize 150` 可单独调大中心宽高（默认 100）；`NRFoveatedCenterX`、`NRFoveatedCenterY` 分别从画面左、上边缘计量（默认 56／43），`NRFoveatedTransitionWidth` 是过渡宽度占画面轴长的百分比（默认 11），三者按实际能放下的范围校验。`NRFoveatedOuterDensity` 为独立的相对外围密度（默认 100）。保持 `NRResolutionScale` 不变即可对照同一全局档。
修改回执会返回相应的设置值。用 `status --spatial` 在现有状态响应中读取空间细节；`state.stages[].completion` 中的
`current` 为真才有已完成证据；`passes[]` 的 `global_work_size`（全局档尺寸）和 `width/height`（实际模型尺寸）独立，
`spatial_layout=center` 表示中心优先，`regular` 表示未请求空间取样，`path/guides/resource/size/retry` 表示对应回退。
同一已完成记录带原始时间戳时才给 `gpu_total_us`，否则为 `null`；它是 NR 整链 GPU 时间，不是屏幕帧时间。

候选需要同版本 temporal companion 时，见同一冻结目录的 `NR-Nexus/nexus-temporal.dll`。验收 manifest 可选 `candidate_temporal_companion.sha256`（该文件的 SHA-256）；只允许 `-RestoreInstallation` 且原位置已有该文件。原文件先备份到 D，哈希相同则直接复用。部署和退出恢复各自持有独占文件句柄完成原件核验、写入和哈希校验；部署断写时先还原，外部同期变化则保留当前文件和 D 备份。日志收集失败仍会做恢复，并在回执标记失败。未提供此项时沿用已安装版本。

监视器开销定位使用 DEV 的 `Client.monitor_render_probe(action, mode=...)` 或 `tools/dev_control.py ... monitor-render-probe <action> [normal|no_draw]`。在同场受保护采集的测量窗前用 `start normal` 或 `start no_draw` 清零并启用诊断；`set` 切换模式并保留累计数据，`reset` 仅清零，`status` 只读，`stop` 结束并恢复正常绘制而保留回执。模式不写 INI、不控制监视器可见性；先通过玩家等价入口打开监视器。两种模式都执行同一监视器状态刷新、采样、输出归属、PresentMon 心跳和设置维护；`no_draw` 仅省略实际 ImGui 监视器绘制及其窗口焦点请求。该临时控制不进入普通候选。

回执 `state` 保留 PID／创建时间；`probe` 中 `frames = draw_frames + skipped_frames` 是到达绘制边界且完成记录的唯一 ImGui 帧，隐藏窗口、重复回调和发生控制切换的跨界帧不计。累计 `prep_wall_ns` 包括绘制前后监视器自身准备/维护，`draw_wall_ns` 仅实际 `DrawRuntimeMonitor` 调用；`*_thread_cpu_100ns` 为 Windows 当前线程 CPU 计时（粒度较粗；短作用域的 tick 归属可能使累计 CPU 时间超过墙钟，不作精确阶段成本），`*_thread_cycles` 为线程实际 CPU cycle 数，不以固定时钟换算毫秒。按 `cpu_samples`、`cycle_samples` 与 `frames` 核对时间覆盖，`missed_samples` 指无法无等待提交的样本；同场计量采用无漏采的窗口。测量中不轮询接口，窗前后读取累计值，比较同场的官方上屏数据；ImGui CPU 调用时间不含 ReShade 后续 GPU 合成／送显。结束或异常时调用 `stop`。CPU 定向测试验证真实监视器回调与模式切换，实机开销需另验证。

在线更新使用 `Client.online_update(action, ...)` 或 `tools/dev_control.py ... online-update <action> [JSON值]`。`status` 读取更新快照，`check`、`download`、`choose_directory`、`open_directory`、`open_release` 调用玩家面板相同的正式业务入口；`auto_check` 接受布尔 `enabled`，`download_directory` 接受绝对目录 `directory`。命令请求受理与检查／下载完成分开查看，使用 `update.busy`、`check_state`、`download_state`、错误和 `completed_path` 跟踪结果。它不受 NR 开关或画质事务限制，设置由独立帧回调保存到 `[RenoDX.DLSS5.Update]`；DEV 只提供脚本通道，普通构建共用更新功能。

HDR 复核可用 DEV 的 `hdr-roi-capture` 调用 H0 菜单同一帧的 ModelTrace（ROI）。先用已有受保护实机流程将 ReShade BasePath 指向本轮 D 盘项目 `tmp/` 目录，等待实际 HDR Present NR 工作；命令不改 INI、画质、截图设置或 NR 开关。

```powershell
python -B tools/dev_control.py --pid $gamePid --process-created $created hdr-roi-capture arm --roi 100 200 256 128 --capture-id hdr-check-1
python -B tools/dev_control.py --pid $gamePid --process-created $created hdr-roi-capture status
```

`--roi` 是实际背缓的左、上、宽、高整数像素；坐标为零起点。`armed` 是请求接纳，读数应核对 `capture.capture_id`、`serial`；`written` 才表示成对图像、必需平面和元数据已完成导出。`capture.meta` 返回本轮 `DLSS5 Screenshots` 下的元数据路径；相邻文件保存该帧 NR 前后 ROI、各 Pass 和 HDR 提交流程的浮点数据及原生打包数据（DX11 原生接收面按实际合同写出）。检查元数据中的捕获有效性、平面状态及提交证明；不完整、GPU 未确认或未取到合格的 HDR Present 都保留原请求 ID 和错误原因。

Mafia 单 Pass Upscaled 的恢复诊断使用独立请求 `inline-restore-roi <绝对目录>`，协议操作为 `inline_restore_roi`，字段为 `output_directory`。它只布防一次求值，不提交画质设置或切换接入点。目标目录须为 D 盘本项目 `tmp/mafia-same-frame-roi/<capture_id>/` 下尚未创建的批次目录，`capture_id` 使用英文字母、数字、连字符或下划线，最长 96 个字符。请求接受时冻结目录；目录无效或写盘失败会报告失败，不使用游戏截图目录。

这条诊断的状态、API、取样插点和热路径判断全部受 `NR_NEXUS_DEV_CONTROL` 编译条件保护。普通发布构建关闭该选项，保留原有结构、函数签名和调用路径；开发构建才包含采集能力。认领一次合格求值后新增四次 `CopyTextureRegion` 和八次复制前后的资源状态转换，净原码为 175,392 字节；READBACK 还包含行填充与堆分配对齐。它复用已有求值、提交与完成证明，不新增模型调用或渲染线程等待。实机 GPU 拷贝耗时及帧时影响尚未测量。

```powershell
# 仅在另行授权并核实 PID／创建时间的实机窗口中执行。
$taskRoiDirectory = [IO.Path]::GetFullPath((Join-Path $PWD 'tmp/mafia-same-frame-roi/indoor-001'))
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 `
    inline-restore-roi $taskRoiDirectory
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 status
```

保持原室内机位、K 请求、HDR Proxy 和 NR On；采集合同固定为 3840×2160、legacy codec 2、RGBA16 UNORM、单 Pass Upscaled。三张颜色面 `original`／`post_resolve`／`post_restore` 的 ROI 为 `[1936,2088)×[1106,1154)`；`restore_blocks` 为块坐标 `[60,66)×[34,37)` 的真实 RGBA32F 统计。四份同名 `.raw` 共 175,392 字节，均为小端紧密行；`capture.meta.txt` 记录同次求值序号、recording、实际恢复参数与提交完成凭据。请求接收与最终落盘分开查看：用 `status` 中的 `state.inline_restore_roi` 跟踪结果，最终核对 `written`、侧车 `capture_valid=1`、四面齐全及 GPU 完成、输出写回、桥接回拷记录。失败或缺面不从下一帧补齐；连接结果不明时仍只查询原请求回执，不重复布防。请求设有 30 秒期限，并沿用已有提交完成检查的有界失败处理。

后续分析先确认目标轮廓确实位于 `post_restore`，再用实际块统计按恢复 Shader 插值，比较恢复前后 RGB 扣减和跨门槛位置。当前诊断入口不改变恢复算法；只有同帧数据满足判据才能归因。该入口不新增 NR 开关、双 Pass 或 Present 对照要求。

开发状态还包含输出 FPS 的来源、有效窗口、generation、FPS／MAD 及请求／观测倍率；无效或过期测量为 null。
`adaptive_caches` 分开报告物理槽、逻辑尺寸、Feature 的 Create 容量与就绪状态。Python 客户端的
`adaptive_feature_experiment(0|1|2|3)` 专用于默认关闭的容量实验，不是 INI 设置：分别请求关闭、已有容量复用、
三槽上限容量、上限容量按需准备。模式 3 只准备控制器当前请求的候选；首次请求的冷 Create 仍在前台。
请求只在 NR OFF、真实资源已释放且配置空闲时接受；实验取证应临时使用现有
`NRDisableRelease=1` 和 `NRWorksetFreePolicy=0`，结束恢复原值。DEV 的 `set NRDisableRelease 1` 复用正式配置校验和保存路径；策略接受后仍须等待 `disabled_resources_released=true`，接口不制造资源释放证明。模式请求不等于实际准入，仍须检查槽、容量和 GPU 完成。

Bridge 两档接入使用独立的 DEV 请求：`Client.bridge_adaptive_experiment(True|False)`，
协议为 `{"id":"bridge-enable-1","op":"bridge_adaptive_experiment","enabled":true}`。
开启和关闭都要求 NR OFF、资源已释放、配置空闲；它不写 INI，也不替用户改动其他设置。
`state.experiments.bridge_adaptive_experiment` 与 `identity.experiments` 返回请求开关，
`bridge_adaptive_evidence=requested_enabled_not_activation` 标明尚不能据此判断执行。
实际每源仍只接纳两档全预备、Upscaled 单 Pass、可信 FG Off、x2 Off 和有效来源代际；
接口不会制造 FG Off 或 snippet 初始化成功。关闭流程先沿现有 NR OFF 收尾，待释放凭据成立后请求 false；
释放未完成时保持原请求状态。该通道仅编入 `NR_NEXUS_DEV_CONTROL` 开发候选，普通 Publishing 不含入口，
不是玩家兼容开关；`status`／原 ID 回执查询及同一 deadline 的规则与其他开发请求相同。

内部两档 x2 接线复用 `Client.edit_reuse_adaptive_experiment(True|False)`，协议为
`{"id":"edit-reuse-enable-1","op":"edit_reuse_adaptive_experiment","enabled":true}`。
它沿用上述双向 OFF／释放／配置空闲门禁，仅改变 DEV 实验请求；启动配置 `NREditReuse`、默认值和生产准入不变。
该组合仍限原生 D3D12 Upscaled、FG Off、单 Pass／单输出和两个完整预备档。
`state.edit_reuse` 返回请求开关和进程级刷新／复用／回退计数；`adaptive_caches` 中的 `source_frame`、`trial`、
`sampling` 分别反映源序号、试档状态和已完成采样。统计有效时 `median_us`／`mad_us` 是每源完整 NR 链成本，
x2 先平均相邻两源再统计；未满窗口或过期时为 null。请求、计数、已完成成本和实际档位须分别判断。
输出 FPS 沿用真实 `Present cadence estimate` 或 `XeFG SDK output estimate`，两者均不报告显示器扫描完成。

固定100% Upscaled与FG On的DEV实验使用`Client.edit_reuse_fg_experiment(True|False)`，协议为
`{"id":"edit-fg-1","op":"edit_reuse_fg_experiment","enabled":true}`，同样要求NR OFF、资源已释放及配置空闲。
它默认关闭，不写INI；仅在真实SR成功后的单Pass路径接纳已观察的FG On环境，保持原尺寸、颜色、运动、历史及提交保护。
`state.edit_reuse.fg_environment`的provider为1（native DLSS FG）、2（XeFG）或0（未观察），context／generation用于缓存切换失效，
不是源到FG的像素交接证明。`state.edit_reuse.sources`按source／pass报告源序号、尺寸、锚点代次及复用状态，
明确属于录制状态；须与GPU完成、实际FG输出及同帧作用证据分别核验。原XeFG单Backbuffer Present路径与Off两档实验保持各自准入。

从关闭切换到开启该DEV实验时，会同时准备一次`state.edit_reuse.fg_observation`有界观察；相同请求或重复开启不重置它。
采集稳态时可调用 `Client.fg_execution_observation("arm")`，在 NR 运行中重新准备独立的观察代次。该操作只重置诊断快照。
`stop` 封存当前观察，`status` 读取同一快照。若含缓存回执的状态超过管道限制，`events_in_status_without_receipt=true` 表示完整事件可从无回执的状态查询读取。
独立观察从下一次实际成功的 SR 开始，最多覆盖四次成功 SR、64 个事件。它将 `source_success` 与录制了 NR 写回的 `sr_copyback_recorded` 分开记录。Present 路径也能从成功 SR 开始。
旧实验的观察从首个合格 SR 写回开始，保留原来的四源帧窗口。停止后可读取已封存的快照。
记录区分SR写回、native FG调用与返回、XeFG实际转发Tag及Proxy Present；返回事件用`call_id`关联本轮入口。
`xefg_constants` 按原 SDK context、epoch 和 Present ID 记录实传 `frame_time_ms` 及返回码，保留零值及失败调用。
`sr_queue_submission` 按 list ID 和录制代次匹配已观察的 SR 写回，记录原生队列和列表接口、批次位置、reservation index、首笔标志及该批 Signal 的 fence、value 和结果。
该事件的 `execute_entry_ns` 和 `execute_return_ns` 围绕 CPU 调用 `ExecuteOrdered`。当 `forward_calls` 大于 1 时，同一段覆盖多个真实转发调用。Signal 结果用于定位提交，GPU 退休另取队列证据。
`api_return_ns`采样在实际调用返回后，`observed_ns`是随后记录事件的时刻。native的`environment_generation`仅是已观察的FG环境修订代次。
资源的规范身份或录制身份不可用时明确标记，未读到的FrameID为`null`；可读FrameID只表示SDK参数读取成功，尚未证明它与SR序号对应。
native颜色记录包含Backbuffer、HUDLess、UI及UIAlpha的身份。XeFG区域声明和无有效列表契约的Tag不会被当作可解引用的命令列表。
录制的 `reshade_base` 仅在宿主成功解包已知 ReShade 代理时出现在状态中，值为原生命令列表接口地址。资源规范身份另用 IUnknown，Streamline 接口面保持独立。
这些CPU观察不包含GPU完成或像素交接结论，首个SR帧之前的Tag前缀也未覆盖。源／FG环境代次变化会停止观察；缺少返回或未读到颜色角色时保留缺口，不根据临近时刻关联来源。
离线关联使用 `python tools/game-test/fg_timing.py --trace trace.json --observation observation.json --output timing.json`。
`observation.json` 保存 `Client.fg_execution_observation('status')` 的完整 JSON 回执，包含 `state.pid` 和 `state.edit_reuse.fg_observation`。工具核对进程身份后关联提交；溢出、缺字段和无法唯一关联的结果保留为未知。SDK 区间末次启用状态与完整区间的状态覆盖分别记录，缺状态样本时不估算整窗 SDK 帧率或倍率。
`NRGpuTimers=1` 的 DEV 版在 `NRNexusXeFGGpu` 提供者启用时记录 `Dx11NrBridgeGpuStages`。该事件来自已完成的单次命令列表读回，保存同帧来源、桥返回围栏及值、GPU 时钟校准，以及整个 NR 链和各遍 Evaluate 的原始时戳。用 `SourceGeneration / SourceSequence` 关联同窗 `Dx11ApplicationPresent`，用桥返回围栏值和实际等待对象核对 DXGI 侧。Evaluate 区间含驱动调度和该遍标记之间的工作，实际颜色写回与扫描另取凭据。

核对 DX11 Present NR 共享纹理时，用 `build-filtered-reader.ps1` 构建读取器，执行 `read-vfg-etl.exe <etl> <pid> <新建的输出.xml>`。普通 HDR 路径在提交 DX11 回写后发出 `StandaloneXeFGNrCopy11`，其中 `DirectHdrCommit` 表示最后一次编码直接写入桥的共享输出。结合 `Completed`、`OutputReady`、`PassMask` 核对，并在原始 ETL 中按桥返回围栏关联 GPU 时戳。视频处理路径在 `Dx11ApplicationPresent` 中用 `SharedVideoOutput` 标记视频处理直接写入当前帧槽的共享纹理，用 `SharedVideoHandoff` 标记后续特效写回该槽后直接交给消费者。需要再复制到物理窗口时，只有前者为真。事件反映录制及交接方式，GPU 完成和实际显示仍分别检查。

普通 DX11 无前端、无 FG 接管时，DEV 时序采集通过 `Dx11OrdinaryApplicationPresent` 记录应用帧身份和 ReShade 的 Present 至 FinishPresent 回调区间。`fg_timing.read_vfg_trace(xml, pid, include_scene=True)` 只在同一进程、线程和交换链上匹配到唯一成功的非测试 DXGI Present 时将其计入 `application`。`OwnerEnterQpc`、`OwnerReturnQpc` 和 `Result` 取自原生 DXGI 事件。缺失、重复、与既有前端重叠的记录不计入基础帧。

在 `StandaloneVfgDx12Work` 中，`WorkerBeginQpc` 到 `InputReadyQpc` 表示工作线程开始到观察到输入围栏完成，包含等待、唤醒与通知开销。`InputReadyQpc` 到 `BoundAtQpc` 为输入绑定区间。零值表示未观测到。按源帧去重，避免对多次插帧或与其他线程重叠的区间重复计时。

`NRGpuTimers=1` 也发布 DX12 独立 XeFG 的 `Dx12NrPresentGpuStages`。用 `SourceGeneration / SourceSequence` 关联 `StandaloneXeFGDx12NrWrite.Epoch / Sequence`；GPU Begin/End 及 `TotalUs / EvaluateUs / EvaluationMask` 来自同一已完成的 NR 列表。GPU 时钟跨度含期间调度，并非所有 kernel 的独占 GPU 时间。

如果专门调查原游戏 Reflex API，可在未接管 Reflex 时（包括保留游戏原生补帧且 Nexus 选择自身输入的对照）同时开启 DEV 提供者 `NRNexusXeFGGpu` 和 `NRNexusGameReflexObservationControl`（`{170EC09D-DE31-4F42-85F1-8B8579381706}`，级别 5）后观察 `slReflexSleep`。`NativeFgReflexObservationAttached` 记录实际钩子安装数和时间；安装前的调用不可观察。用 `NativeFgReflexGameSleep.FrameToken` 关联游戏标记；仅出现 `OriginalSleepBeginQpc / OriginalSleepEndQpc` 的记录才代表本次直接透传，返回结果及 CPU 调用耗时与物理基础帧扫描分别计算。`NativeFgReflexGameOptions.CapUs` 是游戏送入的原始上限。常规路径的 `NativeFgReflexGameOptions` 和 `NativeFgReflexGameSleep` 在 `LimitKnown=1` 时提供最后成功配置的间隔 `AppliedLimitUs`，零为该设置未额外限帧。`LimitRefused` 记录请求被拒，仍应对照游戏原值和实际显示。被动观察、另一路输出器负责等待或已转交时均不能据此推断当前驱动上限。 对实际 pre-FG 链另有最多两次 `NativeFgReflexDriverSleepStatus`，从同一游戏命令列表的 D3D12 设备只读当前 NVAPI sleep 状态；只在 `NvapiResult=0` 时解释返回字段，与游戏 Ping8 和实际扫描各自独立。既有低延迟转接行为保持原流向。被动观察会使 Sleep 与 SetOptions 竞争同一把锁；常规 GPU/出屏性能采集不要开启这个观察提供者。专门对照请分别重启两臂，避免同一已安装 detour 的进程混用。

排查启动期的 `DXGI_ERROR_INVALID_CALL` 时，从首次 Present 前开启同一提供者。对同一 `Receiver`，用 `StandaloneXeFGRelayStatus` 的 `Generation / Attempt` 关联 `Dx11ApplicationPresent`，用 `Epoch / Sequence / PresentId` 关联导引和 Intel 回执。若出现 `StandaloneXeFGRelaySourceRejected`，对照同名的 `Previous` 字段核对倒序、重复或切换时钟。新前端按缓冲代次和应用尝试号核序，旧前端两项均为零时仍按逻辑源号核序。此事件只覆盖应用源顺序检查。

在 DEV 版采集同一提供者的 `StandaloneXeFG*` 事件时，按同进程、同窗口、`Epoch / Sequence` 和非零 `SrCapture` 关联本次 SR 捕获。运动与深度可分别取得。非零 `SrCapture` 不能单独证明两项都被使用。用 `NrEvaluate` 的 `Accepted / NativeMotion / NativeDepth` 和 `BoundMotion / BoundDepth` 核对各遍 NGX 调用的实际绑定。DX11 另核 `NrCopy11` 的 `TwinMotion / TwinDepth`、`BridgeFence / BridgeValue`、`ApplicationColor` 和桥 GPU 完成记录。DX12 用 `Dx12Source` 的 `SrCapture`、`SnapshotMotion / SnapshotDepth` 对照私有快照与实际 NR 绑定。`SrQueue / PresentQueue` 不同须核对 `GameWaited`（游戏已有 Signal / Wait）与 `PrivateOrdered`（消费前私有快照已完成或已安排队列同步）。`OrderedAssociation` 表示同窗有序关联。`SrOutput` 与 `FinalCopySource` 不同还要看 `SrReadTransition`，它只证明读状态转换，不能判定后处理的逐像素来源。用 `GuideSource` 的 `SrMotion / SrDepth` 追溯原始输入，并用 `ColorVersion`、`InputMotion / InputDepth` 和导引围栏与 `GuideAccepted` 对齐。后者记录 Intel 接纳的资源、运动比例、有效尺寸、抖动、深度方向和重置。同一事件的 `InputHudless / TaggedHudless` 和 `InputUi / TaggedUi` 分别是转存前资源与 SDK 接受的实际绑定；零表示该帧没有标记此图层，非零绑定不等于最终画质或 HUD 已被正确去除。前者的 `NativeOnly=1` 表示使用原生专用适配器，`EstimationAllowedSources` 为该上下文重置后允许估算的源累计数，不能换算成估算调用次数。`CameraDecision` 中仅在 `CameraValid` 时解读 `CameraDomain`，0 为场景相机，1 为原生 SR 输入配近似相机，2 为估算输入配虚拟相机。`ReadStage / FitCode` 保留相机读取结果。按 `PresentId` 继续核对 Intel 回执和实际显示事件，资源接纳本身不计上屏。

核对 HUD 图层时，在同一进程、窗口、`Epoch / Sequence` 内用 `ColorVersion`、资源与围栏关联 `GuideSource` 和 `GuideAccepted`。将 `SceneHudless / SceneEditedHudless`（发现的无 HUD 颜色及其 NR 结果）、`SrHudless / SrEditedHudless`（SR 后对应资源）与 `InputHudless` 对照，再核对 `TaggedHudless`。`LayerColorChanged` 表示本帧改变了图层色彩关系。`ApplicationColorSpace` 取 ReShade 枚举，`OutputColorSpace` 取物理输出 DXGI 枚举，UINT32_MAX 表示缺少该输出信息。`BaseFormat / HudlessFormat / UiFormat` 记录基础帧和实际标记图层的 DXGI 格式，缺少图层时为 0。仅凭 10 位格式或 SR 内部的 HDR 标记不能判断最终显示为 HDR。

DX12 使用 `SceneLayerDx12Take` 的 `LastWrite` 看最终绘制，`InputWrite` 看其所用离屏图像的写入。检查 `TrackedInputs`、`LocalOver`、`LocalSaved`、`Origin` 和 `Handoff`，区分发现覆盖、重用快照、按原着色器重绘和实际交付。`Quiet` 仅表示当前跟踪到的画面没有独立叠画，不能由此断定游戏没有界面。 配对 `SceneLayerCounts` 时使用相同 `Detector` 与 `Sequence`，并核对所在输出代次。完成栅栏回收后才报告比较的 128×72 采样格中当前差异 `Changed`、与前帧重合 `Common`、前帧差异 `Previous` 和非差异区亮度运动 `Moving`，不把回收当下的帧号代替被比较帧号。

要核对独立 XeSS-FG 实际收到的 UI 像素，给受保护的 `scene_feed_capture.py prepare --output-root <任务目录> --mode read --measure` 计划加 `--layer-pixels LEFT TOP`。取 64×64。每个样本在准备期向图层比较和实际标记两个位置各申请一次，开始计时前撤销未执行的请求。比较位置从画面左上角计算，标记位置从插值区域左上角计算。每对使用相同偏移和相同的 RGB10A2、RGBA8 或 BGRA8 UNORM 格式。该位置没有候选或标签、区域不可用时，不产生对应像素事件。仅在 DEV 明确申请并开启 ETL 时使用，不影响实际标签和设置。

用本节的 `build-filtered-reader.ps1` 生成读取器。将 `StandaloneXeFGLayerPixels` 按进程、`Context / Epoch / Sequence / PresentId / ColorVersion`、`TaggedHudless`、`Fence / FenceValue` 对应到 `StandaloneXeFGGuideAccepted`，检查 `Completed >= FenceValue`。事件内 `Pixels` 为十六进制，前后各 16 KiB，依次为实际代理背缓和 SDK 无 HUD 输入，按 `Format` 逐行解码。`SceneLayerInputPixels` 用相同布局记录进入图层判断的原画与候选。按 `Detector / Epoch / Sequence / Candidate` 对应实际观察，比较时先确认位置与帧身份一致。即使没有 SDK 标记也可能有候选。采集文件含游戏画面，按现有本地保护方式处理。缺少回执时不能由请求推断有无 HUD。

启用游戏原生补帧输入时，用同一 DEV 提供者在应用 Present 观察 `NativeFgGuideInput`（已选输入、最近一次 Streamline 模式请求／转发、当前实际前端）、`NativeFgGuidePacket`（交付前的同帧资源与参数；无 token 用 UINT64_MAX）、`NativeFgGuideSubmit`（本帧是否重置、读取提交与各自预热完成情况）及 `NativeFgGuideDelivery`（已提交的 M/D 和读取栅栏）。以 `Frontend / Epoch / Sequence` 关联后续 `StandaloneXeFGNrEvaluate` 和 `StandaloneXeFGDx12Source`，再核对插帧与实际扫描。仅有输入请求或抓取事件不计交付。FFX 路径的 `NativeFgFfxConfigure` 记录游戏意图、转发与实际返回，`NativeFgFfxPrepare` 和 `NativeFgFfxState` 对照 API 实例、帧 ID、资源声明、列表追踪及创建上限。旧 FSR 3.0 的 `NativeFgFsr30State` 对照实际 DX12 后端、创建／接管的上下文、开关与同帧 Upscale 已交付资源。游戏原生 XeSS-FG 入口的 `NativeFgXeState` 记录开关请求与转发、SDK 返回、原生资源标记、常量及 Present ID 回调累计值。`StandaloneXeFGIngressPrepare` 对照提交时的补帧资格、基础帧与可选层格式、无 HUD 和 UI 实际来源。`NativeFgNrAdmission` 记录游戏原生 DLSS-G 的 Present NR 首个准入或拒绝结果、显示输出归属和已记录 Pass，无需打开改变处理路径的实验选项。ETW 同线程的 NativeFgNrInputFrame 区分 NGX 和 SDK 观察到的帧标识，NativeFgTagConflict 列出冲突项的有效性和各实际资源匹配。ReShade 日志的 `XeFG input bind / receiver / destroy` 关联游戏上下文及其交换链交接与销毁返回。`NativeFgExplicitQueues` 记录最近一次 DXGI ResizeBuffers1 的队列、节点和返回码，`NativeFgPresentOwner` 用于对照该窗口当前背缓注册、源帧序号、独占送显资格和有效 Present。

游戏原生 DLSS-G 在 DEV 跟踪中用 `NativeGameMfgEvaluate` 记录每相 NGX 调用。按同一输出线程的 PCL 9/10 区间关联 `BeginQpc/EndQpc`、`MultiFrameCount/Index` 与 `NgxResult/Success`，用 PCL 11/12 和实际送显检查交付。仅首相读取相机 Up、Right、Fwd 的 XYZ，`CameraReadMask/CameraValidMask` 均为 511 才有完整有效值。开关读不到记为 −1。`DisableBufferBound` 只表示已绑定禁插缓冲，未回读 GPU 内容。

可选 DEV 字节观测：在同一 ETW 会话另外启用级别 5 的控制提供者 `{D8EF271F-103E-49D7-9242-6EAF3D38ABC0}`，记录仍在 `NRNexusXeFGGpu`。从 Evaluate 的 `DisableBuffer` 核对 `NativeMfgDisableCopy` 的源、目的、命令表和 `CopySerial`，后者标识原始复制的录制；`NativeMfgDisableSubmit` 只复用本来已发出的队列信号。`NativeMfgDisableMap.MappedByte` 在公开 Map 回调到达时读取原有映射的首字节，不在此处等待 GPU。若仅凭读回对象的调试名命中，`LastRecordedCopy=0`；没有同次提交和有效完成值时，保留来源未知。即使字节可见，Map 时观察也不等同于证明 SL 实际消费了哪个值；按实际线程和输出组核对最终提交，缺回调保留缺测。

启用上述专用提供者时，`SnapshotRecorded=true` 表示同一张原始命令表在正式单字节复制前，将相同源首字节另外复制到探针专用槽。`NativeMfgDisableSnapshot.GpuByte` 只在该录制已重置或销毁、仅见一次真实提交且其原队列 fence 已完成时读取，以 `CopySerial` 与 Map 对照。槽在源资源生存期内单调分配且不重用（每源 65,536 次）；无有效 fence、录制重放、设备移除、槽耗尽或采集结束前未完成均保留缺测。探针不改游戏的源、读回或禁插值，不新增队列提交、Signal、Wait 或 CPU 等待。

`Dx12ApplicationPresent` 用同一计时提供者记录各 DX12 独立前端的游戏 Present。以 `SourceEpoch/SourceSequence` 关联输出，`SlotBeginQpc→SlotReadyQpc` 包含颜色和 GUI 槽位的读者等待，`ClosedColorQpc→GuideResolvedQpc` 是应用源帧处理回调，`GuideResolvedQpc→OwnerEnterQpc` 是输出后端准备；`OwnerEnterQpc→OwnerReturnQpc` 则是后端 Present 调用。重试复用旧输入时准备字段为零。

同一提供者的 `StandaloneXeFGDx12GuideDecision` 在每个应用源首次由独立 FG 或 Present NR 查询 DX12 导引时记录一次。按 `Frontend / Epoch / Sequence` 关联后续交付。非零 `SrCapture` 是实际选中的捕获；拒绝时 `Candidate` 仅指同设备最新捕获，`Reason` 给出该候选首个缺失条件。先比较 `WindowEvaluations / WindowCaptures` 和 `SrHandle / SrGeneration / SrSequence`，再检查 `ReaderForwarded / ObservedSignals / GameWaited`、`SrReadTransition`、`BufferWrites / SubmittedWrites`、`FullCopy / OrderedCapture`。时间字段 `WindowBeginNs / WindowEndNs / LastSrNs / CapturedNs / ReaderSubmittedNs` 使用进程单调时钟，零为未观察到，提交时间取自 CPU 获得私有读票时。此事件发生在实际消费之前，继续用 `NrEvaluate / Dx12Source / GuideAccepted` 核对绑定与接纳。

如需核对实际交给 Intel 的运动和深度，在 DEV 测试中同时以 5 级启用 `NRNexusXeFGGpu` 和 `NRNexusXeFGGuideSampleControl`（`{01A278D6-0A16-7368-AC90-395E0C450105}`）。后者只控制采样。对零偏移、同尺寸 3840×2160 的原生输入，前者在标记命令的围栏完成后发出 `StandaloneXeFGGuidePixels`。以 `Epoch / Sequence / ColorVersion / Context / PresentId` 以及资源和围栏与 `GuideAccepted` 匹配。`Pixels` 依次是从 (1376,1096) 起 64×16 的归一化运动、标记运动和标记深度，分别用小端 FP16 双通道、双通道、单通道紧密排列。运动乘 `ScaleX / ScaleY` 后与相邻底帧的反向位移对照。没有样本时先检查格式、范围和采集窗口。此开关与估算路径已有的 `NR_NEXUS_DEV_XEFG_GUIDE_SAMPLES=1` 和 `OnlyNowGuidePixels` 相互独立。

`Association=direct` 表示同一资源或直接复制，`ordered_postprocess` 表示游戏对 SR 输出有读取记录且后处理按序提交。
DX12 在直达或明确复制关系不可用时会自动匹配主视图，不需要单视图设置。结合同一来源的资源代、提交和队列顺序及异步画面样本，近期仍匹配的样本可短时复用。
跨队列关联核对 `SrBatchEnd < MatchedSignal < CopyBatchBegin`、`GameWaited=1`、`OrderedCapture=SrCapture` 和 `Dx12Source.CrossQueueScene`。同队列且无整图复制时，核对 `BufferGeneration`、`ApplicationAttempt`、`ReaderForwarded` 和历史命名的 `Dx12Source.SingleViewSameQueue`。
场景关联与实际读写分列。判断图像来源时，另用受控的 SR 输出图案与成像结果。

`ReaderReused=1` 表示本次读票沿用已退役捕获槽的分配器、拷贝列表及私有纹理。该值只统计存储复用，本次提交仍须核对独立的 `ReaderForwarded` 和捕获序号。

若 `Reason=missing_sr_read_transition`，对照 `SrReturnedState`（交还游戏的 DX12 状态）、`WatchedNative / WatchedAlias`（原生地址与调用方地址）、`GameReadResource`（应用读取所用的资源接口地址）和 `GameStateBefore / GameStateAfter / GameBarrierFlags`。后面三项在普通转换时为 D3D12 状态和标志，在增强转换时将 UAV 前态换算为普通状态，后态为原始 AccessAfter，`UINT_MAX` 表示未观察到或不适用。SDK 自身恢复和单独的 split BEGIN 均不计入游戏读取。

`GameReadKind` 的 0 至 3 依次表示未观察到、普通转换、增强转换和游戏整图读取复制。`GameReadRecordedEarly` 表示工作线程提前录制读取，`GameReadOrdered` 才确认它按序提交。若为 `unordered_sr_read`，对照 `SrList / GameReadList / GameCopyList` 及两队同步，检查读取是否在 SR 之后且在最终复制之前提交。同一录制内多次从不同来源整图覆盖后备缓冲时，非直接关联以 `conflicting_copies` 拒绝。

游戏原生 Streamline 所有者上的自有 XeSS 录制，使用 DEV 的同一个 5 级 `NRNexusXeFGGpu` 提供者读取 `GameNativeXeFgPhaseCpu`。在同一个 SDK 工作线程内按实际 QPC 次序，将 `Phase / Count` 的记录与原始 NVIDIA PCL 的 Present 区间匹配；`List / Recording` 区分复用的命令列表。阶段字段依次为源几何校验、源槽取得、拷贝前登记、M/D/场景拷贝、HUD 拷贝、GPU 依赖、Intel CPU 录制及 HUD CPU 合成，零代表未执行。`BeginCycles / SnapshotCycles` 是本线程实际 CPU 周期，按原始计数比较，不当作 QPC 时长。`DescribeTicks / TrackTicks / BarrierTicks / CopyCallTicks` 是源快照各段合计的 QPC ticks，依次为纹理描述与按需分配、提交登记、状态屏障调用、实际 `CopyTextureRegion` API 返回耗时；并非拷贝已由 GPU 完成。这里的 `Generated` 只记录该相位命令已录制，GPU 提交/完成与真实扫描须另对同源凭据。

DEV 日志 native XeSS HUD input / native XeSS guide input 在对应几何准入拒绝首次发生时，列出实际 NGX 颜色／UI 或运动矢量／深度资源尺寸、格式、Mip、数组、采样数、声明及解析后的有效区域；只用于定位，不改变实际录制与准入行为。

DEV 日志 native MFG identity 每秒至多记录一次游戏原生 MFG 的倍率、历史 epoch、当前输出匹配及模型生成回执年龄，用于区分真实模型身份和同倍率送显；普通构建无此日志。

同一提供者的 `GameNativeXeFgPhaseGpu` 每四个有效源采样一次。事件仅在原游戏命令录制已退役并取到真实队列时发布，以 `Frame / Phase` 对应 Nexus 记录的同一 Intel 生成源，游戏无需提供 SDK Frame ID；`Begin → Snapshots → Model → Hud → Tail` 是实际队列 GPU 时间戳，`CopiedReal` 标注本相是否额外写回基础画面。

开启 DEV 的 `NRGpuTimers=1` 与同一 ETW 提供者时，`NativePreFgNrGpuStages` 记录游戏原生 FG 第 1 相借用命令列表上的已完成 NR 链。以 `List / Recording` 对齐 `GameNativeXeFgPhaseCpu`，再用同一队列的校准时间对照首相 GPU 时间戳。仅带实际 Evaluate 位的 `EvaluateUs` 有效；该耗时包含 GPU 调度，并非 NVIDIA 内部 kernel 独占时间。

在 DEV 版使用同一 `NRNexusXeFGGpu` 提供者可采集 `StandaloneVfgDx12Present`。按进程、线程、`PhysicalSwapChain`、`WindowGeneration` 和提交 QPC 区间关联同次 DXGI Present，再使用该物理链的显示事件确认实际翻转。`SourceEpoch / SourceSequence` 标识右端基础帧，`ReferenceSequence` 标识生成图的左端，`Phase=0` 表示基础帧，生成图的目标相位是 `Phase / Multiplier`。`ImageReadyQpc` 记录生成图已可读的时点，`CopyFence / CopyFenceValue` 用于关联背缓复制退休。`OnlinePixelWitnessAvailable=false` 表示该构建没有实时像素见证，缺字段保留为未知。像素见证缺失时仍可用唯一的 DXGI 与显示事件分别核对接纳和实显。判断图像内容须另有同图像素，缺显示事件则实显状态未知。

在同一 DEV 会话中，`StandaloneVfgDynamicGroup` 记录每个动态源组真正承诺的倍率、请求代和真实物理成功掩码；`BasePresentOrdinal` 为末 B 的实际提交号（零为缺少可归属序号，是否接纳看掩码与返回）。`Preparation`、`RefusedModes` 与 `BaseResult` 用于区别暖机、拒绝和仅基础帧。`StandaloneVfgDynamicWindow` 记录已结的两段同工况统计，`AcceptedFps`、基础帧龄和间隔均以唯一物理接纳为代理；实扫仍从同窗 Present ordinal 关联显示事件。普通构建不需要打开采集。

XeFG Auto 使用同一 `NRNexusXeFGGpu` 提供者的 `StandaloneXeFGDynamicGroup`。用同进程、`Owner / SourceEpoch / SourceSequence / PresentId` 识别本源和冻结的 `Intent / Committed`。掩码第零位是 B，第 1 位开始为实际 I；`CompleteRange=false` 表示尚无完整归属，不能把缺槽当漏帧。逐相 QPC 数组的零表示未观测；与已有 `StandaloneXeFGRelayPresent`／`StandaloneXeFGOutputPresent` 的实际原窗和调用 QPC 关联，再核同次显示事件。由 Intel SDK 报的提交数继续读取 `StandaloneXeFGRelayStatus`，不是该掩码。F11 的当前倍率和排帧方以同源真实提交为依据，与可见扫描分列。

`NexusLimit` 是本源使用的现有限额，`DriverProfileHint` 是只读线索，`ExternalLimit` 才是从独立原生返回确认的外限。软件 gate 已装或实际软件计时不表示驱动外限存在。`GoalSource` 区分手填软目标、已确认外限、现有 Nexus 限额和刷新参考。`Decision / NextIntent / NextDesired` 记录这个源被处理后真正发出的变更或闭窗决策；旧意图晚到仍保原身份。普通构建和决策不依赖该事件。

同一 DEV 提供者还可核对 XeSS-FG 的两项可选能力。按相同进程、窗口、源代次和序列关联。

- `StandaloneXeFGTensor` 的 `Launches` 和 `SubmittedLaunches` 分别在命令列表正常关闭、底层队列接收返回后累计。按同一上下文计算增量，遇到重建须分段。结合 `Fallbacks`、真实围栏和输出像素判断，提交数不能替代 GPU 完成时间。
- `StandaloneXeFGOutputPresent.IngressBase` 为真时，2× 的 I 已进入快照，完整组已确认，实际基础帧使用同源入站颜色。`HandoffQpc` 取这次 I 的回调，`Sequence` 仍为组尾 B 的序号。用 Intel `ProxyPresent` 和 `DxgiPresent` 的 `PresentMonFrameId` 独立核对迟到的 B，不能再把它计作一次物理送显。
- 通过 DEV 的 `StandaloneXeFGStreamline` 比较进入私有代理前后的 `SourceSync / SourceFlags` 与 `ProxySync / ProxyFlags`，`VSyncSupported` 是 SL 返回的能力。游戏自带 SL 的 `NativeGameMfgVSync` 只在 VRR 样本更新时发出。`RequestVSync` 表示本次提升请求，`Handled` 表示插件接管，`DriverIntervalUs` 为驱动的基础帧周期，`ReflexLimitUs` 按输出帧计。应用控制时 `DriverVSync` 可以为 0。对照实际刷新率、FrameView 送显与丢弃记录，勿按这些请求或下层 DXGI 参数推定同步生效。
- Streamline 的 `StandaloneXeFGOutputPresent.PresentEnterQpc / PresentReturnQpc` 包含会话提交和输入退役。要测 NVIDIA 代理本次真实调用，使用 `StandaloneXeFGStreamline.ProxyPresentBeginQpc / ProxyPresentEndQpc`。没有实际调用时两值均为零。
- `StandaloneXeFGSdkPaceSpan` 在 DEV 版的已验证 Intel 运行库接入中记录未安装独立驱动控制器时，Intel 内部排帧调用自身的 `BeginQpc / EndQpc`。按生产线程与生成相位关联虚拟接收者的回调，区分 SDK 的同步等待、快照准备和 Streamline 的物理送显。此事件不修改排帧，不记录玩家输入。
- `StandaloneXeFGStagedSourceUnavailable` 记录暂缓接收下一源的原因。按 `Output` 对齐已有快照／输出事件，用 `Confirmed / Enqueued / Submitted` 区分 SDK 回调未齐与已入队；`Pending` 是仍在软件输出队列或送显调用中的图像数。它不表示物理画面已上屏。
- DEV 的 `PresentColourBypass.Reason` 区分普通 Present 未执行 NR 的原因，例如缺少 SDK 交接、写入权撤回或本帧由原生补帧处理。配合同线程基础帧事件判断。退出时在 ReShade.log 的 `Streamline output close` 核对私有 SL 关闭前是否仍有 NR 工作待退役，游戏持有 DLSS 时同时核对最后一次释放；`Streamline output creation failed at` 给出私有 SL 失败阶段、SL 返回值及 HRESULT。
- `StandaloneXeFGStreamline.Reported` 是相邻两次 SL 状态查询间的报告数，包含基础帧。`Confirmed` 要求代理 Present 成功、SL 状态和数量匹配，且同组相位全部由提供方记录。重置前后该报告数可能与同一令牌下的实际调用次数不同。逐组核对时，按 `Token` 关联 NVIDIA 标记和同线程的底层 DXGI Present，再按目标窗口与提交序号确认实际翻转。
- `NativeDLSSG=1` 表示 NGX 原生求值。`NativeDLSSG=0` 时，`ColorOnly=1` 表示 VFG 颜色输入，`ColorOnly=0` 表示 XeFG 路径。VFG 的 `PackedOutput=1` 表示直接从输出缓冲区读取。游戏已启用 Reflex 且私有 SL 负责等待时，`NativeFgOutputReflex` 登记让出等待的游戏帧，实际等待见同段的私有 SL 区间。DEV 版在 ReShade.log 中以 `Streamline output:` 记录私有输出 SDK 启动和运行信息，普通消息及警告/错误各限前 128 条。用 `RecordedMask / Evaluations / Rejected / Incomplete` 检查提供方。Auto 的 `StreamlinePresented` 单独记录这组报告数，不填造逐相 DXGI 时间。`EarlyReflex` 标记提前开始的 Reflex 区间。`SleepBeginQpc / SleepEndQpc` 记录同一令牌的 Reflex 等待区间，`SubmitStartQpc` 记录渲染提交标记时刻。只比较有效非零值，按 QPC 频率换算。这些事件无法给出游戏采样时刻或端到端延迟。系统侧送显分析另核对实际翻转及驱动延时。

原窗备图的同一 DEV 提供者还记录 `StandaloneVfgOutputPrepare`（开始选择、取得背缓和录制槽、探针自身、录制颜色/GUI、Close、Execute、信号返回的 CPU QPC），以及实际尝试 Present 的 `StandaloneVfgOutputChoice`。提前备图时这两次选择可不同。`FrameGpuStages` 的 `StageGroup=4` 是 VFG 原窗输出列表：同一进程、源代/序号、已认证的复制围栏及值匹配后，`(Gpu1−Gpu0)/Frequency` 为色彩复制/解包，`(Gpu2−Gpu1)/Frequency` 为后续 GUI 区间（须核 `HasGui`）。GPU 原始刻度通过该事件的 CPU/GPU 校准点换算；仅在槽复用且其围栏已完成时读数，不等待 GPU。缺样、无法匹配或回退围栏另记；CPU 的 Execute/Signal 返回、GPU 执行结束与实际翻转分别计量。

Frayxel 的 DEV `NRNexusXeFGGpu`（同一提供者）包含 `FrayxelSourceBatch` 与 `FrayxelGpuBatch`。后者仅在采集已启用、实际 SDK 录制提供完整非重置插帧组、且所属列表的实际 GPU 完成围栏和借用列表退役凭据满足后才发出。按同一 `Producer/Epoch/Sequence/FrameId` 对齐源记录；按 `RecordQpc` 归入实机场景窗口，不按延迟发出事件的 QPC。`(GpuEnd−GpuBegin)/Frequency` 是在真实生成命令列表上记录的完整 SDK 批次 GPU 时长（包括 SDK 内部历史拷贝，不含之前输入格式复制、之后 BGRA 打包、相位送显复制或 CPU/队列等待）；`FrequencySource=sdk_lane_same_device_type` 明确频率来自与借用列表同设备、同类型的 SDK 配置队列，不提供未知内部 Streamline 队列的 QPC 校准。统计 `Accepted=1`、有效掩码完整的样本，同时保留质量档、尺寸、队列类型与实际 `RequestedPhases`；未及时退役的尾组或关闭采集的记录作为缺样，不推算耗时。该时长与最终显示组、玩家输入延迟分别计量。

用 `SourceArrivalQpc` 和 `Preparation` 对齐源帧进入原窗与派发结果。`InputFence / InputFenceValue` 标识同组最终色输入，`ImageFence / ImageFenceValue` 标识生成图的 CUDA 信号，`ImageFenceCompletedAtPresent` 记录交图时观测到的完成值。`Phase=0` 的 `PhaseCloseQpc` 记结组时刻，`PhaseCloseReason` 区分真实帧接纳、真实帧失败、逐相处理完毕、期限已到、无可用时隙和输出失败。`PhaseDeadlineFromArrivalUs` 与 `PhaseTargetFromArrivalUs` 分别记录该组期限和最近所查相位的目标。

`ProductPlayoutPreferredAdvanceUs` 记录可读插帧利用前一基础帧的物理提交时间择时时，比原名义最早提交时刻提前的微秒数。正值随该次物理调用记录。实际换图提前量需再按相同画面的扫描时刻计算。旧轨迹的 `UsedRollingPlan` 继续按原字段解读。

`LastWaitPhase` 和 `LastPhaseWaitWakeQpc` 标记呈现线程最后一次相位等待返回。归约中的 `worker_phases` 以同进程、同代和同一输入围栏及值关联，保留 SDK 提交、输出可读、相位发布和退休 QPC，即使工作线程在 B 提交后才完成。历史记录若含端点检查时点，仍按原字段解读。时点为零或缺值表示该点未观察。GPU 输入完成仍用围栏观测或 GPU 事件核对。

`BasePreparedQpc` 标记真实帧复制提交完成的 CPU 观测时间。结合 `BaseTargetFromArrivalUs`、`BasePacingWaitUs`、物理调用与显示时间，可以区分备图成本、尾相等待和显示队列耗时。允许撕裂时，`PhaseFeedbackOrdinal` 或 `PreviousPhaseReportedOrdinal` 表示原交换链已报告显示的前驱 Present ID。`PreviousPhaseReportedQpc` 是 CPU 读到该回报的时间，`BaseFeedbackProbes` 记录检查次数。`DeferredForPredecessorMask` 和 `SkippedForPredecessorMask` 标记已知前驱仍排队时的后相延候及跳过。实际显示时间仍以同 ETL 匹配的显示记录为准。

`InputReadyAtCloseQpc` 记录工作线程此前看到输入围栏达标的时点，零值表示缺少该观察。比较 `InputFenceCompletedAtClose` 与本组 `InputFenceValue` 可判断结组时输入围栏是否已达标，`UINT64_MAX` 表示设备移除。相位掩码的第 `i` 位对应时相 `i`。`ConsideredPhaseMask` 和 `RemainingPhaseMaskAtClose` 记录检查过和结组时尚未处理完的相位，`SubmittedPhaseMaskAtClose` 与 `ReadyPhaseMaskAtClose` 分别记录 CUDA 已接纳提交和图已可读。只有历史端点比较路径提供 `DuplicatePhaseMaskAtClose`，缺值保留为未知。`AcceptedPhaseMask` 记录物理接纳，`BusyPhaseMask` 记录复制或 Present 返忙。先返忙再接纳时，两项可同时置位。`WorkerFinishedAtClose` 标明生成任务是否已结，`LatePacingUs` 记录超出名义窗口后未换来插帧的等待和 B 超过源周期的主动等待。用同次采集的显示事件定位漏显。

离线归约已封存的 x64 VFG ETL 时，可显式传入过滤读取器，避免将整份跟踪展开为 XML。从 D 盘仓库根用 PowerShell 7 执行。构建使用 MSVC 14.44／Windows SDK 26100，可执行文件保存在 `.local/game-test/`，构建临时文件留在本仓库 `tmp/` 并按测试生命周期收尾。

```powershell
./tools/game-test/build-filtered-reader.ps1
$reader = (Resolve-Path .local/game-test/read-vfg-etl.exe).Path
& $pythonPath -B tools/game-test/fg_timing.py --vfg-etl $etl --vfg-pid $gamePid `
    --vfg-receipt $captureReceipt --vfg-etl-reader $reader --output $summary
```

将 `$etl` 和 `$captureReceipt` 指向同一场的原件，`$gamePid` 使用回执 PID，`$summary` 指向 D 盘任务目录。需要关联显示事件时可加 `--presentmon $presentmonPath`，PresentMon 同样直接读原 ETL。过滤读取器保留真实会话头、目标 PID 的 VFG 事件与 DXGI Present 42／43、55／56 的原始 QPC。也可用 `read-vfg-etl.exe <etl> <pid> <新建的输出.xml>` 单独排查。读取或解码失败返回非零，输入 ETL 只读。

`--cadence cadence.json` 接收同一 PID 的分窗记录：`phases` 每项包含 `name`、`start.ns`、`end.ns` 和 `sdk_intervals` 原日志行；相邻成功 SR 的 GPU 成本另由 `--benchmark` 读取。配合 `--service present-service.json` 时，分窗文件还须保留 `service_export.name`（原始 `control-mask-<pid>-<stamp>-<capture>.json` 文件名）及 `service_export.sha256`，工具先核对来源与内容再统计私有服务。与分窗文件同目录的 `<name>-display.csv` 可提供 PresentMon 显示事件；工具按同一 PID 及各交换链分组，显示间隔只使用 Present 与重建 displayed 时间都落在同一 QPC 窗的事件；`displayed_events_outside_phase` 单列排除的跨阶段事件。显示事件不标识逐张生成帧或物理扫描。
开始计时前先核对目标阶段的实际 NR 接受计数持续增长；x2 窗还须有实际刷新和复用增量。设置已应用的窗口可能仍在等待运行时切换，只有 SR 旁路的样本不纳入该阶段的 NR 性能对照。跨阶段对照先停止并导出前一份 benchmark；每份最多 16 个阶段标记（含初始 `unmarked`），转镜与静止窗口分批保存。
原受保护 `run-fg-acceptance.ps1` 入口的 `-XeFgGpuCapture` 可配合单 Pass A、Upscaled／Present 和 `-CaptureScript` 采集同场对照；四个 GPU 诊断键由安装事务备份并恢复。已安装 XeFGUnlock 时，`-XeFgExtensionLogging` 只打开该扩展的日志，配置也纳入同一事务，保留原倍率和节奏设置。记录启用配置与实际分支回执时仍须分开判断。

专用输出验证构建同时定义`NR_NEXUS_DEV_CONTROL`与`NR_NEXUS_TEST_FG_OUTPUT_PROBE`时，
`state.edit_reuse.fg_output_probe`报告实际SDK诊断调用回执：XeFG按真实模块／context调用仅显示生成帧及生成帧标记，
native在游戏本次已知版本的On选项中加入官方生成帧显示标志，保留调用方对象和其他字段。
局部识别图案独立于SDK显示诊断，普通DEV构建通过`fg_output_marker`的`action=arm|stop|status`显式控制；开启实验本身不启动标记。
标记最多覆盖128个合格源帧及3秒，区分刷新／复用；支持完成写回后的RGBA16F scRGB和RGB10A2 HDR10/PQ，保留alpha、ROI外画面及原缓存锚点。
源或FG环境变化、时间／帧数到限和资源准备失败均停止本次标记；关闭实验也会停止。它使用工作集的实际提交与退休，正式构建不包含此入口。
此专用构建的`fg_observation.events`仅序列化前16项并报告`serialized_event_limit`，给SDK回执保留管道空间；完整事件数量仍单独记录。
原 DEV 操作可显式传 `mode=foveated`，只给当前原生 DLSS-G 游戏的本机超分后 FP16 空间单 Pass 写回加标记。标记对应 SR 基础帧序号，与下方真实 SDK 读回配对；空间回退时无标记。原有 x2 操作不变。
SDK成功和标记录制不等于屏幕像素确认，XeFG生成失败还可能显示应用帧。软件像素验证沿用
`tools/run-tests.ps1 -Suite fg-native -NativeCase nr-fg-output-marker -SoftwareOnly -UiPreview None`，使用当前生成的shader；不运行游戏或模型。

统一 DLSS SR 的 DEV 核验沿用 `tools/dev_control.py` 的 `Client`。用 `set` 可单独提交
`NRSceneFeed`（布尔，默认开启）、`NRUnifiedDLSSSR`（布尔）、`NRDLSSSRMode`（0–7 的模式请求）、`NRDLSSSRPreset`（100 推荐，0 自动，10–13 对应 J、K、L、M）、`NRDLSSSRQuality`（仅保留旧版编辑档位，0–7）、`NRDLSSSRUnifiedRatio`（布尔）、`NRDLSSSRGlobalRatio` 或各档 `NRDLSSSRRatio…`。比例值为万分数，0 清除对应的比例覆盖，3333–10000 可指定。
在写入回执的 `state.settings` 读回本项。`client.sr_output_marker()` 只读，返回上述保存值 `settings`、`sr` 的来源、创建编号、
创建参数、实际输入／输出尺寸和执行计数，`driver` 的进程级覆盖反馈，以及 `upscaled_nr` 的本阶段累计计数。
`sr.runtime.available` 为真时读取实际版本号 `major.minor.patch`。`evidence` 为 1、2、3 时分别来自 NGX 同步加载报告、回调所在映像、特性模块，0 缺失、4 冲突。
`size_queries` 按 DLSS、FSR、XeSS 分列，逐档原值、返回值、边界和作用范围见[离线工具说明](../offline/README.md)。游戏可缓存、遍历或忽略建议。核实 `sr.render_confirmed`，再比较相同场景中成功调用的 `sr.render_width/height` 与 `sr.output_width/height`。
`ffx_queries.first` 保存进程内前 16 次有效的外层 FFX 查询。按 `mode`、`seen_create` 和 `calls` 区分初始推荐值与每帧范围查询，`ratio_modes`／`size_modes` 按原档累计。游戏可能在关闭某超分时仍为菜单查询其所有档位。
DEV 的 ReShade 日志中，`NexusVkDepthRoot` 按设备与 SR 输出尺寸统计同尺寸 DLSS MFG 窗口（`mfg_windows`）及已取得、尚未送显的图像（`acquired`）；`sr/motion/depth` 分别记录尺寸、Vulkan 格式、ReShade 用途掩码和本次录制内观察到的布局（-1 表示未知）。用于定位原生 M/D 缺失，实际消费以送显回执为准。

`vk_rejections.sites` 按来源、原因和资源保留最先出现的 32 组 Vulkan 转入失败及计数，`last` 是最近一次。重点核对 `reason`、`sdk`、`render`、`output`。资源 0–5 依次是颜色、运动、深度、曝光、遮罩、输出，−1 表示未指向单一资源。实际成功数仍看对应的 Provider 和 SR 增量。
`sr.game_mode` 来自游戏在原生 DLSS 创建或 XeSS 初始化时提供的档位，编号与 `by_mode` 对应。−1 表示未知，不能用查询频率推定。`sr.create_quality` 和 `sr.create_preset` 是 DLSS 创建时的档位和模型提示，可能与游戏档位或驱动最终选择不同。
`sr.ngx_preset` 是同次创建的 NGX Core 回调报告，`ngx_preset_override` 标明该回调是否确认已覆盖。仅在成功执行后使用。游戏管理的回调、缺失或冲突的报告保留 −1。
驱动值 −1 表示未确认，`ambiguous` 表示与 RR 共用的字段不能单独归属 SR。`reported_preset`、
`reported_mode` 和 `reported_ratio` 保留驱动原始字段。用 `sr.successes` 的增量核对执行，
再核对驱动是否有效、无歧义及相应覆盖标志。重建后 `driver.evaluated` 可能清零，不能单凭该位排除覆盖。
`driver.dll_loaded` 和 `driver.dll_selected` 分别表示驱动报告已加载和选用 SR 运行库。两者均为进程反馈，所选文件版本还要核对 `sr.runtime`。
对照 `ffx`、`fsr2`、`fsr3_dx11.combined`、`fsr3_dx11.upscaler`、`xess` 或 `xess_vk` 的相邻快照，`installed` 为本进程装钩成功次数，`created` 为超分创建或初始化成功次数。
`calls` 为外层超分调用，`forwarded` 为原实现，`attempted` 为尝试交给 DLSS，
`replaced` 为接管成功，`failed` 为接管失败。`ffx.seen_create`、`ffx.seen_dispatch` 覆盖所有描述符类型的
外层调用，`last_create_type` 和 `last_dispatch_type` 记录最近类型。计数可在一次调用执行中采到，须留意采样边界。

旧 FSR 2 的 `fsr2.dx11_interfaces`／`dx12_interfaces` 表示已确认的 SDK 后端。
`raw_delta` 为游戏传入值，`frame_ms` 为提交给 DLSS 的毫秒值。对照同一上下文的连续帧间隔识别秒制。
DEV 的 LastGasp 日志用 `[dx11]` 记录 NGX 创建、释放、换链和桥设备事件。按 PID 与退出标记分段，
即使进程返回 0 也须检查其后的异常记录。切换窗口模式不能充当设备销毁凭据。

DX12 独立 XeFG 从 `StandaloneXeFGDx12GuideDecision` 核对当前导引的来源、前端及提交顺序；
用 `Association`、`SrCapture`、`SrQueue`、`PresentQueue`、`MatchedSignal` 和 `OrderedScene` 区分同队列渲染、直接复制或游戏队列交接。
另查同源的 NR 完成、Intel 标记及显示事件。3× 需为同一源的两次插值及一次基础帧找到独立显示凭据。
对照 OptiScaler 时，`[XeFG] InterpolationCount` 和 `NRIndependentXeFGFrames` 都填插帧数，3× 均填 2。
还要核对 SDK 实际接受的数量和每组呈现顺序，记录降档。XeLL 标记成功与显示成功分开判断。

要核对游戏是否使用超分及 NR 写回，先采无图案的画面，再分别开启两个短窗口。
`client.sr_output_marker("arm", stage="sr")` 在 DLSS 成功后标记原游戏输出。DX11 在立即上下文
将 RGB 局部写回，允许关闭 NR。DX12 和 Vulkan 在单 Pass Upscaled 的 NR 读入前写回。Vulkan 仅支持游戏提交的内联路径，需要可写的原始输出视图。
`stage="nr"` 标记模型执行成功、即将写回的末级 NR 颜色，适用于 DX11／DX12／Vulkan 单 Pass Upscaled，
以及独立 FG 的单 Pass Present。后者要求已选中当前原生输入，只标记应用底帧。
使用整幅有效输出，线性支持 RGBA16F 和 R11G11B10F，SDR 支持 RGBA8 和 RGB10A2，PQ 支持 RGB10A2。
线性 SR／NR 标记用黑色 0 和按本次 NGX 预曝光缩放的白色 1，预曝光缺失或无效时按 1 处理。
若线性标记局部过曝，可在 SR 和 NR 两次 `arm` 时传相同的 `linear_white_scale=0.125`（命令行 `--linear-white-scale 0.125`）。
白点倍率范围为 1/4096 至 1，默认每次为 1，按 `marker.linear_white_scale` 核对。仅调低标记白点，保持像素判定标准、独立 FG 标记及 PQ、SDR 亮度不变。
DX11 直接标记要求 D3D11.1 立即上下文及 ClearView，DX12 标记要求工作纹理支持对应类型的 UAV 读写。
两窗均最多 128 个标记或 3 秒，调用 `client.sr_output_marker("stop")` 后保留最后状态，再采干净画面。
图案起点默认为有效宽度的 1/4、高度的 1/3。高光裁剪时可在两窗使用同一组非负整数像素原点，
例如 `client.sr_output_marker("arm", stage="sr", x=600, y=900)`。命令行沿用进程身份参数，
在 `tools/dev_control.py` 后传 `--pid <PID> --process-created <FILETIME> sr-output-marker arm --stage sr --x 600 --y 900`，
用 `sr-output-marker status` 或 `sr-output-marker stop` 查询或停止。坐标必须成对，越界时返回
`marker_out_of_bounds`，Present 按实际应用底帧尺寸在录制时检查。有效输出变小导致越界会停止写入。采样以 `marker.recorded > 0` 后
`marker.roi` 的 `x,y,width,height` 为准。图案为 8×4 格，每格 16×16 像素。每行低位在左，
SR 四行是 `B3 4E D6 99`，NR 为反码。`marker` 中 `recorded`、`nr_accepted`、`native_pairs`、`nr_copies`
分别统计标记录制、NR 接纳、接纳时实绑本次原生运动及深度、NR 写回录制。DX11 的 `bridge_copies`
单独统计桥回写应用纹理，原始资源与桥内的 DX12 副本地址可不同。
按 `token`、`api` 和 `source_generation` 核对 SR 来源。`output` 是 SR 输出，`application_color` 是实际回写对象。
DX12 Upscaled 记录直接使用的资源接口地址，DX11 和 Present 的原始资源使用 IUnknown 身份，
跨窗口不要只按地址配对。`format` 和 `hdr_mode` 是标记纹理格式与编码。
若 `present_nr` 为真，用 `sr_capture`、`epoch`、`temporal_sequence`
对齐 Present 选源及 NR 事件。屏幕前后对照和 GPU 完成另取证。判断底帧与生成帧上屏还需要结合
XeFG 的 PresentId、输出事件及 DXGI／DxgKrnl 显示记录。上方 WARP 用例覆盖标记像素和模拟调用。

**VSR 同一帧输入与输出**。在 DEV 构建中调用
`client.sr_output_marker("video_capture", output_directory=str(run_directory))`，
传入本轮受保护的 D 盘项目 `tmp/` 下已有目录。命令行对应
`sr-output-marker video_capture "<本轮目录>"` 和 `sr-output-marker video_status`，沿用进程身份参数。
按回执中的 `capture.capture_id` 轮询 `client.sr_output_marker("video_status")["capture"]`。
每次请求只读一帧，30 秒内等待录制、提交与 Present 接受。非阻塞重试沿用原帧。
`status=failed` 时读 `reason`，仅 `status=saved` 时使用 `directory` 指向的独立子目录。

`input.raw` 是本帧进入视频处理前的完整颜色，`output.raw` 是所有视频和 NR 阶段结束后的底帧。
两者可不同尺寸，按行紧排，不做色调映射。按 `metadata.json` 中 `input`、`output` 各自的
`width`、`height`、`format`（DXGI 枚举）、`row_bytes` 和顶层 `color_space` 解码 RGBA8、BGRA8、RGB10A2 或 RGBA16F。
按 `api`、`buffer_generation`、`application_attempt`、`slot` 配对。仅 `model.state=active` 表示本帧实际采用 VSR，
`model.level` 与 `sdk_result` 记录请求档位和 SDK 返回值，`nr_before`、`nr_after` 记录实际执行的 Pass 数。
`nr_motion` 标记实际写色时采用的运动来源。`native` 为游戏或 Mod 直接提供，`discovered` 为发现的游戏资源，`reconstructed` 为重建，`nvof` 和 `amd` 为估算，`neutral` 为中性输入。`none` 表示没有相应记录。
`guide_width` 和 `guide_height` 为 NR 实际引导网格。只有已提交 VSR 再等待光流时 `deferred_wait` 才为真，实际重叠时长需要 GPU 计时。
成功文件要求精确 GPU 围栏完成且 Present 返回 S_OK。屏幕可见性、插帧和性能需另行测量。
原始文件随本轮游戏测试产物统一收尾，性能测量期间不要发起采集。

**SDR 转 HDR 底帧与亮度统计**。DEV 使用相同的进程身份参数和设置提交入口。
`set NRHdrBackend 0|1|2|3` 依次选择关闭、RenoFX、RenoFX + HAnS、TrueHDR，
HDR 内部处理和实际送显格式由当前路径自动协商，无需配置输出编码。可用 `client.set("NRHdrPeakNits", 1000)`
等命令逐项提交。切换后读取 `client.sr_output_marker("hdr_status")`，
对照 `settings` 请求值和 `hdr` 运行状态。核对 `state`、`backend`、`shader_mode`、
`output` 和 `accepted`，待目标模式有新接受帧再采样。`hdr.output` 为实际确认的送显格式（0 未确认、1 HDR10、2 scRGB），不是请求值。首次启用 HDR 或改变需要重建交换链的渲染／补帧路径时，按实际状态重启游戏。
已升级的交换链热切到关闭时按参考白映射，保持原有 HDR 信号。原始 SDR 像素见该帧的 `input`。
测试原生 SDR 送显时先关闭转换再创建交换链，此时不会触发 HDR 底帧采集。
保留 `reason` 以区分原生／外部 HDR、准备中和实际回退。
`gpu_ms` 未测时为 null，`scratch_bytes` 仅计处理阶段记录的工作纹理。

| DEV 命令 | 用途 |
| --- | --- |
| `sr-output-marker hdr_status` | 查询上述状态及最近一次 HDR 采集回执 |
| `sr-output-marker hdr_measure "<本轮目录>"` | 单帧全图统计，仅保存 `metadata.json`，用于间隔采样 |
| `sr-output-marker hdr_capture "<本轮目录>"` | 额外保存按行紧排的 `input.raw` 和 `output.raw`，用于少量同帧复核 |

传入本轮 D 盘项目 `tmp/` 下已存在的绝对目录。Python 对应
`client.sr_output_marker("hdr_measure", output_directory=str(run_directory))`，也可将动作改为 `hdr_capture`。
HDR 和 VSR 一次只允许一项采集。按回执的 `capture.capture_id` 轮询 `hdr_status` 中的 `capture`，
仅在 `status=saved` 时使用 `directory`。30 秒内没有对应底帧或接受回执时检查 `reason`。
采集会产生两次纹理回读，正式性能采样期间不要发起。原图随本轮受保护产物收尾。

`nr-nexus-hdr-pair-v1` 的 `input` 是进入 HDR 阶段的底帧，`output` 是交给补帧或送显前的底帧。
按各自的 `format`、`content_color_space`（DXGI 枚举）、`width`、`height` 和 `row_bytes` 解码。
`color_space` 保留输入的应用声明或输出的物理目标；旧回执没有内容色域字段。
`content_color_space_source` 为 `external_effect` 时使用本帧已确认的外部效果输出域，否则沿用声明。
`stats` 按线性 Y 计算 `min_y_nits`、`mean_y_nits`、`peak_y_nits`，
另计 BT.2020 最大单通道、低于 0.01 nit、超参考白、非有限值及超色域像素。
超 BT.709／BT.2020 使用对应线性 RGB 的负通道，忽略 0.005 nit 或该像素 BT.2020
最高通道的 0.5% 之内的误差。SDR 按 sRGB 曲线和设定的参考白估算，PQ 按 ST 2084，
scRGB 按 1.0 对应 80 nit。没有有效像素时不报告 Y。核对帧内 `model` 和对应的配置快照。
仅在本次 GPU 围栏完成且 Present 返回 S_OK 后保存，`recorded_qpc` 和 `presented_qpc`
是 CPU 事件时间。生成帧、屏幕可见性、面板亮度及端到端延迟另行取证。

离线回归使用 `tools/run-tests.ps1 -Suite dev-control`，以及
`tools/run-tests.ps1 -Suite fg-native -DevControlMode On -NativeCase fg-consumer-capture -SoftwareOnly`。
后者的 HDR 配对用例使用 WARP 纹理、GPU 围栏和真实导出线程，模型与 Present 回执由测试模拟。
本机采集目录检查不通过时明确跳过配对用例。

普通DEV另有一次性`fg_consumer_capture`：`action=arm`要求当前NR开启、native FG环境和Upscaled入口，
提供绝对`output_directory`、1–80位ASCII字母数字／下划线／连字符的`capture_id`及`roi={x,y,width,height}`（最多256×192）；`action=status`读取终态。
它在真实NGX调用前捕获typed主颜色（优先HUDLess），返回后捕获typed `OutputInterpolated`，两者独立记录格式和尺寸。
只有实际录制、单次提交、Fence完成和读回写入证明齐备才导出有效raw；metadata区分API返回、GPU完成、插帧有效标志及展示状态。
当前读回不核验插帧有效标志或展示，`written`只表示这两块实际资源的ROI已完成复制。定向验证入口为`-NativeCase fg-consumer-capture -SoftwareOnly`。

同一DEV实验的native Upscaled单颜色、单Pass、固定尺寸路径可通过现有`NRControlMaskGpuCapture*`入口记录完整刷新／复用链GPU耗时，
导出的`scope=native_upscaled_inline_chain`与原ControlMask、XeFG service计时分开；逐帧基线也须开启实验并关闭`NREditReuse`。
按相同来源／代次的相邻刷新与复用比较成本，不能把NR调用次数减半直接当成总链成本减半。

DEV 两档 x2 另可接纳与当前 D3D12 源、真实来源链与 XeFG proxy 的嵌套 Present 关联及 context 代次绑定的成功
`SetEnabled(false)`。它保持原生 FG 声明不变；Unknown 自身不能准入。`state.edit_reuse.xefg_off_sources`
报告凭据及 provider 匹配情况；`source_link_reason` 独立说明来源关联状态，`reason` 说明关闭凭据状态。
设备接口查询结果与最近登记来源 Present 的线程 ID／SDK 嵌套深度也单独记录；这些字段本身不构成来源或 Off 凭据。
设备类型按返回对象实际支持的接口识别，GetDevice 请求结果与 D3D11／D3D12 QueryInterface 结果分开记录。
`returned_device_request` 为 11、12 或 0，说明被探测对象来自哪个 getter，0 表示未取得对象；GetDevice11 失败或为空时才改用 GetDevice12 返回对象。
未解包的规范 IUnknown 身份用于核对返回对象与接口是否一致，已知 ReShade 解包后的身份用于既有来源匹配；两种身份不能混用。未知与双接口对象不能自动取得 D3D12 准入。
`state.edit_reuse.xefg_device_observation` 在实验启用时独立报告唯一 SDK context 的设备诊断，即使尚无 SR 来源；它不提供 Off 或来源关联凭据，多 context 时沿用歧义状态。
DEV 的 `state.edit_reuse.xefg_off_events` 在同一实验启用时返回最多 32 条有序事件，以及 `last_sequence`、`overwritten`；关闭实验时为 null。记录仅覆盖 SetEnabled 调用边界和有效来源关联的建立／撤销，不逐帧追加。`declaration` 配对调用，`observed_ns` 是记录提交时间，END 的 `sdk_return_ns` 是 SDK 返回后相邻语句取得的单调时钟采样点，用于区分该采样点前后以及凭据提交后的撤销。BEGIN 的代次／来源交换链是调用准备时快照，END 的代次是提交后状态，两者的 `source` 均保留调用前来源观察；采样点与实际函数返回间的极窄时间差不作函数体内归因。
撤销事件保留被撤销来源身份，`link_generation` 为撤销后的代次；`source_entry` 给出触发 Present 的线程、方法、参数、SDK 嵌套深度和调用地址，非 Present 触发时显式为未观察。地址须结合本次进程模块范围离线解释。环形记录是只读诊断，溢出由计数说明，不参与 Off 准入或恢复旧凭据。
D3D12 可观察来源调用 proxy 或 proxy 调用唯一登记来源；内外调用都成功后才能建立关联，同设备及 proxy 自身不能替代嵌套证据。
共享方法钩子命中的未登记外层不充当来源，实际登记来源及 SDK proxy 仍须完整匹配。
SDK FPS 必须来自同一个 context 且当前观测为 Off。重建或重新关联会清掉旧编辑与成对测量。
公开配置请求或倍率 1 都不能代替关闭回执；可用已配置的 FG 快捷键触发实际 SDK 调用。
离屏原生 NGX 夹具无 Present 循环，其串行吞吐或合成 FPS 不可替代上述来源。

可信 FG Off 可以来自成功的 Streamline `SetOptions(eOff)`，或绑定当前 XeFG context／proxy、
D3D11 设备和源代次的成功 `SetEnabled(false)`。XeFG 路径要求关闭调用前后均能观察到同一个已创建来源；
重新启用、重建、来源变化或失败／在途调用撤销旧回执。默认 `enabled=false` 与配置请求不提供此证明。
`Bridge Adaptive XeFG Off receipt` 日志报告接纳及缺失原因；它不改写 `identity.fg` 中的 Streamline 声明。
实际游戏返回的身份和回调顺序仍须现场核实，不能以软件 SDK 替身的成功代替。

`set` 一次提交一个现有 INI key 和 JSON 类型值。返回 `confirmation_required` 时默认停止；只有明确使用 `--confirm`，或阶段请求显式写入 `confirmation_required=true`，才将服务返回的完整 `identity` 和 `changes` 原样携带到新请求，由服务复核提案。服务复用菜单的配置缓存／持久化提交语义，受保护 runner 在退出时恢复原文件。不能把接口配置当作临时无副作用事务。`status` 遇到 `available=false` 且原因为 `runtime_busy`／`configuration_changed` 时，只在同一 deadline 内重试读取。连接失败或 `outcome_unknown` 后仅以 `status(query_id=<原请求ID>)` 查询 `receipt`，不会自动重放设置；deadline 内没有明确回执则抛出 `OutcomeUnknown`，可另用 `--query-id <原请求ID> status` 核查。

collector 在每个 active 阶段先读状态，仅在 NR 关闭时请求 `NeuralUplift=true`，再设置 `NRHookPoint`（0 Upscaled／1 Render／2 Present）、所需 `NRPasses` 及第 2–4 层的 `NRPassNStage`（1 Render／2 Upscaled／3 Present，0 为继承）。依赖改动与危险阶段确认由服务生成提案，不在客户端复制菜单规则。接口模式的多层请求须提供从 Pass1 开始连续完整的 `expected_plan`；省略时为单层 Pass1。请求、实际 `changes` 和回执 `state.settings` 写入 `static-events.json`，随后仍等待当前完整计划和新序列的成功 `last_nr_evaluate`，才记录 `stage_observed`。赋值只提供配置证据，API 成功单独记为 API 证据；GPU 完成只读取 snapshot 的 `completion.current`，collector 不由配置或 API 成功推导 GPU 完成或图像质量。

目标副本可进一步设置 `static_capture.stages`，按顺序自动执行三至四个阶段，免去外部脚本逐次写入 control 文件。例如：

```json
{
  "dev_control": true,
  "stages": [
    {"label":"baseline","expected_stage":"Upscaled","expected_plan":{"1":"Upscaled"}},
    {"label":"render","expected_stage":"Render","expected_plan":{"1":"Render"}},
    {"label":"present","expected_stage":"Present","expected_plan":{"1":"Present"},"confirmation_required":true}
  ]
}
```

将这些字段合并进目标已有的 `static_capture` 预算对象；阶段 label 必须唯一。全部阶段观察完毕后自动进入 cleanup，请求 `NeuralUplift=false`，记录 `applied`／`unchanged` 回执及实际关闭状态。接口模式随后读取新的 status，要求 `settings.NeuralUplift=false`、来自真实 overlay 事件的 `overlay_open=false`，再等 cleanup 开始后新增 OFF 日志并采集截图，以 `API_OBSERVED_OVERLAY_CLOSED` 记录关板证据，无需外部写入手工完成文件。overlay 仍打开时持续等待至有界清理截止，不自动发送 Home 键。`disabled_resources_released` 单独记录，不由 OFF 或 API 回执推导 GPU 资源释放。父进程观察到采集脚本零码退出的完成门禁保留；显式玩家 UI 验收模式仍要求主代理观察画面后填写 overlay closed／`nr_off`。`static-control.json` 的手工阶段请求、取消与完成入口保留。少量菜单开关、确认框和 overlay 开关的实机 smoke 仍由主代理按当次授权验收。

在已获授权的原受保护入口同时使用 `-TargetPath "$taskRoot/target.json" -CaptureHoldSeconds 600`。副本按原目标启动／载档预算加退出预留派生 `run_timeout`；启动120＋载档120＋采集600＋退出60秒时为900秒，原默认420秒不足。`static_capture` 专用字段记录本轮预算，collector 拒绝 Hold 与副本不一致或 overall 不足；从 ready 时间扣除已耗时间，以 Hold 减退出预留得到采证截止时间。候选、备份范围和输入／确认路线在启动前备齐，运行中只做约定阶段及进度核验，长日志和源码归因放到退出后；只安排本轮必要的三个阶段，有结果立即收尾。

仅在显式玩家 UI 流程验收模式（`--ui-validation`）中，主代理原子写入本次 `static-control.json`，例如 `{"pid":42,"label":"render","expected_stage":"Render","expected_pass":1,"expected_plan":{"1":"Render","2":"Upscaled"},"confirmation_required":false}`（PID 取本次 ready，Pass 默认1）。等 `static-progress.json` 的 `state=awaiting_stage`、`pending_label=render` 后操作；需要确认的 UI 先实际完成确认，再在同一请求写 `confirmation_completed=true`。`expected_plan` 核对整个当前请求／有效计划；只指定 `expected_pass` 时仅核对该层，其他层不推导。Render＋Upscaled 的双层请求观察Pass1；同阶段双层周期日志常保留最后一层，Present双层应指定 `expected_pass=2`、两层Present及 `confirmation_required=true`。输入由主代理复用 `desktop.click(window,x,y,activate=False)`／`desktop.key(window,name,activate=False)`：window 来自已核对的本次 owner／ready，操作前检查取消／失败凭据和前台，坐标来自刚观察的原图，并把动作与观察时间写入本次 journal。现有 click 按下120ms、key 默认200ms，均在 finally 释放。旧的带 case 路径临时 action 脚本和一次 CUA 点击记录不能充当切换成功。collector 不自动点坐标；只有请求后的完整新增日志、超过请求前基线的序号、按首次观察区间核对的 age_ms，以及当前有效计划和成功 `last_nr_evaluate` 一致才记录 `stage_observed`。规划、旧 Evaluate、点击和未完成确认均不足；API 回执不提供 GPU 完成或视觉验收结论。

实机脚本的键盘输入统一调用 `desktop.key`，默认持键 200 ms，down/up 分开发送，finally 释放，沿用目标窗口身份和前台校验；不以短促桌面按键替代。Mafia 的“继续游戏”仍使用已验证的持续虚拟手柄。Home 输入后必须读取真实 overlay 状态和画面，未出现菜单时保留输入回执并定位，不能仅凭输入调用成功或重复按键记为通过。

键名不区分大小写，按 Windows Scan 1 的物理位置命名：A–Z、0–9、F1–F24、导航键、普通/小键盘 Enter、Tab/Space/Backspace、左右 Ctrl/Alt/Shift/Win、菜单键、锁定键，以及标点和小键盘数字/运算/小数。常用别名包括 `RETURN`、`ESCAPE`、`PGUP/PGDN`、`CTRL/ALT/SHIFT`（左侧）、`ALTGR`（右 Alt）、`KP_0`–`KP_9`、`KP_ENTER` 和 `PRTSC`。标点可用 US 位置名称（如 `SEMICOLON`）或未按 Shift 的符号；这不是任意字符输入，实际字符受布局、IME 和锁定状态影响。

导航区、右 Ctrl/Alt、小键盘 Enter/Divide、Win/菜单与 PrintScreen 使用 E0 扩展标志；小键盘数字、左右 Shift 和锁定键沿用各自普通扫描码。PrintScreen 使用 Windows 定义的 E0 37，不拼接原始 PS/2 序列；Pause/Break 的 E1/组合语义不适用此单键持键入口，明确拒绝。未登记的厂商/Fn/媒体键及组合宏不作支持声明。映射依据 [Microsoft 键盘输入文档](https://learn.microsoft.com/windows/win32/inputdev/about-keyboard-input#scan-codes) 与 [KEYBDINPUT](https://learn.microsoft.com/windows/win32/api/winuser/ns-winuser-keybdinput)。

明确验收玩家 UI 点击步骤且已获授权时，主代理动作可复用同一身份检查；下面的坐标和观察时间来自刚捕获的原图，完成点击后仍等待 collector 的实际阶段回执：

```python
run, window, _, _ = static_capture.context(run_directory, Path('tools/game-test/static_capture.py'))
if any((run / name).exists() for name in ('capture-cancel.json', 'capture-failed.json')):
    raise RuntimeError('Protected capture is stopping')
progress = static_capture.read(run / 'static-progress.json')
if progress['state'] != 'awaiting_stage' or progress['seconds_remaining'] <= 0:
    raise RuntimeError('Static stage input window is closed')
desktop.require_foreground(window, 'static input')
started = stamp()
desktop.click(window, observed_x, observed_y, activate=False)
with (run / 'actions.jsonl').open('a', encoding='utf-8') as journal:
    journal.write(json.dumps(dict(started=started, finished=stamp(), action='click',
        observed_at=observed_at, x=observed_x, y=observed_y, stage_result='pending')) + '\n')
```

首次控制接管前的等待受总采证截止时间约束；600秒总采集、60秒退出预留时，初次请求须在 ready 后540秒前到达，已耗时间始终扣除。首个实际阶段请求到来后，每阶段执行和阶段成功后等待下一请求均限60秒；重复 control 不延长窗口。阶段无进展即记 `functionalOutcome=Blocked`，停止接受新阶段并进入最多60秒的清理窗口；总采证预算到期也如此，清理仍不得越过总600秒。正常完成时先写同 PID 的 `{"completed":true}` 请求清理，等 `state=cleanup` 后实际关闭面板、关闭 NR，再补 `overlay_closed=true,nr_off=true`。`overlay_closed` 是主代理对实际画面的确认，不由 Home 按键推断。collector 要求清理开始后新增且最新的 NR OFF 日志，并留一张 `addon-menu-cleanup.png`，才写完成凭据并零码退出；缺证、取消、失焦、身份变化和清理超时仍失败。`static-progress.json` 分别记录当前窗口和总采集预算余量；`static-complete.json` 保留 `Blocked`／`Observed`／`NotTested`，runner 的启动／退出成功不把 `Blocked` 变为功能通过。

自动采集失败时，worker 保持输入封锁；父进程确认采集器停止后，脚本后端先核对所属进程及调试桥监听归属，
尝试现有游戏脚本 Exit 并等待退出。桥不可用或退出超时才保留所属进程终止兜底；`protected-script-exit.json`
与 `recovery.json` 分别记录尝试和实际方法。失败采集仍记失败，Manual IME 行为不变，原文件保护持续到退出恢复。

回归覆盖后台激活、最小化恢复、身份变化拒绝、失败门禁、脚本单次启动、完成与退出顺序及保护恢复。单测属于 MOCK／本地文件合同；独立 Windows 窗口探针验证前台 API 路径，IN_GAME／VISUAL 和长时稳定性另行验收。

旧桌面选档曾依赖唯一时间戳、焦点和鼠标输入；默认脚本流程不再调用这段路径。游戏桥按存档文件名加载，并将游戏引擎状态与本地存档哈希分别记录。采集前的进程响应检查仍执行；它不替代画面、视觉效果或性能验收。

## 本地配置与依赖

将 `target.example.json` 复制到仓库根 `.local/game-test/witcher3-steam.json`，填入原有的 `default_save`、`expected_hdr_monitor` 和 `performance_target_fps`。该目录被 Git 忽略；不要提交实际存档标识、显示器身份或运行凭据。已有本地配置无需重新生成。

`--target`／`-TargetPath` 指定该文件。适配器仍限于巫师3 Steam；换配置不表示支持其他游戏。`--output-root`／`-OutputRoot` 只接受本仓库 `tmp/` 或 `artifacts/` 下的目录；工作区互斥锁不随输出目录改变。

多显示环境可同时配置 `expected_hdr_adapter_luid`（查询返回的16位十六进制字符串）和 `expected_hdr_target_id`（JSON uint32 整数）。入口只接受唯一匹配该身份的 active 对象，并继续核对 `expected_hdr_monitor` 精确名称与 HDR enabled；不按同名对象的顺序猜测。仅配置一个字段、身份缺失／不匹配、重复身份或 HDR 未启用均在安装前拒绝。两字段省略或均为 null 时，保留原有“恰好一个 active 输出”的检查。先只读确认物理输出映射，再填写本地配置；该选择不会改变系统显示设置。

需要 Python 3（含 Pillow）、PowerShell 7、已登录的 Steam，以及供启动识别和采集使用的可交互 Windows 桌面。通过 -Python 明确传入解释器，不依赖 WindowsApps 占位命令。自动启动使用入口构建的 OCR 工具；HDR 查询工具使用 MSVC 14.44／SDK 26100，不随源码分发其生成 EXE。

Windows 入口在替换安装文件前只读核对 `LocalAppData` 与已存在的 `NR Nexus` 目录的最终句柄路径，并检查当前进程的 Windows 包身份。合成写入只在本仓库验证过的 `tmp/normal-process/` 内执行，核对实际文件句柄路径后清除该次探针。发现 AppData 路径重定向或包身份时，整个入口从当前用户的普通桌面上下文重新运行。备份、游戏启动、存档保护和恢复处于同一上下文。验证失败会拒绝安装，插件仍使用原来的保存路径，启动输出仍实时转发给采集流程。

已经运行的平台客户端可能保留旧启动环境；首次切换前须正常退出并从普通桌面环境重启 Steam，不接管已有游戏。预设仍保存到普通 `%LOCALAPPDATA%\NR Nexus\Presets`。在仓库根目录使用上文指定的 Python 执行 `-B tools/game-test/normal_process.py --probe` 可单独排查（正常返回0，重定向返回2，检查失败返回1）。直接调用 `runner.py` 遇到重定向会拒绝启动，应改用上述 PowerShell 入口。

测试尚未安装 Nexus 的游戏时，可以使用 ReShade 已有的 `[INSTALL] BasePath` 指向独立 D 盘测试目录，在该目录存放测试版 ReShade
配置与候选。要让 DEV 候选的早期异常日志和自动初始化的档位也留在 D 盘，在该 DEV add-on 同目录预建普通目录
`nr-nexus-dev-isolated-output`。没有该目录的 DEV 和普通构建沿用现有路径；非法 DEV 目录不会回退写入玩家路径。该目录不重定向
游戏存档、Steam 或 ReShade 自身的文件。只在原文件受保护、完成恢复可核验时临时设置 BasePath；定向测试为
`tools/run-tests.ps1 -Suite lastgasp -DevControlMode Off|On`（两种模式分别执行）。
发生异常时按本轮 PID 核对 `RenoDX-DLSS5-crash.log` 的 `[crash]` 和 `[stack]`。普通构建最多记录 16 帧，DEV 最多记录 48 帧。DEV 在达到帧数上限或行长不足时追加 `(truncated)`。同时核对退出时刻和模块注销顺序，栈顶模块只标识出错位置。

《女鬼桥》DX11／DX12 和 Stray 使用现有受保护入口，无需额外参数。runner 确认游戏退出后，从对应游戏的本机 `Saved/Crashes` 目录限量检查本轮新建的 UE4 上下文。进程、可执行文件、目录、时间和报告标识均匹配时，`result.json` 的 `crashes` 包含 `ue_crash_context`，`ue_crash` 仅列归属、异常类别及可识别的栈顶模块和相对偏移。沿用崩溃失败和重试规则，保留原采集错误。此检查不复制 XML、转储或用户信息。没有匹配项时仍需结合其他证据。已离线复核《女鬼桥》DX12 的崩溃回执，另外两个目标仅有合成覆盖。

The protected runner checks new local UE4 contexts after exit for The Bridge Curse DX11/DX12 and Stray. No extra argument is needed. A matching process, executable, directory, report ID and time window trigger the existing crash failure and retry rules. Only ownership, crash category and an optional recognized top module and relative offset appear in `result.json` under `ue_crash`. This check copies no XML or dumps. Offline replay covered The Bridge Curse DX12. The other two targets have synthetic coverage only.

## 不启动游戏的回归

在仓库根运行，`$pythonPath` 为已核验的解释器绝对路径：

```powershell
& $pythonPath -B -m unittest discover -s tools/game-test -p 'test_*.py' -v
```

只验证静态采集合同可使用独立 CPU／MOCK 入口；窗口 API、进程和输入均为替身：

```powershell
& $pythonPath -B -m unittest discover -s tools/game-test -p test_static_capture.py -v
& $pythonPath -B -m unittest discover -s tests -p test_dev_control.py -v
```

单测包含真实 Windows 文件共享锁检查和 mock 编排检查，不启动游戏。符号链接用例可能因系统权限跳过。

真实 Windows 后台／最小化激活探针使用两个短命独立测试窗口，不启动游戏、不发送键鼠输入：

```powershell
& $pythonPath -B ./tools/game-test/probe_foreground.py --output-root tmp/automatic-foreground-probe
```

普通桌面上下文可通过 `normal_process.py --run <Python绝对路径> -B <probe_foreground.py绝对路径> --output-root <本仓库tmp绝对路径>` 运行同一探针。核对 result.json 的各场景和 cleanup，不能将请求激活当作实际成功。

NR 编辑复用静态对照使用 PowerShell 入口的 `-NrEditReuse 0|1`（逐帧基线／x2候选）。
它要求 `-RestoreInstallation -NrPreset 2 -NrPasses 1 -NrHookPoint 2 -BlockOptionalHudless -XeFGUiComposition 0`，
要求实际输出为 FP16 scRGB 或10位 HDR10/PQ；不能与 ControlMask case、SR-only 或 InstallOnly 混用。
两组都临时关闭自适应、Look、Detail stability、ControlMask 和 UI 校正，固定100%尺寸并要求真实 guides；
除缓存开关外设置相同，实际设置写入 receipt，沿原备份和完整恢复流程。
可用受保护 `-CaptureScript` 采集静态日志／画面；实际 SDK 状态、NR Evaluate 频率和动态画质分别判断。
先从运行日志核对实际颜色格式与 `hdr` 契约；系统 HDR 开启不能替代实际格式核验。PQ 须为 format24／hdr2，
且实际颜色合同为 PQ／BT.2020／10000 nit／Encoding4；合同不符回到逐帧 NR。以 `NR edit reuse` 和服务 Evaluate
频率确认缓存生效，不能把配置开关或 runner 的启动／退出通过当作功能通过。

## 后续获授权的实机入口

下列步骤会写本地输出；完整入口还会临时替换游戏文件并启动游戏。执行前核对进程、候选 manifest、目标安装和存档，并取得本轮实机授权。

每轮实机按以下顺序处理限帧与同步，帧率收益、隔帧编辑和自适应验证使用同一口径；若场景本身需要限帧，记录所需上限及理由：

1. 启动前记录游戏保存配置中的 `LimitFPS`、`VSync` 与相关同步选项，备份原文件、哈希和时间。复用已有本地 NVAPI DRS 工具的 `Inspect`，按实际游戏可执行文件核对全局与游戏配置的有效值、显式覆盖／继承来源和查询时间；旧快照只作历史证据。
2. 临时解除游戏上限（巫师3直接 wrapper 显式传 `-UncapGameFps -RestoreInstallation`，将 `LimitFPS` 设为 `0`），关闭游戏 VSync，并用既有 `Off` 操作仅添加目标游戏的驱动限帧／VSync 关闭覆盖，保留全局及其他游戏。`-UncapGameFps` 只处理游戏限帧，不操作驱动或 VSync。原工具限定的游戏与原值不匹配时先核实，不套用其他场次的恢复值。
3. 修改后以新的 `Inspect` 核实 DRS 有效值和来源；在本次运行的可用游戏状态／日志中核实读取值，再记录暖机后的真实 SDK 输出统计和帧间隔。配置写入、API 返回或历史快照不能代替运行时生效证据；没有可观测读取值时明确记为未确认。仍贴近上限时保留实际状态，不自行更改其他同步设置或将该场记为无约束性能对照。
4. 正常退出后恢复原游戏文件并校验哈希及时间；执行既有 `Restore`，删除本轮临时驱动覆盖以恢复原继承。原本为显式值的场景须先确认工具支持按本轮备份精确恢复，不能用删除覆盖代替。再做新的 `Inspect`，核对原值、继承状态以及全局／其他配置未变。驱动恢复须单独核验，`-RestoreInstallation` 不负责它。

输出 FPS 受限时保持不变，不能据此判定隔帧无收益或自适应无作用。分别报告完整 NR 链 GPU 耗时、刷新／复用帧节奏与同一来源的输出 FPS；已测局部 GPU 降耗仍有效，但不能直接换算整机帧率收益。缺少当场驱动快照时，后续读到的限帧只能作为解释线索，不回填旧场次的因果或性能结论。

所有 smoke 游戏验收每轮都要显式指定本轮存档文件名（PowerShell 入口 -Save，Python 入口 --save）。入口会在启动前核验文件存在并记录存档身份；不使用 target 配置中的默认存档。

```powershell
# 仅构建并查询显示状态；不改变 Windows HDR。
& ./tools/game-test/hdr-state.ps1 -Command query

# 本轮要求完整恢复原安装；必须显式传入恢复开关。
& $pythonPath -B ./tools/game-test/fg_acceptance.py `
    --candidate-manifest $candidateManifest `
    --game-binary-directory $gameBinaryDirectory `
    --target .local/game-test/witcher3-steam.json `
    --save $saveName `
    --python $pythonPath `
    --output-root artifacts/game-tests `
    --hdr-tool tmp/hdr-state/hdr-state.exe `
    --restore-installation
```

`--restore-installation` 只透传 wrapper 原有的 `-RestoreInstallation`，使其在游戏退出后恢复原 DLL 和完整配置；原存档保护及恢复校验由既有 runner 承担。进程仍存活时保留 `restore_pending`，不能将该状态报告为已恢复。默认留装分支仍为旧逻辑，因此本轮禁止省略该开关。

直接 wrapper 入口可省略 -Python；工具会优先使用仓库的 .local/game-compare-venv/Scripts/python.exe，并忽略 WindowsApps 占位符，也可显式用 -Python $pythonPath -TargetPath 指定目标配置。-OutputRoot 指定输出目录，-RestoreInstallation 控制完整恢复。普通 smoke／menu／calibrate 入口为 tools/run-game-test.ps1，继续接受原 -Game/-Platform/-Scenario/-Save/-CaptureHoldSeconds/-Retries/-Preflight 参数，需要自动采集时附加 -CaptureScript 指向 tools/ 或 tmp/ 下的 Python 脚本。-Preflight 解析目标并打印本地配置；默认脚本后端不构建 OCR，也不启动或安装游戏。

在线更新偏好落盘验收使用 `tools/run-fg-acceptance.ps1 -UpdatePreferencesPath <本仓库 tmp/ 或 artifacts/ 下的 JSON> -RestoreInstallation`，并传入本轮正常游戏测试参数。JSON 包含 `AutoCheck`、`DownloadDirectory` 和 `NextAutoCheckUtc`。ReShade 在原路径保存本轮临时 `ReShade.ini`，原件备份及存档持只读共享锁；其他普通配置允许正常写入并在退出后恢复。游戏和崩溃报告器退出后，`acceptance-*/receipt.json` 的 `update_preferences.test_configuration` 记录保存后的更新段和整份临时配置 SHA-256，随后 wrapper 恢复并校验原文件。

`-IsolateOverlayKey` 将本轮 ReShade 叠加层热键临时切到 F7，并在结束后恢复。游戏菜单、存档和退出由脚本桥处理；采集脚本需要开关叠加层时使用对应热键，并在完成采集前确认面板已关闭。

IME 等交互专项可在 `menu` 场景显式传 `-CaptureHoldSeconds 900`，只进入主菜单、核验实际加载插件并等待，不加载存档；`smoke` 仍在载档后等待。范围为 0 或 10–900 秒，默认不变；同步在本地目标副本中给 `run_timeout` 留足启动、采集和退出时间。完成后向本次 `capture-ready.json` 的同一 PID 写入 `capture-complete.json`，内容为 `{"pid": <本次PID>, "completed": true}`；超时仍记为未完成验收。发送前必须取消未提交组合、关闭原生编辑窗及 ReShade 叠加层，并核对实际游戏画面，随后由既有菜单退出流程收尾，保护持续到退出恢复完成。

由用户操作的 IME 验收须额外传 `-ManualImeSession -Scenario menu -RestoreInstallation`，不自动重试。此模式到期只请求介入并继续保护，不向游戏发退出按键；即使工作线程／看门狗失败，恢复路径也保持文件锁等待用户退出，不强退游戏。完成输入后先关闭编辑窗及叠加层，写入上述完成信号，再由用户从游戏菜单正常退出。实际退出、插件 detach 日志、崩溃检查及原文件恢复仍分别验证；提前退出或没有完成信号不记为通过。无人处理时保护会一直保持到所属游戏进程退出，不能关闭保护器进程代替收尾。

自动验收先走正常退出；失败或宽限到期后，仅结束本轮启动、且在操作句柄上核过 EXE、PID 和创建时间的测试进程，不用先证明崩溃。确认进程退出和本轮采集收尾后才解除文件保护。ManualImeSession 不走此兜底。

人工模式启动后不执行 OCR、截图、激活窗口或按键；程序仅确认本次进程／DX12 路径和实际加载模块后等待。用户负责进入主菜单并操作界面；自动记录的进程路径不等于已确认主菜单。非人工 menu／smoke 由脚本桥处理，不执行 OCR 菜单导航。脚本桥使用 [Rusty Witcher 3 Debugger](https://github.com/SpontanCombust/rusty_witcher_debugger) v0.8.0 CLI；将 rw3d_cli.exe 放在被忽略的 .local/game-test/rw3d_cli.exe，SHA-256 必须为 0f04cccc69a9d833d59006fc9a7ff57b6342ac0c7a5b4c985d9379fbc07adf4c。不自动下载或随项目分发；runner 每个脚本请求调用一次 CLI，并记录退出码及回执。冻结 worker 快照包含 runner、desktop、guard、normal_process、桥接客户端及脚本 Mod；依赖导入回归不启动游戏。

双模型定向验证可向直接 wrapper 传 `-NrRuntimePath <310.9.16-DLL>`、
`-NrPreset 0|1|2|3`、`-NrPass2Preset 0|1|2` 和 `-NrPasses 1..4`。
逐层阶段定向验证可额外传 `-NrHookPoint 0|1|2`、`-NrPass2Stage 0..3`、
`-NrPass3Stage 0..3`、`-NrPass4Stage 0..3`；省略保留原 wrapper 的 Present 选择。
例如 `-NrHookPoint 1 -NrPass2Stage 2 -NrPasses 2 -NrPreset 1 -NrPass2Preset 2`
请求 Render A → 游戏 SR → Upscaled B。Stage 参数同样只允许完整恢复的受保护会话，
不能与 `-InstallOnly` 合用；新增参数不授权恢复已暂停的无人流程。
《巫师 3》定向超分测试使用 `tools/run-fg-acceptance.ps1 -RestoreInstallation -SrOnly`，另传候选、目标目录、存档和采集脚本。
该组合在备份后临时请求关闭游戏的 RR、DLSS FG、XeFG 和 FSR FG，默认保持 HDR、分辨率和游戏原来的超分设置。
`-SrProvider Game` 为默认值。指定 `FSR`、`XeSS` 或 `DLSS` 时，切换游戏的超分入口并选择该入口的质量档。
例如 `-SrProvider XeSS -UnifiedSr -SrPreset 11 -SrQuality 3 -SrRatioPercent 66.67` 请求由 Nexus 用 DLSS SR 接管 XeSS，采用 K 预设，只将游戏的质量档改为输出宽高的 2/3。实际查询档位以 SDK 的原始枚举为准。
`-UnifiedSr` 核验并部署候选的 `NR-Nexus/nvngx_dlss.dll`，沿用伴件的备份与恢复流程，保留游戏根目录的同名文件。实际采用的运行库由 NGX 和驱动选择，核对 `sr.runtime`。
`-UnifiedSr:$false` 可显式关闭统一入口做对照。预设值 0／10／11／12／13 分别为继承、J、K、L、M。`-SrPreset 100` 为 Recommended 请求，仅在确认候选插件已支持该值后使用。
`-SceneFeed` 或 `-SceneFeed:$false` 可单独启闭场景发现、推导和接管。`-SrMode 0..7` 指定 `NRDLSSSRMode` 模式请求，省略时沿用现有配置。关闭 Scene Feed 后仍可能使用估算引导。
`-SrQuality` 只选要编辑的游戏档位，0–7 分别为未选择、性能、平衡、质量、超级性能、超级质量、原生抗锯齿／DLAA、超级质量+。指定 1–7 和 `-SrRatioPercent` 时使用按档模式。传 `-SrUnifiedRatio -SrRatioPercent 50` 才把所有有效档位统一为 50%。比例接受 33.33–100，最多两位小数，0 恢复游戏默认。未传选项保留原设置。
退出后核对 `receipt.json` 的 `sr_test` 请求和游戏配置恢复哈希。实际执行者、设置生效值以及游戏使用的输出需另查运行回执。

在上述任一超分入口追加 `-StandaloneXeFg3x -NrHookPoint 2 -NrPasses 1`，冷启动时开启单 Pass Present NR 和 Nexus 独立 XeFG 固定 3×。
此项关闭动态倍率，保留当前引导选择策略。即便游戏内补帧关闭，DLSS-G 插件仍可能参与交换链创建。核对启动日志的 `outcome` 和显示事件，游戏仍持有交换链时独立后端让行。该选项不能与 `-StartNrDisabled` 或独立 VFG 同用。
候选清单须提供 `candidate_temporal_companion.sha256`。候选和已安装的 `NR-Nexus/` 中均需有伴件、`libxess_fg.dll` 和 `libxell.dll`。
入口按仓库锁定哈希核对候选 Intel DLL，已安装的同字节文件直接复用，其他版本在备份后临时替换并恢复。查看 `standalone_xefg_3x.intel_runtime`，再核对实际加载路径、原生输入标记与插帧显示。

DEV 版的 `ReShade.log` 在独立 XeFG DX12 接收器切换全屏时记录 `Independent XeFG fullscreen`。`requested` 是游戏请求，`actual` 是物理交换链返回的独占状态，`set_result` 和 `query_result` 分别是设置和读回结果，无法读回时显示 `unavailable`。
如记录 `Independent XeFG replacement context` 且 `retained_factory=description-or-device`，查看 `retained_rejection` 定位接收器重建时被拒的条件。
其中 `sdk-request` 对比 SDK 创建请求，`physical-output` 对比物理交换链实况。若有差异，`field`、`expected` 和 `observed` 分别是首个不匹配字段、已保留的值和本次读取的值。

同场若配置了 OptiScaler，可追加 `-DisableOptiScalerFg` 仅临时关闭其 `[FrameGen] Enabled`，不隔离其他 add-on、设置或文件。这个覆盖必须与 `-RestoreInstallation` 同用；工具在已验证的原文件备份上生成测试设置，退出后核对并恢复。

《巫师 3》的独立 NVIDIA VFG 诊断可在 `run-fg-acceptance.ps1` 追加 `-RestoreInstallation -NvidiaVfgSdkDirectory <已安装的 SDK 根目录> -NvidiaVfgMultiplier 2`。临时配置选择 NVIDIA VFG 和指定倍率，保留当前引导选择策略。模型档用 `-NvidiaVfgModel` 选择，0、1、2 分别为 Low、Medium、High，默认 Medium。可组合 `-StartNrDisabled -SrOnly -DisableOptiScalerFg`，关闭 Nexus NR、游戏帧生成和 OptiScaler 帧生成，保留游戏原超分及 OptiScaler 其余配置。按显示容量需要，可加 `-NvidiaVfgSourceFps 30` 暂调游戏基础帧上限。`receipt.json` 的 `nvidia_vfg_test` 记录请求档。

独立 XeFG／VFG 的运动、深度来源要逐项核对实测窗口内后端消费回执。需对照原生运动时，可在受保护的 DEV 采集脚本内读取并保存 `scene_feed.comparison`，用 `Client.scene_feed('compare', source='native')` 请求对照，独立读回，结束时在保护有效且仍持有本次值的条件下恢复并复核。来源不明的帧不能计为原生输入。

DEV `status.nvidia_vfg` 记录当前窗口的倍率、模型和呈现代。按同一呈现代比较 `prepared_sources`、`scheduled_pairs` 和 `generated_presents_accepted` 的增量，分别核对源帧准备、分组进入生成和插帧提交。独立 VFG 统计物理交换链接纳的插帧。VFG 走 Streamline 时，统计提供方记录且 SL 确认提交的插帧，底层调用次数和翻转需另行核验。`preparation` 和 `application_present_flags` 用于解释入队条件。

实际 HDR 以该窗口的 DXGI 格式和色彩空间为准。画面内容和显示时刻由对应捕获判定。
同源逐 Pass／链尾对照的《巫师3》FP16 补证可用 `-LookReplaySourceResolution 1920x1080`，须配合受保护的 `-CaptureScript`、`-SrOnly -DisableOptiScalerFg -RestoreInstallation -NrHookPoint 0 -NrPasses 2 -NrPass2Stage 0 -NrCodecMode 3 -NrFeedMode 1`。仅暂调游戏内分辨率和两层 NR 设置，保留无边框和 Windows HDR；实际颜色格式、可读辅助面及逐帧尺寸由 DEV 录制清单核对。结束恢复本次配置；并发新值保留并留证。

《巫师 3》游戏原生 DLSS SR 和 DLSS-G 对照使用 `-RestoreInstallation -UnifiedSr -SrProvider DLSS -GameDlssG On`，另一轮只将 `On` 换成 `Off`。两轮沿用同一候选、目标目录、存档和采集脚本，关闭游戏 XeFG、FSR FG 与 Nexus 独立补帧。临时配置还会隐藏 F11 监视器，避免遮挡主菜单导致 OCR 无法确认目标。退出后随原配置恢复。不可叠加 `-SrOnly`、独立 XeFG 或 VFG。默认保留游戏 RR 和光追设置，只有显式传 `-GameDlssRR On` 或 `-GameDlssRR Off` 时才调整 RR。游戏目录有 `OptiScaler.ini` 时必须加 `-PassThroughOptiScalerFg`，无此文件时省略，脚本不会创建它。

`receipt.json` 的 `requested_game_dlssg`、`requested_game_dlssrr` 记录显式请求，`sr_test.readback` 只记录启动前回读的相关设置。`config_absent` 表示未发现配置，`NoFG` 表示配置已设为直通，两者都不能确认 OptiScaler 是否加载。实机需另核游戏开关、同段 SR 入口和实际执行回执、`NativeGameMfgEvaluate` 的成功调用及送显，退出后核对恢复状态与哈希。

实测目标是游戏自己的 DLSS-G 时，使用 `-PassThroughOptiScalerFg -RestoreInstallation` 临时把 OptiScaler 的补帧输入和输出都设为 `NoFG`。只关 `Enabled` 会保留其已选的 DLSS-G 输入拦截。此模式保留 OptiScaler 的 DLL 和其他设置，退出后按原哈希恢复 INI；用实际 SDK 回执确认游戏启用了原生 DLSS-G。DEV 的 `fg_consumer_capture` 用 `native_receiver` 返回当次已登记的唯一句柄及代次；`armed` 表示等待实际消费。读取完成后以原始 SDK 采样中的 `feature_handle`、API 返回及 GPU 回执核对。
`-TelemetrySeconds 1` 可为短场景临时请求逐秒性能／阶段遥测，沿用完整恢复保护；默认不覆盖游戏现有值。

固定场景的 XeFG 编辑复用成本对照可在同一候选下分别使用 `-NrEditReuse 0|1 -StartNrDisabled -XeFgGpuCapture -GpuTimers`，并通过既有 `-ControlMaskGpuSamples/-ControlMaskGpuSeconds/-ControlMaskGpuWarmupSeconds` 限定采样。采集器确认场景后开启 NR，等待 `control-mask-*.json` 的 `xefg_single_backbuffer_service` 终态，再关闭 NR 和退出；有效记录包含原色暂存至最终写回的 GPU 成本、刷新／复用身份及基础帧 Service 入口间隔。后者与 ReShade Present 入口间隔、XeFG SDK 输出帧计数均分别报告，不作为屏幕 scanout 测量。游戏和驱动限帧／同步按本节前置与恢复步骤处理；上述覆盖只允许完整恢复的测试会话，工具参数默认均不启用，测量窗口内不截图。
仅指定的键会临时变化；Runtime 先核对版本和 SHA-256，与已安装文件相同则直接复用，
不同才备份替换并在退出后恢复。恢复哈希核验完成且游戏／CrashReporter 已退出时自动删除冗余二进制备份，保留版本、哈希及回执；恢复未完成时继续保护备份。必须同时使用 `-RestoreInstallation`，不以创建
参数日志代替实际网络确认或画质／性能验收。

实机采集优先走公共 runner。启动前登记本轮输出，沿用采集器既有的启动条件；正常收尾与剩余磁盘空间无关。

采集脚本把派生预览、解码副本和重复写出的临时帧等中间件写入 runner 传入的 `<本轮目录>/capture-work/`；回执、归约结果及复核仍需的原始采集和必要样本放在该目录外。自动脚本及其子采集器和后处理结束，游戏退出，原件恢复核验完成后，runner 自动清理 `capture-work/`、导航截图与已恢复的冗余备份，并在 `artifact-lifecycle.json` 记录释放清单及错误。配置副本与故障样本保留。中断或缺少上述任一凭据时保留本轮目录，Python 与 PowerShell 的容量维护都不会代清。对于 FG 验收，子运行放在本轮 wrapper 的 `game-runs/`；内层只写自己的收尾凭据，外层核实真实安装／INI 已恢复后才触发释放。控制器异常退出但上述凭据随后齐备时，用 `cleanup_artifacts.py --root <准确运行目录> --finish-recovered` 续完同一轮；不依赖历史迁移。文件锁等释放错误单独记为 `captureWorkCleanupStatus=ReleasePending`，解除后可用同一命令重试，测试结论保持不变。

确需专用游戏控制器时，从 `tools/offline/output_lifecycle.py` 复用 `open_game_capture(repo, run_dir)`；先登记再备份或启动，按 `CAPTURE_WORK` 放中间件。归约／预览消费者完成后，同一控制器凭真实停采、游戏退出和原件恢复结果调用 `finish_game_capture(run_dir, outcome, collectors_stopped=..., game_exited=..., originals_restored=...)`。目录外的本轮冗余文件须逐项传入 `disposables`；需保留的样本用 `retained` 或放在工作目录外。不要把唯一可复核证据放进 `capture-work/`。已有采集器若必须沿用旧路径，可用 `review_only` 登记本轮确切文件名，包含游戏退出后由后处理生成并供复核读取的文件；新采集直接使用上述两个目录。支持入口的预检在 `capture_outputs` 显示共同布局，旁路独立脚本须先登记本轮并接回恢复，不能靠容量维护接管。

用于复核、结案后无需继续保留的原始采集写入本轮的 `capture-review/`，仍有长期价值的原件和样本另留在该目录外。实机收尾将此批记录为 `AwaitingReview`。复核结论确认后，原实施者在结案时执行以下命令；同一个结案动作释放该批暂留原件并更新原回执。失败记录为 `ReleasePending`，未完成恢复的运行拒绝结案。

~~~powershell
& $pythonPath -B ./tools/game-test/cleanup_artifacts.py --root "$runDirectory" --close-reviewed
~~~

原实施者负责停采、恢复及清理，审阅者确认需保留的原始证据及样本。任务协调者在结案时核对该回执；原实施者中断或清理仍待处理时，续接或安排接手，保留仍用于恢复与复核的文件。

Full／Acceptance 与 Standard 同样收尾；确需完整原始数据时，启动前显式设 `NR_NEXUS_TEST_KEEP_RAW=1`。tmp/ 与 artifacts/ 的默认 10 GiB 共享软预算（`NR_NEXUS_TEST_BUDGET_BYTES`）只负责其余已登记测试产物的额外收缩，设为 0 不影响正常收尾。受保护的验收 wrapper 仅收尾本轮输出，避免在临时部署期间遍历历史。

看门狗发现持续窗口无响应或整轮超时时，会先结束采集器及 worker，在游戏恢复前用独立进程保存 `hang-evidence/game.dmp` 和结果清单。转储通过 Windows DbgHelp 捕获线程栈、线程信息及模块，不包含完整进程内存；工具核对所属 PID、创建时间和路径，默认限时20秒。证据仅留本地，失败或超时仍继续原有受保护恢复，结果不会因此转为通过。

画面停止但窗口仍响应时，窗口无响应检查可能不触发。可在本次受保护会话仍存活时，从另一个终端保存一次转储；`$runDirectory` 必须指向本次 runner 输出，输出目录必须尚不存在。此命令不操作游戏输入、不结束游戏，也不释放原 runner 的保护：

```powershell
& $pythonPath -B ./tools/game-test/hang_evidence.py `
    --process "$runDirectory/owned-process.json" --output "$runDirectory/hang-evidence-manual"
```

启动异常需要在进程退出前预先附加。已获本轮采证授权时，可在所属进程文件出现后立即运行以下独立观察器；它重新核对 PID、创建时间和路径，最多观察180秒，在首个 `C00000FD` 或任意第二次机会异常暂停期间采集一次，再继续原异常并解除附加，不操作游戏输入或关闭游戏：

```powershell
& $pythonPath -B ./tools/game-test/startup_evidence.py `
    --process "$runDirectory/owned-process.json" --output "$runDirectory/startup-evidence" `
    --stop-file "$runDirectory/stop-startup-evidence.json" --timeout 180 --capture-timeout 20 `
    --module-seeds "$runDirectory/module-seeds.json"
```

输出目录须为新目录，解释器和目标须为原生 Windows x64。可省略 `--module-seeds`；指定时文件为 JSON 数组，每项含 `module`（绝对路径或模块文件名）、`sha256`、`timestamp`、`size_of_image`、`rva`，数值可写十六进制字符串。只有磁盘 SHA256、磁盘及运行模块 PE 时间戳／映像大小均匹配才读取对应一页，绝对路径种子还要求运行路径一致。采集保存异常记录、对应线程 CONTEXT、完整虚拟内存元数据和非映像可执行分配的可读区域（含同一 AllocationBase 的区域头，原始页总计上限16MiB、每分配256KiB），并复用普通栈／模块转储。普通转储无 ExceptionStream，首发异常以侧车为准；AllocationBase 本身不标识分配者。

`state.json` 的 `observing` 同时确认初始附加断点已处理且 `kill_on_exit=false`。无需继续观察时创建 stop 文件，等观察器退出并确认 `state=detached` 后再开始 UI 采集。附加会改变时序及异常派发；附加前退出、未出现目标异常、读取失败或预算截断均按实际状态记录，不视为复现通过。仅异常暂停期间读取页面，不改系统 WER。定向离线验证为 `python -B -m unittest discover -s tools/game-test -p test_startup_evidence.py -v`，包含一个自有无窗口 CPU 进程的真实附加、合成异常穿透和解除附加。

连续录制自动核验各原帧哈希，生成不超过 1280×720 的 WebP 回看预览并核验解码帧数／时间间隔；保留预览、摘要、录制记录及首尾原图，自动释放其余原帧。转换失败则保留整段原帧及错误记录。预览只用于采样回看；原分辨率画质分析或完整原帧专项须在启动前显式 KEEP_RAW。

已授权的历史游戏产物清理可运行 `python tools/game-test/cleanup_artifacts.py --root artifacts`，只接入有完整 guard／恢复／退出证据的旧运行；游戏或 CrashReporter 仍在运行时拒绝执行。

生产路径使用 owned backend。旧诊断参数 `-ControlMaskUseCoreContext`／`--control-mask-use-core-context` 保留名称，但在安装和游戏启动前明确拒绝；不再通过游戏入口启用 P0 Core 借用。depth-far 游戏 case 使用 Present 路径。P0 Core 诊断改用离线 `tools/run-tests.ps1 -Suite fg-native -NativeCase control-mask-safety`；真实 NGX 单阶段诊断可选 `control-mask-native-ngx-toggle`，沿用该入口要求的 SDK／Runtime／ProjectID 参数。
`-ControlMaskAutoMask 0|1` 与 `-ControlMaskBlendMode 0..3` 可在同一受保护 case 上覆盖对应测试参数；省略保留 case 默认值。无显式 case 时提前拒绝，receipt 记录请求值，实际采用仍须核对运行日志。
`fg_acceptance.py` 可用 `--capture-script <tools/ 或 tmp/ 下的 Python 脚本>` 将 capture-ready 阶段委托给受保护 runner 启动的采样流程；`--start-nr-disabled` 使该流程从 NR OFF 开始，并且必须与采样脚本同时指定。省略时保持原有静态采集。

ControlMaskDepthNear 和 ControlMaskDepthFar 须成对指定，仅用于 depth-far case，并满足 0 <= Near < Far <= 1。Python入口参数为 --control-mask-depth-near 与 --control-mask-depth-far；receipt 记录请求值，首次 ControlMask active 日志也记录实际采用的深度范围。

需要同帧模型／遮罩定位时，PowerShell 包装器可显式传 `-ModelDiagnosticCapture`：本轮截图键临时改为 F10，捕获来源为 Evaluated model buffers，并开启可选诊断平面；整个 ReShade.ini 仍按原流程备份和恢复。F5 在巫师 3 同时会快存，诊断采集不使用它。成功执行遮罩的 Inline 最后求值层可随同帧模型输入／输出导出 `control_mask`，远景模式另导出本次实际 Depth Subrect 的 `control_mask_depth`。仅在有模型诊断请求且开启平面时读回；一般场景图、API 成功或请求参数不能代替这些 GPU 数据。

完整 FG 入口的 NR 开关对照需要 DEV 接口，使用 `NeuralUplift=true/false/true` 的配置提交、回执和状态读回；普通候选缺少接口时不执行该对照，也不回退 F6。`--check-addon-menu` 仅验证玩家菜单开关，是显式 UI 验收例外。入口保持原 HDR 显示条件检查、移动及退出流程；显示器名称和性能目标来自本地 target。测试通过仅覆盖相应保护与编排合同，截图仍需单独判断。

性能对照前核对原 `NRPresentBlockHudless` 值：入口省略 `--block-optional-hudless` 时临时设为 `0`，传入时临时设为 `1`。应与既有验收条件一致，分别记录两个颜色面和单面路由，不能将不同路由的 FPS 直接比较；完整恢复开关会在退出后恢复原值。

XeFG A/B/C 可复用同一候选和目标配置：默认 `--nr-hook-point 2` 运行 Present，`--block-optional-hudless` 仅把 AUTO Present 固定为 Backbuffer 单颜色，`--nr-hook-point 0` 选择 Upscaled 对照。可用 `--nr-passes 1|2` 在受保护会话里临时指定 Pass 数；省略时保留原配置值。每轮均显式使用 `--restore-installation`；`--gpu-timers` 开启逐颜色／Pass GPU Timer，`--telemetry-seconds 1` 记录逐秒实际 Evaluate 计数。比较时保持模型 Preset、工作分辨率、Pass 数及 HDR 条件一致；结果会分别保留应用／显示 FPS、FG 服务 Evaluate 计数、遥测和 GPU Timer 行，视觉质量仍须独立人工判断。

需要固定本轮 NR 的 HDR 颜色合同，可在 `run-fg-acceptance.ps1 -RestoreInstallation` 加 `-NrCodecMode 3 -NrFeedMode 1`（显示色彩处理／Feed v1）。两项独立可选，省略保留用户设置，不能用于留装。入口在启动前设置临时 `ReShade.ini`，退出后按原保护流程恢复；`receipt.json` 的 `nr_color_test` 是请求，实际 PQ／色彩曲线及 Feed 以 `ReShade.log` 的 `frame contract` 为准。

单颜色适用条件还要求 UI Composition 关闭。`--xefg-ui-composition 0|1`（PowerShell：`-XeFGUiComposition 0|1`）仅在完整恢复的受保护会话中，临时修改 `OptiScaler.ini` 已有 `[XeFG] UIComposition`；省略保留用户值，非 AUTO 或启用 UI Composition 时可能保留双链。原文件先备份，退出后整文件校验恢复，不修改 SDK 行为。入口会给临时 NR 策略写入迁移标记，使明确的单／双链测试选择不被一次性升级覆盖；生产迁移由配置测试单独验证。纯合成变换检查为 `tests/run-fg-acceptance-config-tests.ps1`。

XeFG SDK 隔离候选使用 `--nr-off-control --disable-xefg-sdk-detours`，并且必须同时使用 `--start-nr-disabled`（PowerShell：`-StartNrDisabled -DisableXeFGSdkDetours`）和 `--restore-installation`。该开关在启动前决定，整个会话不安装 Nexus 的 XeFG SDK 导出／Swapchain Detour；不在运行中的 Context 上拆卸 Hook，也不通过关闭 XeFG 伪造视觉成功。隔离分支只验证候选加载、NR Evaluate=0、退出和恢复；SDK 资源／UI Composition 到达情况标记为不可观测，`routing_passed=null`，必须另做相同场景的动态人工对照。

正常 Detour 分支的 `ReShade.log` 可用有限样本 `resource_contract` 和 `ui_composition_contract` 核对：原始／转发 Tag、Present ID、有效期、尺寸、资源是否替换、底层 SDK 返回值及实际应用状态。日志中的 SDK 成功、配置值或 `ui_composition=1` 只证明调用／状态契约，不能替代小地图透影和连续运动画质验收。

逐窗口 Evaluate 必须读取 telemetry 的 nr[evals=…]，不能取 nr_stage[evals=…] 累计值。前者用于匹配本窗口的应用帧数和 NR On／Off，后者仅为阶段累计诊断；修正解析后可用已保存的完整日志重新验证，保留修正前派生结果和原始会话记录，不必重新启动游戏。


The Steam runner distinguishes a verified fresh test window from evidence that
its particular Steam request created the process. Normal tests and menu exit
can use the former, including when Steam forwards through a resident broker.
Forced exit requires a known ancestry from the actual launcher to the game,
with their Windows creation times, recorded in the atomic process receipt.
If ancestry is unavailable and normal exit fails, the runner retains protection
until exit. If startup never binds a window, an early-launcher exit or empty
scan cannot release protection before the configured startup deadline.

VFG 输入准备失败时，DEV ETL 中的 `StandaloneVfgModelPackFailure` 输出失败阶段与实际 HRESULT、交付纹理及 packed footprint 的格式和尺寸、队列类型；此事件与物理基础帧的 `StandaloneVfgOutputPrepare` 分开读取。


### Frayxel HDR 三相 ROI（DEV）

在已启动的 `NRNexusXeFGGpu` level 5 ETW 采集范围内、固定 Frayxel 3× 和真实 HDR 已稳定后，使用同 PID/创建时间的 `Client`:

```python
client.frayxel_hdr_roi(capture_id=123456, x=1152, y=832)
```

每个非零 ID 仅请求一次 64×64 ROI。请求有效期 15 秒，前一请求未退役或当前没有唯一已登记的独立 Frayxel 窗口时拒绝请求；arm 成功只表示请求已受理。只接受 HDR10 RGB10A2 或 scRGB FP16、成功非重置且两相完整的实际 SDK 组。借用命令列表按现有资源状态复制 Base/I1/I2 到该 slot 的 readback，恢复资源状态；同一个真实 GPU fence 与退役见证完成并且组被接收才发三条 `FrayxelHdrRoiPlane`。Ordinal 0 是当前原始 SDK 基帧，1/2 是两个 SDK 相位；按 CaptureId/Producer/Epoch/Sequence/FrameId/FenceValue 配对，验证尺寸、Format、ColorSpace、RowBytes 及 Pixels。通过既有 Frayxel 扩展 ETL reader 获取 Binary(hex)。无请求时不做复制或读回，普通构建没有该命令。此证据是驱动排帧前的实际 GPU 资源像素，而不是扫描输出像素；与独立的 host/物理 Present/scan 归约绑定后才可讨论相同组的送显。
