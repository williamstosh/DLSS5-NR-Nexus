# NR Nexus 预设格式

预设保存插件配置选择，不包含运行时 DLL、模型、游戏数据或测量结果。扩展名为 `.nrnexus.json`，内容为 UTF-8 JSON。例如：

```json
{
  "format": "nr-nexus-preset",
  "schema_version": 1,
  "metadata": {"name": "Example", "description": "A shared look"},
  "scope": "quality",
  "settings": {"NRIntensity": 0.8, "NRStyle": 1, "NRAutoMask": true}
}
```

示例中的数值只是选择示例，不代表内置默认值。`metadata` 可省略；支持字符串 `name`、`author`、`description`、`source_game`、`created_with` 及字符串数组 `tags`。`created_with` 是来源说明，不代替 schema，也不指定要加载的 DLL。文件最多 256 KiB、嵌套最多 8 层、配置最多 512 项；具体字符串长度限制见 [存储实现](../preset_store.hpp)。

## Unicode 文本约定

JSON 与插件内部文本使用 UTF-8，Windows 文件操作使用宽路径；名称转换及剪贴板交换显式使用 UTF-8／UTF-16，不按系统 ANSI 代码页解释。字符串长度上限按 UTF-8 字节计，名称／作者／来源游戏各 128 字节，描述 2048 字节，并非同数量的中文字符。超出上限的文件会被拒绝。生成安全文件名可能替换路径分隔符等非法文件名字符，但不改写 metadata 中的显示名称。

不做 Unicode 规范化或转写：组合字符、重音及不同文字的原始编码应原样保留。文件名显示、检索与重命名不使用翻译后的菜单文字作为标识。格式可保存 emoji 等补充平面字符；叠加层使用标准 ImGui 输入框原位编辑，描述使用多行输入框。实际输入法行为取决于 ReShade 输入宿主，字符显示取决于宿主 ImGui 与字体；格式支持 Unicode 不代表实际 IME 输入已通过验证。不猜测系统代码页，也不对已保存乱码自动逆转换。

编辑输入框仅改变当前表单文字，不写配置或预设文件；保存、导出、应用预设仍走原有显式操作及校验。输入框受各自 UTF-8 缓冲区容量限制。叠加层缺字应调整 ReShade 字体，而非重新编码正确数据；宿主的字符范围不改变 Schema v1 的文本表达能力。

## 范围与字段规则

[preset_fields.hpp](../preset_fields.hpp) 是字段名称、分类和数值边界清单；键名区分大小写。`FieldRule::Category` 包含下表五类；`label` 为可交给现有翻译器的英文键，`group` 为显示分组，二者均不是持久化标识。`pass=0` 表示全局或全链，`1` 表示基础层，`2..4` 表示附加层。全局 `NRSkinIndependent` 影响所有层。

| `scope` | 包含内容 |
| --- | --- |
| `quality` | `QUALITY`：基础模型强度、模型、style/tone/structure/skin/mask/model UI correction、全局 ControlMask 参数、基础层的全局 Look 结果，以及介入点、跟随输入尺寸、共同分辨率比例和上采样 |
| `quality-multipass` | 上述画质，加 `MULTIPASS`：`NRPasses`（含基础层的总数）以及当前启用层的阶段、工作分辨率模式／比例、模型、强度、Transfer/Color、steering、独立结果和继承开关 |
| `full` | 包含未启用层保存的独立值、`COMPATIBILITY` 和 `GENERAL`。排除 `EXCLUDED`，保留有缺键语义的字段原状。仅已接入读取／应用入口的字段能够实际恢复 |

`NRHookPoint`（整数 `0..2`）、`NRFollowInputRes`（boolean）、`NRResolutionScale`（数值 `0.33..1`）、`NRLookUpsample`（整数 `0..3`）及全局 ControlMask 选项现在归 `QUALITY`。这是既有 schema 1 的字段分类扩展，不升 schema；旧文件缺少这些字段时保留当前值。ControlMask 模式范围为整数 `0..5`，blend 为整数 `0..3`，通道及 Depth Near/Far 为数值 `0..1`；Depth Far 必须大于 Depth Near。游戏 Depth/MVec 接入、HDR、FG 策略、界面偏好、快捷键和诊断仍不属于画质范围；`NRUICorrection` 仅指模型的图像 UI correction。基础 `NRTransferStrength`／`NRColorStrength` 归 `QUALITY`，附加层 `Transfer`／`Color` 归 `MULTIPASS`。上述全局分辨率键保留，上采样仍全链共享；逐层分辨率覆盖范围见下文。

0.2.0 新增 `MULTIPASS` 字段 `NRPass2Stage`、`NRPass3Stage`、`NRPass4Stage`：整数 `0..3`，`0` 与上一层相同、`1` Render、`2` Upscaled、`3` Present；默认 `0`。`NRHookPoint` 保持旧映射，继续表示第 1 层。Stage 与模型、外观和结果继承独立；导入缺失字段不重置当前值，Full 包含未启用层，Quality + Multi-Pass 仅包含启用层。倒序或不可用组合保留请求并停用执行，由 Planner／诊断说明原因，不在持久化时改写请求。NR 模型选择及旧 Runtime 回退格式不变。

