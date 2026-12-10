# 实机入口的证据与选型

先查 [固定入口与运行方法](README.md)，按该页的游戏、场景和参数运行。下表用来选路线：**旧实机已通过**说的是原脚本及明确场景；**新入口预检**只检查当前机器、配置与依赖，没有启动游戏。离线画面识别使用已保存的图与日志；仙剑7、如龙8的像素识别需 Pillow 和 NumPy。一次实机可分别确认请求、实际进程/窗口、进场、采集、退出与恢复，成功一段不代表其他段也好了。

## 优先用的入口

| 游戏／线路 | 历史实机与输入 | 当前入口及边界 |
| --- | --- | --- |
| 巫师3 DX12 | 已有 Steam 入口和游戏内脚本桥，真实进档/回执见旧 4K HDR 现场；已具备自动进、退和采证能力。 | 继续用现有项目 runner 和获准存档。已有更精确的脚本桥，毋须重写成手柄路线。 |
| Stray DX11，12/04 | Steam 请求有唯一标记；键盘按实际画面逐状态确认，进入死城、采证、正常退出和恢复都有原始回执。请求到实际进程 2.71 s、到死城 42.68 s、到观察退出 56.97 s。 | 固定入口保留此自动键盘路径作为显式选项；新组合在实测机器已通过无启动预检。 |
| Stray DX11，11/24 4807 | 虚拟手柄真实连入并有 A×3 读回，确认 Slot 1 死城、收集 2072 条采集记录、两进程正常退出、虚拟设备移除并恢复。总周转约 196 s；自动绘图失败，不影响原采集。 | 本机具备已核 XInput helper 和匹配场景图时优先虚拟手柄。固定入口改为进场后先拔手柄再采集，下一次同类实机顺带验这个组合。 |
| FFXV，12/06 r2 | 已有 Steam 会话，真实直接进程及窗口。XInput 读回 6 键，进 05 锤头鲨，采集并结束设备；早一稿仅第一键。 | 固定入口有窗口与 05 两种场景，无启动预检和原参考正反核验通过；新入口的进档、采集和恢复一起待下一次实际使用核验。 |
| 女鬼桥 DX12，12/08–09 | 公共 runner 从 Steam 安装直启 `-dx12`，持有本次子进程句柄。在玩家原 HDR 设置下，确认同一 4K 检查点、D3D12／HDR10、转镜采集、正常退出及保护文件核回。 | `window` 核验启动、候选与退出。`continue` 使用同显示模式的 4K 参考图，实际确认检查点后开始采集。实机接入与视觉质量分开记录。 |

## 可复用的场景证据与未合格路线

