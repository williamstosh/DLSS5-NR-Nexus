# UI 离屏预览与文档配图

预览直接调用生产 `OnOverlay`／ImGui 控件，并由现有 `render-ui-captures.py` 栅格化 DrawData 和字体图集。状态、方案库和剪贴板为隔离的合成夹具，不读取个人配置，不启动游戏。图片不能代替游戏内焦点、GPU、画质或性能验收。

## 使用

先按 README 准备 Windows 构建环境、固定宿主及生成的 Shader include。Python 需 NumPy、Pillow；可传 `-PythonExecutable <python.exe>`，或设置本进程 `NR_NEXUS_PYTHON`，也支持 PATH 中的真实 `python.exe`（不支持 WindowsApps 占位程序）。

```powershell
./tools/preview-ui.ps1                                      # Quick
./tools/preview-ui.ps1 -Mode Full                           # 重要布局／主题重构
./tools/preview-ui.ps1 -Scenario quality                    # 单页的登记场景
./tools/preview-ui.ps1 -Scenario model-dropdown,preset-save # 精确场景
./tools/preview-ui.ps1 -Scenario scene-rules-en,scene-rules-zh,compatibility-report-en,compatibility-report-zh
./tools/preview-ui.ps1 -Scenario dlss-sr-en,dlss-sr-zh     # 统一 DLSS 超分控件与驱动反馈
./tools/preview-ui.ps1 -Scenario video-sr-en,video-sr-zh   # VSR 放大、同分辨率去模糊与 NR 顺序
./tools/preview-ui.ps1 -Scenario sdr-hdr-en,sdr-hdr-zh      # HDR 后端切换、HUD 保护和实际输出状态
./tools/preview-ui.ps1 -Documentation Check                 # 候选＋比较，不替换
./tools/preview-ui.ps1 -Documentation Update                # 校验后只替换有意义变化
./tools/preview-ui.ps1 -Documentation Update -DocumentationImage quality,quality-zh,dlss-sr,dlss-sr-zh
./tools/preview-ui.ps1 -Documentation Update -DocumentationImage video-sr,video-sr-zh
./tools/preview-ui.ps1 -Documentation Update -DocumentationImage sdr-hdr,sdr-hdr-zh
./tools/preview-ui.ps1 -ArchiveName layout-milestone         # 显式保存重要快照
```

本地总览为 `artifacts/ui-snapshots/latest/index.html`，直接用浏览器打开，无需服务器；原图在 `latest/images/`。`previous/` 保留上一成功快照，页面提供同场景对照；`history/` 仅由显式归档产生。`manifest.json` 记录源码提交、工作树文件哈希、字体／构建输入、主题语言、场景、区域和图片哈希。文档同步后的工作树状态另记，捕获时输入身份保留。

指定 `-Scenario` 的定向结果独立轮换于 `artifacts/ui-snapshots/selected/latest/` 与 `selected/previous/`，不会替换完整总览；页面及元数据明确标记 selected 范围。

`tools/run-tests.ps1 -Suite ui` 通过后，若工作树中 `ui/` 或混合实现头的 UI 相关差异命中，默认生成 Quick；`-UiPreview Quick|Full|None` 可显式选择。普通业务修改不强制触发。自动检测是差异启发式；已提交的 UI 修改或间接布局影响可显式选 Quick。快照失败单独报错，不算视觉验收通过。Full 预览与测试产物的 `-RetentionMode Full` 是不同维度。

## 场景与长图

登记入口是 `tests/ui_snapshot_cases.hpp` 的 `Scenario` 列表及同文件动作分支。新增交互时复用 frame／find／click、真实鼠标和键盘事件，补充动作断言及语义区域；不要复制玩家 UI。`captures.json` 的 expected 集合必须与实际结果一致。

Quick 使用 Cyber Neon／简体中文，包含实际页面的“展开全部／折叠全部”、模型选择、方案库任务、确认窗、辅助输入入口及代表性 Pass／诊断状态。Full 另作已注册主题、中英与长文本、多宽度／字号的正交覆盖；文档模式覆盖现有七个主题，原有完整菜单回归矩阵仍独立运行。