| 画质字段 | loader 数值范围／类型 |
| --- | --- |
| `NRPreset` | 整数 `0..3`；保留历史 `3`，菜单不新增该选项；保存请求值，不替换为运行时回退值 |
| `NRStyle` | 整数 `0..2` |
| `NRIntensity`、`NRLocalTone`、`NRLocalStructure` | 数值 `0..2` |
| `NRTransferStrength`、`NRColorStrength` | 数值 `0..1` |
| `NRSkinStructure` | 数值 `-1..1`，包括 UI 滑条不显示的负值语义 |
| `NRSkinIndependent`、`NRAutoMask`、`NRUICorrection`、`NRControlMaskEnabled`、`NREditReuse` | boolean |
| `NRControlMaskMode` | 整数 `0..5` |
| `NRControlMaskBlendMode` | 整数 `0..3` |
| `NRControlMaskRed`、`NRControlMaskGreen`、`NRControlMaskBlue`、`NRControlMaskDepthNear`、`NRControlMaskDepthFar` | 数值 `0..1`；Depth Far 必须大于 Depth Near |
| `NRLookMode`、`NRLookStabilizeDetail` | boolean |
| `NRLookStrength`、`NRLookBrighten`、`NRLookDarken`、`NRLookColour`、`NRLookHue`、`NRLookMaxColour`、`NRLookShadows`、`NRLookMidtones`、`NRLookHighlights`、`NRLookTone`、`NRLookDetail` | 数值 `0..2` |
| `NRLookMaxBrighten`、`NRLookMaxDarken` | 数值 `0..4` |
| `NRLookHalo`、`NRLookHaloBrightSide` | 数值 `0..1` |
| `NRLookDetailRadius` | 数值 `0.25..4` |
| `NRLookStabilize`、`NRDetailStability` | 整数 `0..2` |
| `NRLookStabilizeMs` | 数值 `10..250`，毫秒 |