| 游戏／线路 | 已有原证 | 固定范围／下一次选法 |
| --- | --- | --- |
| 仙剑7 DX12 | 12/05 旧 4K 流程实际自动识别「继续」，110.sav 后进 map 1001，约 5.746 s。12/08 独有 Steam 启动标记绑定实际游戏，1080p 菜单人工核位置后自动点击，103.sav 进入 Level_001、采集并恢复。 | [PAL7](PAL7.md) 现接入独有 Steam 启动标记、4K 自动菜单和新日志读档确认；已通过当前安装无启动预检，组合首次实机待验。旧 110 检查仍可离线复用。 |
| 博德3 Vulkan | 12/08 同一 Steam 请求、Action、启动器和 Vulkan 实际父链已证，取得窗口后未进档。旧 r19 已证两次稳定「继续」、指定档、实际进入 Running、采集及恢复。 | [BG3 固定入口](BG3.md) 结合上述首窗与进档方法，保护当前存档和安装。已做公共无启动预检和旧证正反，首次同局完整实机待验。 |
| 如龙8 DX12 | Xbox AppsFolder，旧实机菜单→02→游戏世界，Nexus 参数走 DEV。按旧时间线，保护意图到世界 76.68 s，至收尾 90.25 s；不是从进程出生计时。 | [如龙8固定 02 导航](LAD8.md) 复用六态识别和已证五键，从本轮已确权并处于前台的游戏进入 02；可用旧真实截图离线回放。Xbox 启动仍待实证激活与实际游戏 PID 的关系；旧 AppsFolder 仅返回激活请求成功。 |
| Luto | 历史标题窗口已有采集；该批没有进玩法。后续摄像流程未到目标。 | [Luto 标题验证](LUTO.md) 可直接接入本轮已确权会话；历史真实前后 OCR 均匹配。旧 Steam 启动未绑定请求和实际游戏，自动启动、进档和转镜均未开放。 |
| 女鬼桥 DX11 | D3D11 Bridge R8 曾同场景大转镜验证 AMD OF/NVOF，均已停采、退出及恢复。 | 与 DX12 独立。旧启动细节还需核实；AMD/NVIDIA 的帧节奏数据衡量的是输出表现，不是脚本周转。 |
| 森林之子 DX11 | 旧普通候选真窗口挂起、未到档；修好 D 盘探针及 XeFG 启动等待后，5cf907a 普通候选开 XeFG 实到 Day 00，正常退出及恢复。更早 10/28 的独立会话用 Steam 自动读首个 Day 00 存档，NR 多模式和恢复有回执。 | [固定 Day 00 流程](FOREST.md) 复用实际 4K 单人/继续/首档点击及游戏内外确认，当前安装已做无启动预检和原证回放。旧成功用 Steam URI；固定入口使用唯一启动标记，首次实机待验。旧裸 EXE 曾延迟转交 Steam。 |
| Mafia | 一轮真实虚拟手柄到台球桌并采集，另有玩家先入场的室内窗口。后续庭院／上楼到演出的物理采集约 13.75 s，已见对话到截停约 6.26 s，均不是整个启动或进档用时；观察器在演出前达到上限，未记录同局回玩法。 | 固定 Steam 窗口入口沿用 12/08 已证精确子进程、主窗口及保护路径，并已做无启动预检。启动后才放行公共采集；旧独立 ETW 的冷启动全窗不由该入口复刻。旧台球室／庭院需要现场逐步识别，未开放无人值守进档。 |
| 怪物猎人：崛起 DX12 | 12/08 真实 Steam nonce、窗口和 XInput A 按下/归中/拔除均有回执；后续仍为标题，未确认继续、进档或 SDR 源。 | 固定 window 或 title-probe 复用真实步骤，当前无启动预检已通过；如需验证主线另做新局。 |
| RoboCop Rogue City | 旧 Steam URI 真启动和正常关闭并核过设置；未记录具备任务因果证明的启动器到游戏父链，没有自动进档正例。 | 暂留历史启动/收尾证据，不开放无人值守操作。 |
| RE2／Cyberpunk 2077／Stellar Blade | 旧流程分别停在标题/继续确认或主菜单前；部分闭合了正常原件恢复。 | 这些失败轮次不作为默认路线。悟空、只狼则只有玩法与诊断记录，未找到现成固定自动流程。 |

## 如何读“效率”

- 仅当同游戏、同场景、同样的保护起点和采集工作一致时，比进档用时、采集净时或收尾用时。上表 Stray 4807 与 12/04 的总时长不同，采证也不同，不能据此比较手柄与键盘。旧 Stray 11/24 准备稿只有离线检查；12/07 新直启没得到游戏窗口，新 Steam 属性路线没发出启动。优先复用已经到达目标并留有恢复证明的一条。
- 每次复用只需换候选、经批准的场景/目标和现有采集器。在 DEV 接口已有的设置/日志/诊断直接用现有功能；当前工作专用脚本、原始帧、日志和备份留项目的 D 盘 tmp。固定工具源码与必要软件测试才进入本目录。
- 历史原始证据仍在原任务目录。这里整理了判断，实际工具不依赖旧任务脚本或把旧截图、存档、候选和日志提交进 Git。

## NVIDIA VFG 原窗离线逐相时序

在仓库根运行，PID 取自本次采集回执。用同一份已封存 ETL 中的 Nexus VFG、DXGI Analytic 和显示跟踪事件。`--vfg-receipt` 核对采集回执的 PID、ETL SHA-256 和 QPC 频率。大 ETL 用 `--vfg-etl-reader`，传入接受 `ETL 路径、十进制 PID、新 XML 路径` 的过滤器。过滤器保留原始 QPC，并按目标 PID 和归约所需的提供者导出。PresentMon 仍离线读取同一原始 ETL。省略过滤器时用 Windows `tracerpt`，完整 XML 到达 512 MiB 上限时停止。各导出还受启动时工作卷剩余空间一半的限制，运行中按文件大小采样检查。

采集时在启用 DEV VFG 提供者 `NRNexusXeFGGpu`（`{C00E8F13-A380-4F1C-B763-765F852B4E1F}`，Verbose）和 DXGI Analytic（`{CA11C036-0102-4A2D-A6AD-F03CFED5D3C9}`，关键字 `0x2`）的同一个 QPC 会话里启用 PresentMon 所需的显示提供者。保留应用 PID、进程创建时间和文件哈希，在同一 ETL 上导出 PresentMon 记录。DX12 与 DX11 Bridge 使用同一个 D3D12 物理呈现事件。