Quick 场景 `carrier-controls-en` 和 `carrier-controls-zh` 在独立面板中验证排队上限、Present 阶段的 DLSS 超分和驱动配置。英文常规宽度展示可编辑的送显配置、与请求不同的排队读数及一次 NR 后从 1920×1080 放大至 3840×2160 的回执。中文窄窗展示游戏共享配置的只读提示、排队上限待确认和超分尚未接入时的尺寸提示。同一窄窗另有 `carrier-controls-light`（Fluent Light）覆盖明亮主题的标签、状态及控件对比度。两者都通过实际下拉框切换模拟 PID，核对 VRR 策略、垂直同步、限帧及读数与请求一致时提示消失。源端兼容选项使用合成 DX10 控制通道核对游戏深度、分辨率保留、游戏队列及游戏垂直同步的请求、失败重试、保存回执和本次启动值；未向真实游戏配置写入。驱动数据与回执均为合成值，不访问实际 NVIDIA 驱动配置。捕获区域为 `carrier_controls`。

画质页的 Quick 场景 `dlss-sr-en` 和 `dlss-sr-zh` 分别模拟 XeSS 和 FSR 转入 DLSS SR。夹具通过生产控件验证推荐、自动和手选 K，调用同一尺寸提交入口切换 DLAA、精确比例、画质档与跟随游戏。未取得当前输出的尺寸控制证据时只显示实际比例。另检查旧分档配置恢复、有效输入、创建参数及驱动反馈。文档场景 `doc-dlss-sr` 和 `doc-dlss-sr-zh` 统一使用 XeSS 示例，按“处理与兼容性”标题至驱动覆盖行的实际边界裁出 `dlss-sr.webp` 和 `dlss-sr-zh.webp`。示例中游戏选 XeSS 平衡档，该档单独设为 66.67%，DLSS 按输入尺寸以画质档创建。请求预设 K，驱动报告覆盖为 M。回执为合成数据。

VSR 的 Quick 场景 `video-sr-en` 演示从 1920×1080 放大到 3840×2160，`video-sr-zh` 演示在 1920×1080 下去模糊。两者都操作画质页的模式、画质、强度和 NR 次数控件，先检查未接入提示，再用合成回执展示 Present 阶段在 VSR 前后各执行一次 NR。文档场景 `doc-video-sr` 和 `doc-video-sr-zh` 统一使用放大示例，按“处理与兼容性”标题到“VSR 输出”完整数值行的边界裁出 `video-sr.webp` 和 `video-sr-zh.webp`。帧数提示统计已接收的基础帧，不能据此判断屏幕实际显示了多少帧。

画质页的 `sdr-hdr-en` 和 `sdr-hdr-zh` 通过实际控件选择转换后端，切换峰值亮度自动／自定义模式并调节 HUD 保护滑块。输出格式由实际链路自动决定，无手动格式控件或保存键。夹具模拟首次未接入、原生／外部 HDR、回退到 RenoFX、待确认、关闭及已接入的状态，检查首开重启提示、无实际格式时的状态显示，以及实际 HDR10／scRGB 与内部编码不同时的只读输出。英文 Quick 展示 RenoFX + HAnS 与 HDR10，中文窄窗口展示 NVIDIA TrueHDR 与 scRGB。文档场景 `doc-sdr-hdr` 和 `doc-sdr-hdr-zh` 统一展示前者，按「SDR 转 HDR」到「HDR 输出」裁出 `sdr-hdr.webp` 和 `sdr-hdr-zh.webp`。亮度为合成回执中的目标值。

补帧页的 Quick 场景为 `frame-generation-en` 和 `frame-generation-zh`；被动 F11 场景为 `frame-generation-f11-en` 和 `frame-generation-f11-zh`。夹具通过生产控件先选插帧算法，再在「输出方式」中切换排帧，核对保存、重进页面及当前窗口回执。DLSS-G 同时是输入和算法，测试按打开的选单定位。独立 HUD 回调验证无实显回执时不估填输出。运行状态是隔离的合成输入，不是游戏实显。