`NREditReuse` 是全局画质选项，保存实验性 x2 编辑复用请求，默认关闭；不按层重复。旧共享预设缺少该键时保留当前值，实际运行仍须满足[隔帧条件](USER_GUIDE.md#zh-edit-reuse)。

v0.6.1 新增质量项 `NRAdaptiveResourceStrategy`，仅接受整数 `0–3`：0 沿用 `NRAdaptiveLimitedResidency` 保存的预备方式，1 保留兼容模型，2 上限容量复用，3 上限容量按需准备。新 INI 缺键或值非法时取 0；预设缺键保留当前值，显式 0 恢复原预备方式，非法类型／范围拒绝导入。普通按需备档与策略 3 分别保存，不能互相解释。旧版可把共享预设中的新键保留为未知数据，但不应用。适用条件和实际回退见[玩家指南](USER_GUIDE.md#zh-resolution)。

v0.6.1 adds the quality field `NRAdaptiveResourceStrategy`, accepting integers `0–3`: 0 follows the preparation mode saved in `NRAdaptiveLimitedResidency`, 1 retains compatible models, 2 uses upper-capacity reuse, and 3 prepares upper-capacity models on demand. Missing or invalid INI values use 0. A missing preset key keeps the current choice; explicit 0 restores ordinary preparation, and invalid types or ranges reject import. Ordinary On-demand and strategy 3 remain separate settings. Older versions can retain the new shared-preset key as unknown data without applying it. See the [User Guide](USER_GUIDE.md#en-resolution) for requirements and fallback.

`NRPresentFrames` 属于 `COMPATIBILITY`，仅 Full 导出携带：`0` 为每次呈现处理，`1` 为游戏帧策略，执行条件见[Present 指南](USER_GUIDE.md#zh-present)。旧 INI 缺键沿用默认 `0`；导入预设缺键保留当前值，Full 的显式 `0` 必须按值应用，不能当作缺键。Schema v1、键名和 `0/1` 值义保持，退回支持此键的旧版仍可读取同一 INI／Full 预设。

`NRPresentFrames` is a `COMPATIBILITY` field included by Full exports: `0` processes every present and `1` selects the game-frame policy under the [Present conditions](USER_GUIDE.md#en-present). Old INIs without the key retain default `0`. A missing preset field keeps the current value; an explicit Full-preset `0` must be applied rather than treated as absent. Schema v1, the key and the meanings of `0/1` are unchanged, so older versions supporting this field can read the same INI/Full preset on rollback.

`NRPasses` 是整数 `1..4`。每个 `NRPass{2,3,4}` 均展开同一组字段：

| 后缀 | loader 数值范围／类型 |
| --- | --- |
| `ResolutionMode` | uint32 整数 `0..2`；默认 `0` 继承全局，`1` 跟随游戏 Guide，`2` 固定比例 |
| `ResolutionScale` | float `0.33..1`；默认 `1`，与分辨率模式分别保存 |
| `Preset` | 整数 `0..2`；`0` 继承主模型，与 steering／结果继承独立 |
| `Intensity`、`LocalTone`、`Structure` | 数值 `0..2` |
| `Transfer`、`Color` | 数值 `0..1` |
| `Style` | 整数 `0..2` |
| `Skin` | 数值 `-1..1` |
| `FollowPass1`、`AutoMask`、`UICorrection`、`LookFollowPass1`、`ControlMaskFollowPass1` | boolean；继承不删除保存的独立值 |
| `ControlMaskMode` | 整数 `0..5` |
| `ControlMaskBlendMode` | 整数 `0..3` |
| `ControlMaskRed`、`ControlMaskGreen`、`ControlMaskBlue`、`ControlMaskDepthNear`、`ControlMaskDepthFar` | 数值 `0..1`；Depth Far 必须大于 Depth Near |
| `LookMode` 至 `DetailStability` 的结果字段 | 与上表对应基础层字段同类型、同范围；没有逐层 `LookUpsample` |

## Working-resolution overrides / 工作分辨率覆盖

**简体中文：** 0.2.0 新增六个 `MULTIPASS` 键：`NRPass2ResolutionMode`、`NRPass3ResolutionMode`、`NRPass4ResolutionMode`，以及对应的 `NRPass{2,3,4}ResolutionScale`；不升级 schema，已发布 dev.8 不含此能力。模式 `0` 同时继承全局 `NRFollowInputRes` 和 `NRResolutionScale`，忽略本层保存的比例；模式 `1` 跟随有效游戏 Guide，沿用既有尺寸上限和无有效 Guide 时的比例回退规则；模式 `2` 使用本层固定比例。固定比例参考本层 Stage 的完整尺寸：Render 为 Color 有效区域，Upscaled 为游戏 DLSS 输出，而非上一层的缩小工作尺寸。第 1 层继续使用全局设置，不改变游戏 DLSS SR 的输入／输出分辨率。Stage、Model Preset、Look、Result 继承均独立于这些设置；`NRLookUpsample` 仍全链共享。

0.2.0保留跨 StageGroup 独立尺寸，例如 `Render A 100% → 游戏 DLSS SR → Upscaled B 67%` 或反向比例，并支持不含 Present 的原生 DX11 Bridge／DX12 链中，同一 Render 或 Upscaled StageGroup 的两个 Pass 使用不同工作尺寸，例如 `Upscaled A 100% → B 67%` 或反向比例。0.2.0还允许普通原生 DX11 Bridge／DX12 Present 双 Pass 使用不同工作尺寸，前提是已收到成功的进程级公共 FG Off 声明。没有该成功声明时，即使未观测到 FG 活动，仍拒绝该双 Pass 异尺寸组合；该声明作用于进程，不区分各个 viewport。该 Present 能力拒绝 FG 未知／On、Pre-FG 及 B1／混合链，不改变既有 Render／Upscaled 支持。新增 DX11 Present 双 Pass 已通过 WARP／硬件定向 GPU 自动化；真实游戏、NVIDIA 网络及性能收益未验收。同组 3 层以上仍要求实际工作尺寸一致；不支持的尺寸组合会明确拒绝该组并保留请求。不同模式／比例若解析为相同工作尺寸，不因配置值不同而判冲突。Upscaled 同阶段实现已通过定向 WARP／硬件 GPU 自动化；Render 双层的 DX12／Bridge 核心已实现，Bridge 本轮三组 HDR 场景及 DX12 本轮八场景／二十阶段均已通过 WARP／硬件 GPU 自动化，真实网络、实机画质及性能收益未验收；配置字段、继承默认值、schema 和共享上采样不变。

新增独立模式仅限 native DX11/DX12。Vulkan 旧执行器不消费工作尺寸，因此明确拒绝 `ResolutionMode=1/2`；默认 `0` 保留旧行为，不声称已实现 Vulkan 独立工作分辨率。

Quality 不携带这六个覆盖键；Quality + Multi-Pass 只导出启用层，Full 和六 Slot 快照包含未启用层。模式切回继承仍保留独立比例。导入只更改文件包含的字段；旧文件缺少新键时保留当前值，新配置默认 `Mode=0`、`Scale=1`。撤销复用现有批量快照恢复。保存请求不证明执行或 GPU 完成。

**English:** Version 0.2.0 adds six `MULTIPASS` keys: `NRPass{2,3,4}ResolutionMode` (uint32 integer `0..2`, default `0`) and `NRPass{2,3,4}ResolutionScale` (float `0.33..1`, default `1`). Schema 1 is unchanged; the published dev.8 package does not include this capability. Mode `0` inherits both global `NRFollowInputRes` and `NRResolutionScale`, ignoring the saved local scale. Mode `1` follows valid game guides with the existing size caps and scale fallback when guides are unavailable. Mode `2` uses the local fixed scale relative to the Stage's full reference: the valid Render Color region or the game's Upscaled DLSS output, never the previous pass's reduced working size. Pass 1 keeps the global controls. Game DLSS SR input/output resolution is unchanged. Stage, Model Preset, Look and Result inheritance are independent; `NRLookUpsample` stays shared.

Version 0.2.0 retains independent dimensions across StageGroups, such as `Render A 100% → game DLSS SR → Upscaled B 67%`, or the reverse scales. It also supports separate working sizes for two passes in one Render or Upscaled StageGroup on native DX11 Bridge or DX12 in a chain without Present, such as `Upscaled A 100% → B 67%`, or the reverse scales. Version 0.2.0 also permits exactly two ordinary Present passes on native DX11 Bridge or DX12 with different working sizes, after a successful public FG Off declaration for the process. Without that successful declaration, the pair remains rejected, even if no FG activity is observed. The declaration applies to the process, not to individual viewports. This Present capability rejects unknown/On FG, Pre-FG and B1/mixed chains, without changing existing Render/Upscaled support. The new DX11 Present pair passed targeted WARP/hardware GPU automation; game operation, the NVIDIA network and performance gains remain unverified. Groups of 3+ passes still require matching actual sizes; unsupported mismatches explicitly reject the group while preserving the request. Different settings that resolve to identical dimensions do not conflict. The Upscaled implementation passed targeted WARP/hardware GPU automation; the DX12/Bridge Render two-pass core is implemented, with three HDR Bridge cases and eight DX12 scenarios/twenty phases passing WARP/hardware GPU automation; actual neural-network behavior, game visuals and performance gains have not been accepted. Configuration fields, inherited defaults, schema and shared upsampling are unchanged.

Independent modes require native DX11/DX12. The existing Vulkan executor does not consume working dimensions and explicitly rejects `ResolutionMode=1/2`; the default `0` preserves its old behavior. Independent working resolution on Vulkan is not implemented.

Quality excludes these six overrides; Quality + Multi-Pass exports enabled passes only, while Full and all six Slot snapshots retain inactive passes too. Returning to inherited mode preserves the local scale. Import changes only fields present in the file: older files keep current values, and new configurations default to `Mode=0`, `Scale=1`. Undo uses the existing batch snapshot restoration. A saved request is not evidence of execution or GPU completion.

## 完整备份分类

### SDR to HDR / SDR 转 HDR

Full backups include the game's HDR settings. Select compatibility settings on import to apply them. Resetting Quality or switching NR profiles leaves HDR settings unchanged. A full reset restores HDR defaults. Restart the game after first enabling conversion. The HDR output format is negotiated automatically for the active path; legacy `NRHdrOutput` values no longer select the format. Existing HDR brightness and method settings are retained. TrueHDR limits the target to 2000 nits while preserving the saved peak for RenoFX.

SDR 转 HDR 按游戏保存，归入完整备份的兼容项。导入时需勾选兼容设置才会应用。重置画质页或切换 NR 方案会保留 HDR 设置。完整重置才会恢复 HDR 默认值。首次启用转换后需重启游戏。HDR 输出格式根据实际路径自动协商，旧 `NRHdrOutput` 值不再选择输出格式，已有 HDR 亮度与算法设置仍保留。TrueHDR 最高按 2000 尼特处理，保留 RenoFX 所用的峰值设置。

| Key / 键 | Stored integer / 存储整数 |
| --- | --- |
| `NRHdrBackend` | 0 Off / 关闭, 1 RenoFX, 2 RenoFX + HAnS, 3 NVIDIA TrueHDR |
| `NRHdrPeakNits` | 0 = Auto / 自动（默认）, 400–4000 = Custom / 自定义（尼特） |
| `NRHdrPaperWhite` | 80–400 nits / 尼特 |
| `NRHdrHighlights`, `NRHdrHudProtection` | 0–100% |
| `NRHdrHansStrength` | 0–100%; local HAnS selection (default 100%) |
| `NRHdrSaturation`, `NRHdrContrast` | 0–200% |

Auto uses RHI’s optional peak if set, otherwise the game display’s reported peak (1000 nits if unavailable). The installer hint `NRHdrRhiPeakNits` is not exported or restored by presets.

自动模式优先使用已设置的 RHI 峰值，否则读取游戏所在显示器，无法读取时采用 1000 尼特。预设不会导出或还原安装器提供的 `NRHdrRhiPeakNits`。

### 其他字段

注册表内的兼容项归 `COMPATIBILITY`：除上述四个画质字段外的 Hook/Present 策略、HDR codec／来源编码／白点／传递模式／归一化、Depth/MVec、chained history。其逐键范围以规则表及 [生产 loader](../dlssnr.hpp) 为准。`GENERAL` 包含 `NeuralUplift`、两个快捷键、截图格式／来源／布局／JPEG 质量／大小限制，以及 `NRGpuTimers`、`NRCostMeter`。

以下为 `LoadConfiguration` 在 Setting registry 之外读取的完整清单；不因缺少 `Setting` 而静默当作普通 float：

| 类别 | 字段 | 类型／合法域 |
| --- | --- | --- |
| `COMPATIBILITY` | `EnableHooks` | 整数 `0..2`：关闭、NGX + Streamline、NGX；loader 对其他非零值仍启用 NGX，预设仅接受已定义枚举 |
| `COMPATIBILITY` | `DX11Source` | 字符串 `auto`、`native`、`foreign`、`off` |
| `COMPATIBILITY` | `ForeignNr` | 字符串 `yield`、`observe` |
| `COMPATIBILITY` | `DedupeMode`、`ListStateMode` | 整数 `0..1` |
| `COMPATIBILITY` | `NRMaxWorksets` | 整数 `1..8` |
| `COMPATIBILITY` | `NRWorksetFreePolicy`、`NRDisableRelease`、`NRVkStateRestore` | 整数 `0..1`，不能因只有两个值而改存 boolean |
| `COMPATIBILITY` | `NRShutdownQuiesce`、`NRPresentBlockHudless` | boolean |
| `COMPATIBILITY` | `NRPresentWhiteSource`、`NRPresentPreFgContract`、`NRAutoFgFallback` | 整数 `0..1` |
| `COMPATIBILITY` | `NRPresentPreFg` | 整数 `0..3` |
| `COMPATIBILITY` | `NRPresentMVecUnits`、`NROutputRect` | 整数 `0..2` |
| `COMPATIBILITY` | `NRPresentHdrPedestalPolicy` | 整数 `0..2`；经 HDR policy 入口处理 |
| `COMPATIBILITY` | `NRPresentRestoreScope` | 整数 `0..1`；经 scope 成对写入和回读验证入口处理 |
| `GENERAL` | `NRCrashDump`、`UiWelcomed`、`UiIssueNotice` | boolean；后者控制 HUD 通知 |
| `GENERAL` | `UiHudX`、`UiHudY` | 有限数值 `0..100`，百分比 |
| `GENERAL` | `UiTheme` | 字符串，使用 `ui::kThemes` 的 slug；当前为 `cyber_neon`、`nexus_dark`、`fluent_light`、`midnight_oled`、`neon_violet`、`tactical_amber`、`aurora_glass` |
| `GENERAL` | `UiLanguage` | 字符串 `auto` 或 `ui::kLanguages` 的语言码，不复制另一份语言枚举 |
| `GENERAL` | `UiMode` | 字符串 `modern`、`classic` |
| `EXCLUDED` | `NRDebugBypassHdrPedestal`、`NRNormTrace`、`NRScreenshotPlanes`、`NRTelemetrySeconds` | 会话诊断，原因见下表 |
| `EXCLUDED` | `NRReportHost` | 网络／第三方上传信息，禁止预设携带 |
| `EXCLUDED` | `NRPreUpscale`、`NRGlobalTone`、`NRSdrBlackRestore` | 旧键，原因见下表 |
| `EXCLUDED` | `ConfigVersion`、`NRPresentSdrRestoreConfigVersion`、`NRPresentHdrPedestalConfigVersion`、`NRPresentRestoreScopeConfigVersion` | 配置 schema 标记，禁止直接导入 |

字符串规则的 `minimum`／`maximum` 为 NaN，表示不适用，不是数值范围。必须先走字符串适配器和枚举白名单；该 NaN 只属于 C++ 元数据，不能序列化到 JSON。加载旧 INI 时允许的未知字符串回退，不代表预设可接受任意字符串。

## 禁止导入与导出

`EXCLUDED` 即使出现在 full 中也不写入或应用。注册表中的 debug 也必须有规则，以区别“已知但禁用”与未知键。

| 字段／对象 | 原因 |
| --- | --- |
| `NRDebugBypassSdrRestore`、`NRDebugBypassHdrPedestal`、`NRDebugBypassHostLook`、`NRPresentModelUI`、`NRDebugGuideMode` | 临时诊断会改变正式处理行为；不能随分享配置传播 |
| `NRDebugHdrCaptureMode`、`NRDebugCapturePlanes`、`NRScreenshotPlanes` | 临时捕获／阶段平面选择，可能产生诊断数据；前者是 UI-only Setting，不由 loader 读取 |
| `NREditTrace`、`NRNormTrace`、`NRTelemetrySeconds` | 调试追踪／遥测输出，不属于可恢复画质 |
| `NRPreUpscale` | 已由 `NRHookPoint` 替代，仅为旧配置迁移读取 |
| `NRGlobalTone` | 已退役、无运行效果，仅读取以告知旧工具用户 |
| `NRSdrBlackRestore` | 仍影响 Legacy／旧路径，但现有生产配置只读、无正式写入入口；不能绕过新 restore policy 约束。full 不保证无损复刻此旧值，需旧 INI 备份或明确的迁移支持 |
| 四个 `*ConfigVersion`／`ConfigVersion` 标记 | 由当前迁移／策略持久化入口生成；不是用户调节值，也不能用导入文件的戳解除只读保护 |
| `NRReportHost`、网络地址、上传目标／凭据／链接 | 不携带上传信息，也不因恢复预设触发网络操作 |
| 路径、宿主配置、环境变量、未知或过时键 | 不属于此白名单；当前 loader 没有可备份的路径字段，不虚构 `NRRuntimePath` 等键 |

## 验证与接入约定

数值必须有限且在闭区间内。枚举和整数不接受小数、boolean 或字符串，不将非法枚举钳制成另一个有效选择；boolean 只接受 JSON `true`／`false`。注册项按现有 `Setting.f/u/b` 判断类型。INI loader 的有限 float 钳制和非法值回退是旧配置修复行为；导入预设应报告非法值，不静默修复后应用。

未知 `settings` 键可作为未应用数据保留并在预览中说明，不能按名称猜测类型或写入 INI；缺失字段保持当前值，不做重置或补默认。未知顶层字段／metadata、重复键、非法类型／数值及未来 `schema_version` 拒绝；未来游戏配置 schema 或只读策略不能被预设覆盖。预设 schema 与 INI `ConfigVersion` 独立。

真实默认只从现有 `Setting::fallback` 读取，当前值从 `Setting::Get()`／实际状态读取；未注册字段复用生产 loader 的现有常量、解析器和状态，不在规则表建立第二套默认值。尤其 `UiTheme` 的缺失值依赖新安装／已有配置分类，不能简单写死一种主题。

应用应复用现有 Store／Persist／SettingEffect 与配置锁、epoch 机制：模型选择与 feature 重建需保持同一 runtime turn；批量变更只触发所需的 history／host-history／recreate，不能逐行反复重建。`NeuralUplift` 启用、共同分辨率、语言和主题分别复用其现有入口；`UiTheme` 应同步主题选择及 `ui::SetTheme`，语言码用现有语言表与 `StoreUiLanguage`，布局写入 `UiMode`。

正式 `NRPresentSdrRestorePolicy`、HDR policy 和 scope 必须遵守各自的 writable／版本保护、锁及 scope 成对回读验证；导入内容不直接提供版本戳。scope 的“键缺失／继承”和 `EnableHooks` 等 attach 策略的“未显式配置”都有语义，完整备份不能把它们错误固化为显式选择。`EnableHooks`、`DX11Source`、`ForeignNr` 属启动期策略，恢复配置后应提示重启，不能声称钩子已热切换。

规则表本身只提供元数据，不实现上述适配器。主线必须为表内非注册字段提供类型、读取、验证、应用和持久化；未接入项应明确显示不支持，不能宣称 full 已完整恢复。完整备份仍只覆盖允许的插件设置，不保证跨游戏、API、SDR/HDR 或运行时版本兼容；建议在预览中明确显示兼容项和重启要求。

## Game presets and NR profiles / 全链路预设与 NR 画质方案

**Development build.** A game preset applies the previewed settings once. It can change the NR switch, SR or VSR, frame generation, SDR-to-HDR conversion and input selection. The six NR profiles keep their own models, quality and execution positions. Pass 1 uses `NRHookPoint` (`0` After SR, `1` Before SR, `2` Present). Each later pass uses its own `NRPass2Stage`, `NRPass3Stage` or `NRPass4Stage` (`0` follow the previous pass, `1` Before SR, `2` After SR, `3` Present). Changing a position leaves scene data selection unchanged. Restoring Quality or Multi-Pass leaves the game preset settings alone. Full backups store individual settings using schema 1. There is no persistent preset name that can reapply a recommendation on startup.

| Full compatibility field | Meaning |
| --- | --- |
| `NRSceneFeed` | Boolean, default `true`. Enables discovery, reconstruction and eligible in-game TAA replacement. Direct SDK inputs and automatic estimation remain available when off. |
| `NRUnifiedDLSSSR` | Boolean, default `false`. One switch covers the supported game, mod, TAA and Present paths. RTX VSR and NR keep their own controls. |
| `NRDLSSSRMode` | Target quality. `0` Game default, `1` Performance, `2` Balanced, `3` Quality, `4` Ultra Performance, `5` Ultra Quality, `6` Native AA / DLAA, `7` Ultra Quality+. |
| `NRDLSSSRQuality` | Selects the ratio to edit only. `0` selects none, `1–7` use the mode order above. |
| `NRDLSSSRUnifiedRatio` | When true, use `NRDLSSSRGlobalRatio`. Otherwise use the target mode’s `NRDLSSSRRatio…`, following the game mode when the target is `0`. A ratio of `0` clears the override. `3333–10000` means 33.33–100% per axis. Both sets of ratios remain saved. |
| `NRFrameGenerationInput` | FG entry request. Missing means Auto and stays absent on export. `5` explicitly selects Auto. `0` Nexus FG, `1` DLSS-G, `2` FSR FG, `3` FSR 3.0 FG, `4` XeSS-FG. Choosing an input does not enable FG. |
| `NRPresentGuides` | The integers `0`, `1` and `2` round-trip unchanged. They have no effect on processing. |

**Restore automatic sources** enables Scene Feed and keeps the FG input, algorithm and pending manual selections. The motion estimator and its AMD and NVIDIA settings belong to the game. Full backups include them. New NR profiles and quality resets leave them alone.

**Upgrading DLAA.** Migration requires both `NRNativeDlaa=1` and `NRTemporalGuideEstimation=1`. Explicit `NRSceneFeed` or `NRDLSSSRMode` values, including false or zero, take priority. If SR was already on, it keeps its ratios and follows the game's quality mode. Otherwise SR turns on with Native AA / DLAA (`6`). If the active global ratio would reduce the image, SR switches to per-mode ratios. If the Native AA ratio would still reduce the image, Game default (`0`) allows DLAA at Present. Both sets of ratio values are preserved.

An old Full backup imported with compatibility enabled uses the same rules. A missing estimation flag uses the previous local value. Missing ratios keep their local values. If the SR switch is missing and SR is already on, the current target stays selected. Quality files and Slots never enable SR this way. New Full backups omit both old switches, `NRSceneTAA` and `NRSceneMotionPolicy`.

**Import and export in the overlay.** Missing keys keep the destination value. Explicit zero is preserved. New NR profiles and ordinary quality captures omit scene settings.

| Action | What happens to `NRPresentGuides` |
| --- | --- |
| Apply a Full backup or an older quality file to the game | **Include game compatibility settings** allows an explicit value to be stored in the game INI. Undo restores the previous value or removes a newly added key. Full export omits the key if absent. |
| Import or export a saved Slot directly | A quality file retains the Slot’s own value. Quality + Multi-Pass also retains all saved passes, including inactive ones. Selecting the Slot never copies its legacy value into the INI. |
| Assign to a custom Slot in the preset manager | A Full backup leaves the Slot’s legacy value alone. An older quality file replaces it only with an explicit value and compatibility enabled. Ordinary Quality + Multi-Pass imports use enabled passes only. |

For an official Slot, an explicit `overrides` value takes precedence over `snapshot`. Custom Slots use `snapshot`. Older Slots may retain `NRNativeDlaa` and shared motion parameters alongside `NRPresentGuides`. These values stay with the Slot for export and do not change game settings on selection.

**开发版本。** 全链路预设按预览一次性应用 NR 总开关、SR 或 VSR、补帧、SDR 转 HDR 和输入来源。六个 NR 槽独立保存模型、画质和执行位置。第 1 层使用 `NRHookPoint`（`0` 超分后、`1` 超分前、`2` 呈现）。第 2–4 层分别使用 `NRPass2Stage`、`NRPass3Stage`、`NRPass4Stage`（`0` 跟随上一层、`1` 超分前、`2` 超分后、`3` 呈现）。改变执行位置不影响场景数据的选择。恢复画质或叠层默认值会保留全链路设置。完整备份沿用 schema 1，保存各项实际选择，启动时不会按预设名称重新应用推荐。

| 完整备份中的兼容字段 | 含义 |
| --- | --- |
| `NRSceneFeed` | 布尔值，默认 `true`。允许搜索、重建和在符合条件时替换游戏内 TAA。关闭后仍可使用 SDK 直接提供的数据和自动估算。 |
| `NRUnifiedDLSSSR` | 布尔值，默认 `false`。同一开关管理受支持的游戏、模组、TAA 和呈现路径。RTX VSR 与 NR 分别控制。 |
| `NRDLSSSRMode` | 目标画质。 `0` 游戏默认，`1` 性能，`2` 平衡，`3` 质量，`4` 超级性能，`5` 超级质量，`6` 原生抗锯齿 / DLAA，`7` 超级质量+。 |
| `NRDLSSSRQuality` | 只选择要编辑比例的档位。`0` 未选择，`1–7` 顺序同上。 |
| `NRDLSSSRUnifiedRatio` | 开启时用 `NRDLSSSRGlobalRatio`，关闭时用目标档位的 `NRDLSSSRRatio…`。目标为 `0` 时按游戏档位选取。比例 `0` 表示取消覆盖，`3333–10000` 对应宽高各 33.33%–100%。两套比例都会保留。 |
| `NRFrameGenerationInput` | 补帧入口请求。缺键时自动选择，导出时仍省略。`5` 显式选择自动。`0` Nexus FG，`1` DLSS-G，`2` FSR FG，`3` FSR 3.0 FG，`4` XeSS-FG。选择入口不会开启补帧。 |
| `NRPresentGuides` | 整数 `0`、`1`、`2` 仅按原值往返保存，不影响画面处理。 |

**恢复自动取源**开启场景输入，保留补帧入口、算法和待确认的手动选择。运动估算器及其 AMD、NVIDIA 参数按游戏保存，完整备份会携带这些设置。新建 NR 方案或重置画质时保留当前设置。

**旧版 DLAA 迁移。** 仅当 `NRNativeDlaa=1` 和 `NRTemporalGuideEstimation=1` 同时成立时迁移。若已显式设置 `NRSceneFeed` 或 `NRDLSSSRMode`，包括关闭和零值，则优先使用新设置。原本已开启的超分会保留比例并跟随游戏档位。原本关闭超分时，会开启超分并优先选用原生抗锯齿 / DLAA（`6`）。若启用的统一比例低于 100%，则转为分档比例。若此时原生抗锯齿档位仍要求缩小画面，则选择游戏默认（`0`），让呈现阶段仍可使用 DLAA。两套比例的数值均保留。

勾选兼容设置导入旧完整备份时，按同样规则处理。缺少估算开关时沿用本机旧值，缺少比例时沿用本机比例。若备份省略超分开关且本机超分已开启，则保留本机目标画质。画质文件和槽位不会通过这条规则开启超分。新完整备份不再导出上述两个旧开关、`NRSceneTAA` 和 `NRSceneMotionPolicy`。

**在游戏内导入与导出。** 缺键时保留目标原值，显式零值按原值保存。新建 NR 方案和常规画质导出均不携带场景设置。

| 操作 | `NRPresentGuides` 的处理方式 |
| --- | --- |
| 将完整备份或旧画质文件应用到游戏 | 勾选「包含游戏兼容性设置」后，文件中的显式值可写入游戏 INI。撤销时恢复原值或移除新增的键。INI 缺键时，完整导出也省略该键。 |
| 直接导入或导出已保存的槽位 | 画质文件保留槽位自身的旧值。「画质 + 叠层」还保留所有已保存的层，包括未启用层。切换槽位不会把旧值写入游戏 INI。 |
| 在预设管理器中分配到自定义槽 | 从完整备份提取画质时保留槽内旧值。只有旧画质文件明确提供该值且勾选兼容设置时才会替换它。常规「画质 + 叠层」导入只处理启用层。 |

## 当前游戏的六 Slot

Slot 不是共享预设 schema 的扩展。独立文件为 `%LOCALAPPDATA%\NR Nexus\Profiles\<32hex-id>\slots.json`，实现见 [profile_store.hpp](../profile_store.hpp)、[profile_templates.hpp](../profile_templates.hpp) 和 [profile_runtime.hpp](../profile_runtime.hpp)。0.1.0 包不包含此功能；0.2.0已通过 Release／Debug 构建及受影响自动化检查，实机交互与画质仍待验收。

manifest 严格包含 `format="nr-nexus-profiles"`、`schema_version=1`、无符号 64 位 `revision`、`owner`、`selected`、`last_applied` 和 `slots`。`slots` 恰好六个固定 ID：`official_lite`、`official_balanced`、`official_max`、`custom_slot_1`、`custom_slot_2`、`custom_slot_3`；显示名称不是 ID。每项包含 `name`（最多 128 UTF-8 字节）、`populated`、`template_version`（正 uint32）、`overrides`、`snapshot`。官方初始 populated，自定义初始为空；未选择时 `selected` 为空字符串。

资源策略独立存入同目录的 `slots.json.resource-strategy.json`，不把新键写入主文件的 `last_applied`、`snapshot` 或 `overrides`，因此 v0.6.0 仍可读写实际 `slots.json`。新版本只在扩展与主文件内容匹配时恢复显式 0 或 1–3；扩展缺失、损坏或因旧版写入而失配时，原方案仍可用，新策略回到 0。备份这两个文件可保留全部新设置。共享预设仍直接携带质量字段，不使用槽扩展格式。

Resource strategies use the adjacent `slots.json.resource-strategy.json`. The new key stays out of the main file's `last_applied`, `snapshot` and `overrides`, so v0.6.0 can still read and write the actual `slots.json`. Newer versions restore explicit 0 or 1–3 only when the extension matches the main file. A missing, damaged or stale extension leaves existing profiles usable with strategy 0. Back up both files to preserve the new setting. Shared presets continue to carry the quality field directly.

所有配置对象均须通过槽位白名单及类型、范围验证，包含未启用层的保存值。新槽仅管理 `QUALITY` 和 `MULTIPASS`。旧槽保留已有的 `NRPresentGuides`、`NRNativeDlaa` 和共享运动估算参数，官方槽中显式 `overrides` 优先于 `snapshot`。自定义槽使用 `snapshot` 中的旧值。这些旧字段只供往返保存，不参与槽位画质应用。发现非法字段时拒绝读写或应用，保留原文件。这里比共享预设中可保留的未知 `settings` 更严格。沿用 256 KiB、深度 8、每个配置对象最多 512 项、严格 UTF-8、重复键及字符串限制。未知 manifest／Slot 键和未来 schema 会被拒绝，未来 `template_version` 无法应用。

官方值从实际注册的 Setting fallback 构建模板，再合并本 Slot 显式 overrides。自定义槽直接使用 snapshot。当前官方模板版本为 4。Lite 为 Render／B／75%，Balanced 为 Present／B／67%，Max 为 Present A／B 两层／100%，第 1 层使用电影感，第 2 层使用默认风格，两层角色遮罩及角色／皮肤 0.80／0.50。官方模板升级会保留显式 overrides，自定义槽沿用已有选择。画质和性能仍需按具体游戏与设置比较。

INI 的 `ProfileGameId` 是随机 128 位身份，以 32 位十六进制定位目录；runtime 的 `owner` 为小写 EXE 路径 UTF-16 字节的 SHA-256 摘要（64 位十六进制），不是原始路径，也不是可分享预设字段。迁移安装位置或复制 INI 后若 owner 不符，会创建新 ID、复制 Slot 数据并保留当前游戏配置，不自动应用；不承诺自动合并不同商店／安装版本。首次升级不自动套用官方模板；重启仅在运行配置与 `last_applied` 匹配时恢复选中关联，外部重载导致配置变化时解除关联而不捕获为 override。

写入用同目录安全独占 lock 文件和 revision CAS；成功后 revision 加一，失败保持调用方状态。临时文件写入、flush、回读、重解析后通过句柄原子重命名，拒绝不安全路径、重解析点及硬链接。损坏／未来格式文件不覆盖，只读配置不绕过；CAS 冲突需停止并发编辑、重启重载后重试，不自动合并。普通编辑约 500ms 防抖，切换先等待保存成功；保存失败不继续切换。强退可能丢失最后尚未完成的 Slot 写入；ReShade 正常游戏设置的持久化语义独立，不声称磁盘／GPU 原子事务。