一档或两档的 ETL 上限为 384 MiB。包含更多档位的同窗采集按每档 256 MiB 预留，实际上限写在采集回执中。

```powershell
& $pythonPath -B ./tools/game-test/fg_timing.py --vfg-etl $etlPath --vfg-pid $capturePid `
  --vfg-receipt $captureReceipt --vfg-etl-reader $etlReader `
  --presentmon $presentMonPath --output tmp/vfg-timing.json
```

每次解析在 `tmp/vfg-analysis/run-*/work/` 预先登记 XML、CSV 和独占的 `scratch/`。导出器的工作目录和临时目录均指向 `scratch/`，包括 `tracerpt` 留下的 `RPT*.tmp`。成功、解析失败和 Ctrl+C 均在导出器退出后释放登记的 XML、CSV 和 `scratch/` 内的直接普通文件。遇到未知目录或重解析点时保留并记录到 `cleanupErrors`。`work/` 中其他未登记文件、原始 ETL、像素、归约 JSON 和工作回执继续保留。`NR_NEXUS_TEST_KEEP_RAW=1` 时按项目规则保留导出。

命令开始会打印该次工作目录。Windows 为本次解析启动一个一次性回收进程。正常结束或 Ctrl+C 由分析进程当场收尾，回收进程随即退出。分析进程被强制结束时，回收进程凭继承的进程句柄和导出器写租约确认本次写入方已退出，再仅对该次 `work` 执行现有登记回收，将 `Running` 标记为 `Failed`。可从 `artifact-lifecycle.json` 的 `disposables`、`cleanup` 和 `cleanupErrors` 核对结果。

同窗限帧对照用 `vfg-cap-stage.json` 的起止 QPC 选限帧臂，用 `baseline_start_qpc` 在 `vfg-stages.json` 找对应的 4× 自然输出臂。按同一物理链及呈现代分别统计接纳与实显。`output_limit_fps`、`output_limit_owner` 和 `output_limit_wait_count` 来自该次物理尝试。结合 B/I 间隔和计数确定软件上限是否生效。`output_fps_setting_held` 记录保存值读回。