`frame-generation-dlss-mfg-en` 和 `frame-generation-dlss-mfg-zh` 通过补帧页确认从 DLSS-G 切到 XeSS-FG 时保留 6×，核对固定档、动态倍率上限、退出动态后的写盘与本局 DLSS-G 3× 回执，并确认没有独立的动态目标输入。交互用例还检查驱动垂直同步的强制关闭、默认开启和继承全局，Reflex 和驱动共用的 VRR 档、自定义、取消、继承全局的成功与失败，以及已生效和待重启的驱动上限。当前窗口为合成状态。

`frame-generation-dlss-mfg-vfg-en` 和 `frame-generation-dlss-mfg-vfg-zh` 选择纯颜色的 NVIDIA VFG，核对画质和固定倍率的保存、独立 VFG 控件的隐藏，以及合成 Streamline 回执确认 4×、拒绝 6× 时的显示。F11 场景另核对过期的排帧回执不会被算作当前成功组。

`frame-generation-frayxel-en` 和 `frame-generation-frayxel-zh` 核对 Frayxel 的纯颜色帧输入、独立画质档位、与 VFG 间切换保留各自档位及共用 Streamline 倍率；合成窗口回执确认 Frayxel 4×，不冒充游戏实显。

`frame-generation-vfg-en` 和 `frame-generation-vfg-zh` 是 NVIDIA VFG 的 Quick 场景。通过补帧页修改并回读倍率和模型。场景用合成 DX12 窗口核对所请求、已保存和本局生效的值，以及缺少 Maxine 运行库时的提示。

`foveated-monitor-en` 与 `foveated-monitor-zh` 验证 F11 详细视图把选中的工作比例、实际送模尺寸与当前布局分列。使用合成的已完成状态分别核对中心采样和回落常规布局；真实工作尺寸另由原生阶段夹具验证。

`motion-estimator-en` 和 `motion-estimator-zh` 在「通用 → 场景数据」操作实际运动估算控件，核对选项顺序、保存值和 NVOF 标签。英中原图同时显示 Scene Feed 开启、画面运动分层和检测静止界面元素默认关闭。

诊断页的四个 Quick 场景在独立面板中调用生产报告控件，捕获区域为 `scene_report`。英文宽度为 760 像素，简体中文为 480 像素。

- `scene-rules-en` 和 `scene-rules-zh` 展开场景感知规则，显示当前版本、下次启动生效的版本、Bridge 已确认的深度规则和 Carrier 正在学习的运动规则。夹具提供合成缺失信号和同帧 NR 使用 NVOF 的回执，由实际提示逻辑判断是否显示 TAA 设置建议。
- `compatibility-report-en` 和 `compatibility-report-zh` 取消勾选显卡与驱动信息，检查旧预览失效、合成昵称脱敏和未选规则排除，并展示可编辑的报告、JSON 预览与手动导出入口。场景只在内存中准备报告，不收集本机诊断、不保存报告、不访问剪贴板、不打开浏览器或检查更新。

`amd-flow-feedback-en` 和 `amd-flow-feedback-zh` 在 480 像素宽的画质页选中高质量，通过合成回执核对高质量已生效、回退后的常规已生效、正在准备高质量和待确认四种状态。独立补帧领用高质量运动时，画质页在领用行显示档位，分析尺寸回退原因通过悬停查看。诊断页直接显示回退原因、采样预留量和重访执行量及各自的申请量。两张快照均保留高质量已生效的画质页画面，并标记分析网格和状态区域。

在线更新的 Quick 场景为 `updates-checking`、`updates-available`、`updates-error`、`updates-downloading` 和 `updates-complete`。英文另有 `updates-available-en`（窄宽度）与 `updates-complete-en`。场景将合成快照交给生产更新面板。文档模式复用完成状态，按面板实际边界裁剪 `updates.webp` 与 `updates-zh.webp`。