- `vfg_timeline.attempts` 按 PID、物理交换链、窗口代、源 epoch／序号及相位保留每次尝试。`phase=0` 为 B。`dxgi_acceptance` 取同 PID／TID／物理交换链且完全位于 Nexus 调用区间内的唯一 DXGI Start／Stop 对，并要求两侧 HRESULT 一致。省略 `--presentmon` 可只做接纳归约。返忙和随后成功保留为各自的记录。
  - 异步呈现以 `StandaloneVfgIntake` 的同链、同源和入站 QPC 关联游戏线程与呈现线程。`intake_qpc` 表示 Nexus 接收基础帧的时点，`dxgi_acceptance` 仍由物理调用核定。游戏调用耗时使用游戏线程的入口和返回时间。
  - DX11 Bridge 的 `BorrowedClean` 表示入站取得 GUI 合成前场景图的读权。用过滤读取器导出 XML，按物理链、源 epoch、序号和颜色版本关联 `StandaloneVfgBorrowedCleanPack`，可确认哪张场景图实际提交了模型输入复制。事件保留源围栏、复制围栏及各自的值，复制完成时间和实显时间分别从 GPU 和显示记录取证。
  - DEV 的 `StandaloneVfgOrdinalObservation` 用物理链及成功序号关联同图：上一序号最后一次查询、本序号首次查询与 DXGI 同步钟分别计时，和原 ETL 的同图硬件呈现核对。查询区间本身不是硬件扫描区间。`StandaloneVfgBaseCopyAtPresent` 单列实际调用前是否已经观察到基础图复制围栏完成。
  - `StandaloneVfgFlipMeterRequest` 记录原窗 D3D12 队列每次真实 NVIDIA 配置请求及拒绝、复位（`Outputs=0`）；配置成功需同时看到状态和反馈为 0。`StandaloneVfgFlipMeter` 用同一队列、物理交换链、源代/序号和相位连接 NVIDIA 接管的实际调用；只把同组首插帧真实 `S_OK` 接纳后其成功序号计为驱动排帧，用同序号的独立显示事件另算实显。
  - 同一 `StandaloneVfgIntake` 的 `ReusedBaseStorage / ReusedGuiStorage` 表示此次实际入站复制使用既有且同规格的目标纹理；无 GUI 时后者为 false。`UsedRetainedStorageMask` 仅在本次确实用到已结束借期的回收缓存时置位（位 0：B；位 1：GUI）；原入站槽自身的继续复用不置位。
  - 原窗备图 `StandaloneVfgOutputPrepare / StandaloneVfgOutputChoice` 提供每次真实 CPU 录制/调用的选择时点；`FrameGpuStages`（StageGroup 4）仅在同源复制围栏退役后读回实际 GPU 指令时间。用相同复制围栏和值关联同图物理 Present，区分 CPU 开销、GPU 启动前排队、图像转换及 GUI，再按原 ETL 的同图实显判断显示尾段。
  - 已接纳同源插帧后，`StandaloneVfgRemainingHandoff` 记录仍有可读相时准备提交的选择。源入站是各 `FromArrivalUs` 的零点。`AdmissionBaseTailMs` 为入组时预留的基础帧尾耗，`CurrentBaseTailMs` 和各成本字段为本次选择的估计。按同源序号和相位对照随后的物理 Present、GPU 退役和实扫，可以复核一次选择实际用去的时间。
  - `display_status` 取同 ETL 中 PID、交换链、Present Start QPC 精确相同的唯一 PresentMon 记录。只有显式丢弃才记 `dropped`。`displayed_qpc` 从该记录的显示延迟还原。`presentmon_render_complete_qpc` 仅在同一实显记录给出有效的渲染完成时间时填写，用于分开物理 Present 的 GPU 完成与后续翻转等待。VFG 图像就绪与 NR 输入围栏仍各用自身的时间字段。`display_phase` 还要求两个同代 B 与该 I 的显示时间唯一且顺序有效。光学扫描、画面内容、完整窗倍率和跟手感须有相应的独立证据。
  - `online_pixel_witness_available` 取物理呈现事件的显式声明。新路径记录 `false`，旧事件缺声明时为 `null`。GPU 可读、接纳、实显计数与该值独立。同图是否不同于两个端点、各相像素是否互异，仍须原有端点证据或独立采得且能归属到该图的像素。采集回执的 `pixels=captured` 仅表示取得带转镜前基准的采样，逐相内容或首响仍需核对相应画面。
  - `dx11_application_present` 和 `dx12_application_present` 归属到已接纳的真实 B。按 PID、游戏线程、源 epoch 和源号选唯一成功调用，DX12 还核对物理链。异步路径从同一 B 的 `StandaloneVfgIntake` 取游戏线程和接收时点，要求该时点落在所有者调用内。同步路径用物理调用区间。B-only 的源 epoch 和源号为 0 时，DX12 仍可凭同一物理链和所有者调用区间关联。`return_qpc - entry_qpc` 为前端 Present 占用，`owner_return_qpc - owner_enter_qpc` 为呈现所有者内耗时。缺事件或关联不唯一时省略此对象。
- `vfg_timeline.sdk_runs` 来自 `StandaloneVfgSdkRun`。`run_begin_qpc` 和 `run_end_qpc` 紧贴实际 `NvVFX_Run` 调用，事件在调用返回后写入，`sdk_result` 保留原始返回码。`worker_phases.SubmitBeginQpc` 仍表示整个提交阶段的开始。若采集中有 `worker_phases.InputPackedOnCopyQueue`，它标识该源的模型输入是否由 D3D12 COPY 队列打包。未进入或未返回的调用没有 SDK Run 事件。
  - `worker_phases.FirstPhaseCalibration` 标记在冷启动时获准继续测首相的一对源帧。若 B 已接纳，worker 可继续这次求值以取得下对需要的耗时，旧对不会再发布插帧。计数实际显示时仍只使用同图显示事件。
  - `CudaObservedQpc` 是发布线程观察到本相 CUDA 导出事件成功返回的 CPU 时钟，`OutputReadableQpc` 表示对应的 D3D12 输出围栏已可读，`PhasePublishedQpc` 表示该相交给呈现线程的时点。已结组的首相校准可能有可读时点但无发布。历史端点检查路径仍保留 `EndpointEnqueuedQpc`、`EndpointCompleteQpc` 和原有发布语义。按同一输入围栏和值、代和相号关联后一相的 SDK 调用，可比较 CPU 提交与前相各阶段的先后。GPU 执行重叠与实显各需对应事件。
  - 归约按同一 PID、物理链、模型代、源 epoch、相邻源号及各自的颜色版本匹配两个真实 B 的物理尝试，要求同一输出代。`reference_base_busy_attempts` 和 `reference_base_accept_qpc` 取已核实的 DXGI Start／Stop，后者用首次可确认接纳的 Stop QPC。`run_before_reference_accept` 比较下一对的 SDK 入口与参考 B 的接纳，同一 QPC 刻度时记 `null`。SDK 返回值和实显仍分别核对。旧采集缺事件、前序调用不明或归属冲突时不填写这一比较。
- DEV 原窗夹具 `--native-intake <sdk-root>` 的 stdout 和 `StandaloneVfgNativeFixtureApplicationPresent` 记录紧贴 `AsyncWindow::Present` 的入口和返回 QPC。用源 epoch／序号和物理链关联同 ETL。夹具调用耗时从 `entry_qpc` 和 `return_qpc` 计算，涵盖这次调用内的工作。同步回执确认闭合 B 已接收，后台实际求值由相邻源对的 SDK Run 记录确认。
- DEV 的 `standalone_vfg_window_tests --native-same-pair-async <sdk-root>` 在一个 effect 上核对三相的提交、逐相 GPU 可读和末读退役，并在退休后离线核对端点相同的 I₁。`--native-same-pair-export-failure` 注入末相 CUDA 导出错误，核 I₁、I₂ 保留。`--native-same-pair-d3d-observation-failure` 在设备健康时令首相的 D3D12 围栏登记失败，核 I₂、I₃ 独立发布。三个入口使用同一 SDK 根目录。历史 `--native-same-pair-map-failure` 的原件保留当时的端点读回语义。
- 源进入 QPC、派发结果、可读时点、结组原因和剩余相位、输入／图像／复制围栏和延迟按原件保留。`input_cpu_observed_at_close_qpc` 属 CPU 观察。围栏完成值可判断采样时是否已达目标或设备是否移除，GPU 精确完成时点需单独关联。缺字段、丢事件、非唯一关联及缺显示行保留为未知。
  - 核对 VFG 的补帧输出上限时，以同一输出和源 epoch 内相邻序号的 `source_arrival_qpc` 间隔计算游戏实际供帧率。按同源的 B、各相 I 和真实显示事件另算最终帧率及完整组。`output_limit_fps` 和 `output_limit_owner` 给出物理输出端的限额与执行方。记录游戏自身的限帧设置，才能区分是谁限制了源帧。
  - `complete_base_fence`、`complete_base_fence_value` 和 `complete_base_fence_completed_at_plan` 记录完整 B 自身的快照围栏及呈现侧最近一次可读检查。模型输入围栏对应各相实际读取的颜色。
  - B 的 `final_color_producer` 给出交到 VFG 的最终色生产 fence、目标值及 Prepare 入站时的非阻塞完成值快照。`separate_host_layer` 表示本源还交出了可信的独立宿主层；最终颜色无法精确追溯的媒体层仍遵守原有准入条件。VFG 私有输入的实际入队和 worker 的 CPU 就绪观察仍分别使用 `input_fence` 和 `worker_phases`。该快照与 GPU 真正完成时刻分开解读。
  - `opportunity_from_arrival_us`、`opportunity_width_us` 和 `fixed_opportunity` 记录排帧器评估的机会。`observed_cadence` 表示有实测的同链刷新间隔或相位证据。只有 `fixed_opportunity` 为真时，本次动作采用已确认的固定刷新格。`reachable_phase_mask` 与 `reachable_base` 已计入输出准备的剩余时间。`rolling_plan` 指这次动作是否来自后台计划，`optional_hold_count` 是到这次调用前实际选择持画的机会数。`natural_base_from_arrival_us` 和 `base_first_opportunity_from_arrival_us` 分别是理想源钟时位和不插帧时此 B 的首次可达机会。实显仍按同链 `displayed_qpc` 判定。旧采集缺数时留空。
  - DX11 中，已确认为同帧的干净场景及独立宿主层可以更早建立生产围栏。原 B 继续在自己的生产值达标后读取。判断首相收益时对齐实际输入可读、I₁ 硬显和 B 入站到实显。
  - `balanced_tail_base_probe_from_arrival_us` 在已确认排队前驱实际出屏后、末相成功接纳且共享了既有 B 等待时记录。用同一组 I₂、I₃ 和 B 的实显核间距，用 `base_target_from_arrival_us`、前端占用和 B 实显核实际交付。
  - 0554 等使用旧定时试验的原件保留 `queued_present_*` 字段。预定时点以源进入 QPC 为起点，实际释放按同 PID、同围栏、足够的完成值和成功返回关联。`queued_present_release_forced` 标明撤销等待时的提前放行。接纳和出屏继续使用 DXGI 与显示事件。