完整页面保持真实宽度、字体及间距，按实际内容增高虚拟视口，稳定后要求内容区无未捕获滚动范围且底部在界内，不拉伸、不拼接。下拉、Tooltip、模态窗及滚动检查使用独立真实视口。原生文件选择器、Unicode 编辑窗口及 IME 候选不属于 ImGui DrawData，沿用原有专项测试；离屏预览只展示其 ImGui 入口。

夹具使用本机系统字体，中文已覆盖；没有加载 ReShade 的 ForkAwesome 图标字体，状态卡的部分图标可能显示替代字形，覆盖报告保留此限制。控件布局与文字的离屏检查不认证该图标或宿主实际字体的保真。

## 文档同步与质量判断

`-Documentation Check` 和 `-Documentation Update` 均生成完整的双语候选，不能与 `-Scenario` 组合。仅在 Update 时可用 `-DocumentationImage` 指定要写回的文件名（省略扩展名），例如 `video-sr,video-sr-zh` 只更新 VSR 的中英配图。

文档模式使用同一场景执行器，额外生成中英文文档场景。`regions.doc` 来自当前帧真实控件／子窗口几何，裁剪越界、空图、语言或元数据不匹配均失败；不再用历史固定像素坐标。旧 `NR_NEXUS_DOC_CAPTURES` 仍能生成 `doc-*.json`，并可用原 renderer 的 `--documentation --format webp` 导出。

旧环境变量入口仍先执行原菜单回归矩阵，再生成文档场景；新的 preview 入口才使用独立快速捕获路径。

候选在 `latest/documentation/`；`docs-report.json` 提供新旧哈希、尺寸、像素变化率。Update 仅复制达到变化阈值的候选到稳定的 `docs/images/ui/*.webp`。阈值用于避免细微像素噪声，不能代替 Codex 检查原图：应核对中文、中英文对应、完整控件组、字形、遮挡、说明及版本边界。无法确认时用 Check 保留旧图。README 只选特色区域；User Guide 补充操作图，不使用整套开发长图替代文档。新增图片引用及相邻说明由 Codex 同步维护，工具不会改写项目定位、来源或发布声明。

## 产物与故障

README 的紧凑组合图可运行 `python tools/compose-readme-ui.py`，从已经审核的中英文文档单页生成候选，不重新捕获或改变生产控件。固定布局为左上模型与工作分辨率、左下 F11 监视器、右侧叠层。候选位于 `artifacts/ui-snapshots/readme-collage/`；报告记录源图哈希、裁剪区域、等比例缩放、位置和压缩参数。逐张检查文本、完整控件组及语言后，再将 `overview-zh.webp`／`overview.webp` 复制到 `docs/images/ui/`，同步 README 中英文图下注释。指南继续引用原始单页；组合图不替代完整菜单或实机验收。

仅完整成功且源码输入未变化的候选可进入 latest。失败保留 `.work-*`／`.pending-*` 和 `last-failure.json`；旧 latest 不受影响，部分渲染的总览标记 partial 并列出失败项。

Standard／Full／Acceptance 均由现有 helper 清理登记的编译中间文件；本次预览的成品、日志和输入身份保存后，自动清理已成功且退出的原始 JSON／RGBA／可执行工作目录。轮换同样覆盖三种模式，仅清理本系统拥有、未被修改的旧成品；额外文件、哈希变化、重解析点、清理拒绝均保留并报告。失败运行的登记项也自动清理，旧工作目录由容量维护收缩并留下异常样本。专项完整原始数据集仅在启动前显式设置 `NR_NEXUS_TEST_KEEP_RAW=1` 时保留，选择记录在生命周期及预览拥有权标记中。

验证入口：`tests/test_capture_artifacts.py`、`tests/test_ui_snapshot_artifacts.py`、`tests/run-ui-preview-artifact-tests.ps1`，以及原有 `tools/run-tests.ps1 -Suite ui`。
