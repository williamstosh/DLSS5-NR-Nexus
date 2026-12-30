# NR Nexus preset format / 预设格式

[English](#en-profiles) · [简体中文](#zh-profiles)

<a id="en-profiles"></a>

## Pipeline profiles and shared files

**Development version, not yet released.** Template 5 keeps six profiles per game. Shared files still use schema 1. A profile stores requests. Check the in-game status for the active path, size and FG support.

| When | What changes |
| --- | --- |
| First launch with verified empty configuration and fresh profile storage | Nexus starts with Balanced. The Manager can preview Balanced for a new draft without saving it. |
| Ordinary upgrade or restart | Existing switches, overrides and custom profiles stay in place. The selected name alone never reapplies a recipe. |
| Select Lite, Balanced or Max | Apply NR, DLSS SR, Scene Feed and FG together, then honor the profile’s explicit overrides. HDR, display color, FPS limits, fullscreen, language, shortcuts and RTX VSR stay independent. |
| Import into Custom 1–3 | Merge supplied fields into that slot. An empty destination starts empty. Select the saved profile to apply it to the game. |

| Official profile | NR starting point | DLSS SR suggestion |
| --- | --- | --- |
| Lite | Model B at 75% before SR. Present can use 50% where supported unless the earlier pass succeeded and its result was submitted to this window for this frame. | Balanced |
| Balanced | Present, model B at 67% | Quality |
| Max | Two Present passes at 100%, model A then B | Quality |

These percentages set the NR working size. Official profiles use **Recommended** for the DLSS SR model. For render resolution, a supported manual mode or ratio takes priority. Otherwise Nexus keeps the game’s valid scale. **Auto** can request the suggestion above only with an active official profile (template 5 or later), a native DLSS size query without a mode and SDK support for the target size. The Manager shows the suggestion offline.

### Which file to share

Use UTF-8 `.nrnexus.json`. An explicit zero or `false` is a value. A missing key normally keeps the destination setting. For example, this saved slot turns Scene Feed off, selects the Nexus FG entry and leaves the FG switch untouched.

```json
{
  "format": "nr-nexus-preset",
  "schema_version": 1,
  "metadata": {"name": "Custom 1", "created_with": "nr-nexus-slot/5"},
  "scope": "full",
  "settings": {"NRSceneFeed": false, "NRFrameGenerationInput": 0}
}
```

| Export | Contents |
| --- | --- |
| `quality` | Base NR look, model, hook point, NR resolution and related picture controls. |
| `quality-multipass` | Quality plus pass count and enabled layers. |
| Ordinary `full` backup | Supported game settings including inactive layers. In the overlay, include compatibility settings to restore those fields. |
| Saved profile with `scope="full"` and `metadata.created_with="nr-nexus-slot/5"` | Only profile-managed settings and the slot’s own archives, including saved inactive layers. The Manager’s custom-slot import and export use this format. |

The creator marker is case-sensitive. Unknown `nr-nexus-slot/*` versions and mismatched scopes are rejected. Exporting a narrower picture scope removes the marker and archives. Use a version that understands the marker when exchanging slots. A generic Full backup and a saved profile follow different migration rules.

When applying a file directly to the game in the overlay, select **Include game compatibility settings** for SR, Scene Feed and FG. When assigning a marked profile to a custom slot, its supplied profile fields transfer together. For an ordinary Full backup, the same checkbox decides whether to transfer compatible profile fields or just NR picture settings. Earlier picture files can restore archived estimator values through direct slot import.

### Stored requests

| Field | Meaning |
| --- | --- |
| `NRHookPoint` | `0` After SR, `1` Before SR, `2` Present. For passes 2–4, `NRPass{2,3,4}Stage` uses `0` Same as previous, `1` Before SR, `2` After SR, `3` Present. |
| `NRSceneFeed` | Boolean. Defaults to on. Off stops discovery, fitting, reconstruction, TAA replacement and Bridge depth capture. It retires captured scene history. SDK and mod inputs, optical flow and Bridge color transport remain available. Legacy SourceDepth settings retain only a precision preference. Zero or a missing key allows automatic capture when Scene Feed is on. |
| `NRScenePictureLayers` / `NRSceneInterfaceStands` | Booleans, both off by default. They enable picture motion layers and stationary UI detection while Scene Feed is on. A missing key preserves its current value. Turning off Scene Feed leaves both values intact. |
| `NRUnifiedDLSSSR` | Boolean for supported game or mod pathways, TAA replacement and Present SR/DLAA. An existing configuration without the key defaults to off, subject to the DLAA migration below. |
| `NRDLSSSRMode` | `0` no named mode (Auto or Follows the game when no ratio is set), `1` Performance, `2` Balanced, `3` Quality, `4` Ultra Performance, `5` Ultra Quality, `6` Native AA / DLAA, `7` Ultra Quality+. |
| `NRDLSSSRUnifiedRatio` / `NRDLSSSRGlobalRatio` | Auto, Follows the game and named modes use `true` and `0`. A custom percentage uses mode `0`, `true` and `3333–10000` (33.33–100% per axis). `false` uses the saved `NRDLSSSRRatio…` for the effective mode. Zero clears an override. `NRDLSSSRQuality` is the old editor selection only. |
| `NRDLSSSRPreset` | `100` Recommended chooses M for Performance, L for Ultra Performance and K for other known modes. With no known mode a fixed proportional size may guide the choice. `0` Auto preserves the game model. `10–13` request J, K, L or M. |
| `NRIndependentFG` / `NRFrameGenerationInput` | The first enables FG. The second selects the entry. Missing or `5` means Auto at startup. `0` Nexus, `1` DLSS-G, `2` FSR FG, `3` FSR 3.0 FG, `4` XeSS-FG. Selecting an entry alone never enables FG. |

**FG and missing fields.** An ordinary Full export preserves an absent FG switch, entry, backend, MFG model and Streamline limiter settings. It omits the MFG rate group when Auto is implicit. It also leaves unset XeSS and VFG rate fields and the shared dynamic target absent. An explicit zero stays in the backup. An old Full multiplier without its dynamic flag requests a fixed rate. A marked slot does not imply a missing flag. Saving current settings to Custom leaves absent device-specific backend, model, DLSS and XeSS rate choices unset. The six keys are `NRIndependentFGBackend`, `NRDLSSMFGModel`, `NRDLSSMFGMultiplier`, `NRDLSSMFGDynamic`, `NRIndependentXeFGFrames` and `NRIndependentXeFGDynamic`. The Manager does not choose a device path. The in-game recipe can adjust supported choices and leaves the FG switch and entry alone when game FG is active.

**Old configurations.** Only previously active estimated DLAA (`NRNativeDlaa=1` with `NRTemporalGuideEstimation=1`) migrates to enabled SR. Explicit `NRSceneFeed` or `NRDLSSSRMode` blocks migration, even at zero. Existing SR retains its ratios and follows the game. Otherwise the preferred mode is `6`. A reduced global ratio switches to per-mode selection. If the active Native AA ratio would still reduce the image, mode `0` permits Present DLAA. Neither set of ratios is erased.

A legacy Full import can use the previous local estimation setting when the file omits it. Omitting the SR switch preserves an already active local SR target. Legacy motion backups may supply the default AMD refinement when it is missing or invalid. These migrations do not apply to marked slots. New game backups omit the retired DLAA and estimation switches, `NRSceneTAA` and `NRSceneMotionPolicy`.

**Slot archives.** `NRPresentGuides` values `0/1/2` round-trip only. A game Full backup omits the key when absent. In a slot, this key, `NRNativeDlaa` and `NRAdaptiveTargetFPS` are archived and never applied. The FPS target remains an independent game setting. Explicit estimator settings saved in older slots can be restored when selected. Official overrides take priority over those saved settings. A custom slot uses its own snapshot.

The private `slots.json` stores `official_lite`, `official_balanced`, `official_max` and `custom_slot_1` through `custom_slot_3`. `last_applied` records the live settings used to restore the selection on restart. It does not fill gaps in a shared snapshot. Back up `slots.json.resource-strategy.json` with the manifest. For field types, storage limits and slot membership see [preset fields](../preset_fields.hpp), [shared file format](../preset_store.hpp) and [profile templates](../profile_templates.hpp).

<a id="zh-profiles"></a>

## 全链路预设与共享文件

**开发版本，尚未发布。** 每个游戏共用一组六个槽位，模板版本为 5。共享文件仍用 schema 1。预设保存玩家请求，实际接入方式、尺寸和补帧支持情况请在游戏内查看。

| 操作 | 结果 |
| --- | --- |
| 能确认游戏配置为空、槽位存储全新，且未初始化过 | 首次启动采用 Balanced（均衡）。管理器可在空白草稿中预览建议，不会自动保存。 |
| 普通升级或重启 | 保留原有开关、覆盖值和自定义槽。不会仅凭选中名称重新套用官方配方。 |
| 选择 Lite、Balanced 或 Max | 同时设置 NR、DLSS SR、Scene Feed 和补帧，再以本槽显式覆盖值为准。HDR、显示色彩、限帧、全屏、语言、快捷键和 RTX VSR 保持独立。 |
| 导入自定义槽 1–3 | 仅合并文件提供的字段。空槽不从当前游戏补值。选择已保存的槽后才应用到游戏。 |

| 官方预设 | NR 初始设置 | DLSS SR 建议档位 |
| --- | --- | --- |
| Lite（轻量） | 超分前 B 模型，75%。该层成功且结果已提交到当前窗口时，本帧跳过呈现阶段的 NR。否则可在支持的呈现阶段以 50% 运行。 | 均衡 |
| Balanced（均衡） | 呈现阶段 B 模型，67% | 画质 |
| Max（极致） | 呈现阶段 A、B 双层，均为 100% | 画质 |

百分比指 NR 工作尺寸。官方方案的 DLSS 超分模型默认为**推荐**。渲染分辨率优先采用受支持的手动画质档或比例，否则保留游戏的有效比例。只有启用官方方案（模板 5 或更新版本）、原生 DLSS 查询尺寸时未指定档位且 SDK 支持目标尺寸，**自动**才会请求表中的建议档。管理器离线显示建议档。

### 选择导出方式

| 导出选项 | 保存内容 |
| --- | --- |
| `quality` | 基础 NR 外观、模型、介入点、工作分辨率等画质设置。 |
| `quality-multipass` | 画质、层数和已启用的附加层。 |
| 普通 `full` 备份 | 可恢复的游戏设置，含未启用层。叠加层中勾选兼容设置后才恢复对应字段。 |
| 槽位分享 | `scope="full"` 且 `metadata.created_with="nr-nexus-slot/5"`。仅含本槽管理的设置、未启用层保存值和归档字段。管理器的自定义槽导入、导出使用这一格式。 |

标记区分大小写。未知 `nr-nexus-slot/*` 版本或错误范围会被拒绝。从槽位只导出画质或画质加叠层时，移除槽位标记和归档值。请用识别该标记的版本交换槽位文件。[上方示例](#en-profiles)关闭 Scene Feed、选择 Nexus 补帧入口，并保留原补帧开关。

在叠加层中直接将文件应用到游戏时，勾选「包含游戏兼容性设置」才会应用 SR、Scene Feed 和补帧。将带标记的文件导入自定义槽时，一起转入文件明确提供的受管字段。将普通完整备份分配给槽时，勾选该选项可转入受管的兼容字段，否则只提取 NR 画质。旧画质文件中归档的估算参数可通过直接导入槽位恢复。

### 存储值与迁移

| 字段 | 含义 |
| --- | --- |
| `NRHookPoint` | `0` 超分后，`1` 超分前，`2` 呈现。第 2–4 层 `NRPass{2,3,4}Stage` 的 `0` 与上一 Pass 相同，`1` 超分前，`2` 超分后，`3` 呈现。 |
| `NRSceneFeed` | 布尔值，默认开启。关闭后停止发现、拟合、重建、TAA 接管和 Bridge 深度采集，退役已采集的场景历史。SDK 或 Mod 原生输入、光流估算和 Bridge 颜色传输继续运行。旧 SourceDepth 设置仅保留精度偏好，值为 0 或缺键时仍可随 Scene Feed 自动采集。 |
| `NRScenePictureLayers` / `NRSceneInterfaceStands` | 布尔值，均默认关闭。分别控制画面运动分层和静止界面元素检测。缺键保留对应的当前值。关闭场景感知时暂停这两项功能，保留设置。 |
| `NRUnifiedDLSSSR` | 原生或 Mod 接入、TAA 接管及呈现阶段 SR/DLAA 的统一布尔开关。已有配置缺键时默认关闭，旧版有效 DLAA 按下文迁移。 |
| `NRDLSSSRMode` | `0` 不指定档位（无比例覆盖时为自动或跟随游戏），`1` 性能，`2` 均衡，`3` 画质，`4` 超级性能，`5` 超级质量，`6` 原生抗锯齿 / DLAA，`7` 超级质量+。 |
| `NRDLSSSRUnifiedRatio` / `NRDLSSSRGlobalRatio` | 自动、跟随游戏与指定档位使用 `true` 和 `0`。自定义比例用档位 `0`、`true` 和 `3333–10000`（每轴 33.33–100%）。`false` 使用生效档位的 `NRDLSSSRRatio…`。比例为零表示清除覆盖。`NRDLSSSRQuality` 只保留旧编辑器档位。 |
| `NRDLSSSRPreset` | `100` 推荐。性能档用 M，超级性能档用 L，其余已知档位用 K。档位未知时可参考固定等比尺寸。`0` Auto 保留游戏模型，`10–13` 依次请求 J、K、L、M。 |
| `NRIndependentFG` / `NRFrameGenerationInput` | 前者是开关，后者选择入口。启动时缺键或 `5` 为自动，`0` Nexus，`1` DLSS-G，`2` FSR FG，`3` FSR 3.0 FG，`4` XeSS-FG。单独选择入口不会开启补帧。 |

**补帧缺键。** 普通完整备份保留补帧开关、入口、后端、MFG 模型与 Streamline 限帧设置的缺键状态。隐式自动倍率不写出 MFG 倍率组。未设置的 XeSS、VFG 倍率参数和共用动态目标保持缺失，显式填入的零值照常保存。旧完整备份只有倍率、缺少动态开关时按固定倍率恢复。带标记的槽位不会推断缺失开关。保存当前设置到自定义槽时，未配置的设备后端、模型、DLSS 和 XeSS 倍率及动态开关仍留空。这六项分别为 `NRIndependentFGBackend`、`NRDLSSMFGModel`、`NRDLSSMFGMultiplier`、`NRDLSSMFGDynamic`、`NRIndependentXeFGFrames`、`NRIndependentXeFGDynamic`。管理器不推测硬件能力。游戏内应用官方配方时可根据已确认的支持情况调整，若游戏补帧已在运行，则保留原补帧开关及入口。

**旧版 DLAA。** 只有先前有效的估算 DLAA（`NRNativeDlaa=1` 且 `NRTemporalGuideEstimation=1`）才迁入开启的统一 SR。若已有 `NRSceneFeed` 或 `NRDLSSSRMode`，即使为关闭或零也不再迁移。已开启的 SR 保留比例并跟随游戏档位。原先未开启 SR 时优先使用档位 `6`。统一比例低于 100% 时切换到分档比例。若此时原生抗锯齿比例仍会缩小画面，改用档位 `0`，以便呈现阶段使用 DLAA。两套比例数值均保留。

导入旧完整备份时，缺失的估算开关沿用本机旧设置。若文件缺少 SR 开关且本机 SR 已开启，则保留当前目标。旧运动参数备份缺失 AMD 细化选项或值无效时可恢复其默认值。带标记的槽位不触发这些迁移。新游戏备份不写入退役的 DLAA 和估算开关、`NRSceneTAA` 及 `NRSceneMotionPolicy`。

**归档值。** `NRPresentGuides` 的 `0/1/2` 只按原值往返，游戏配置缺键时完整备份省略该项。槽内的 `NRPresentGuides`、`NRNativeDlaa`、`NRAdaptiveTargetFPS` 仅供归档，选用槽位不会应用。目标帧率仍由游戏设置独立控制。选用旧槽时可恢复其中明确保存的运动估算参数，官方槽以显式 `overrides` 优先，自定义槽读取自身 `snapshot`。

## 文件与字段参考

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

示例中的数值只是选择示例，不代表内置默认值。`metadata` 可省略；支持字符串 `name`、`author`、`description`、`source_game`、`created_with` 及字符串数组 `tags`。`created_with` 通常记录来源，保留前缀 `nr-nexus-slot/` 仅用于识别槽位文件。该标记不替代 schema，也不指定要加载的 DLL。文件最多 256 KiB、嵌套最多 8 层、配置最多 512 项；具体字符串长度限制见 [存储实现](../preset_store.hpp)。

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
| `full` | 普通备份包含未启用层保存的独立值、`COMPATIBILITY` 和 `GENERAL`。带标记的槽位只保留本槽字段及归档值。排除 `EXCLUDED`，保留有缺键语义的字段原状。仅已接入读取／应用入口的字段能够实际恢复 |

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

`NRPresentFrames` 属于 `COMPATIBILITY`，由完整备份或含此值的完整槽位文件携带：`0` 为每次呈现处理，`1` 为游戏帧策略，执行条件见[Present 指南](USER_GUIDE.md#zh-present)。旧 INI 缺键沿用默认 `0`；导入预设缺键保留当前值，Full 的显式 `0` 必须按值应用，不能当作缺键。Schema v1、键名和 `0/1` 值义保持，退回支持此键的旧版仍可读取同一 INI／Full 预设。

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

Quality 不携带这六个覆盖键；Quality + Multi-Pass 只导出启用层，Full 和完整槽位文件保留已有的未启用层。模式切回继承仍保留独立比例。导入只更改文件包含的字段；旧文件缺少新键时保留当前值，新配置默认 `Mode=0`、`Scale=1`。撤销复用现有批量快照恢复。保存请求不证明执行或 GPU 完成。

**English:** Version 0.2.0 adds six `MULTIPASS` keys: `NRPass{2,3,4}ResolutionMode` (uint32 integer `0..2`, default `0`) and `NRPass{2,3,4}ResolutionScale` (float `0.33..1`, default `1`). Schema 1 is unchanged; the published dev.8 package does not include this capability. Mode `0` inherits both global `NRFollowInputRes` and `NRResolutionScale`, ignoring the saved local scale. Mode `1` follows valid game guides with the existing size caps and scale fallback when guides are unavailable. Mode `2` uses the local fixed scale relative to the Stage's full reference: the valid Render Color region or the game's Upscaled DLSS output, never the previous pass's reduced working size. Pass 1 keeps the global controls. Game DLSS SR input/output resolution is unchanged. Stage, Model Preset, Look and Result inheritance are independent; `NRLookUpsample` stays shared.

Version 0.2.0 retains independent dimensions across StageGroups, such as `Render A 100% → game DLSS SR → Upscaled B 67%`, or the reverse scales. It also supports separate working sizes for two passes in one Render or Upscaled StageGroup on native DX11 Bridge or DX12 in a chain without Present, such as `Upscaled A 100% → B 67%`, or the reverse scales. Version 0.2.0 also permits exactly two ordinary Present passes on native DX11 Bridge or DX12 with different working sizes, after a successful public FG Off declaration for the process. Without that successful declaration, the pair remains rejected, even if no FG activity is observed. The declaration applies to the process, not to individual viewports. This Present capability rejects unknown/On FG, Pre-FG and B1/mixed chains, without changing existing Render/Upscaled support. The new DX11 Present pair passed targeted WARP/hardware GPU automation; game operation, the NVIDIA network and performance gains remain unverified. Groups of 3+ passes still require matching actual sizes; unsupported mismatches explicitly reject the group while preserving the request. Different settings that resolve to identical dimensions do not conflict. The Upscaled implementation passed targeted WARP/hardware GPU automation; the DX12/Bridge Render two-pass core is implemented, with three HDR Bridge cases and eight DX12 scenarios/twenty phases passing WARP/hardware GPU automation; actual neural-network behavior, game visuals and performance gains have not been accepted. Configuration fields, inherited defaults, schema and shared upsampling are unchanged.

Independent modes require native DX11/DX12. The existing Vulkan executor does not consume working dimensions and explicitly rejects `ResolutionMode=1/2`; the default `0` preserves its old behavior. Independent working resolution on Vulkan is not implemented.

Quality excludes these six overrides; Quality + Multi-Pass exports enabled passes only, while Full and complete profile exports preserve saved inactive passes. Returning to inherited mode preserves the local scale. Import changes only fields present in the file: older files keep current values, and new configurations default to `Mode=0`, `Scale=1`. Undo uses the existing batch snapshot restoration. A saved request is not evidence of execution or GPU completion.

## 完整备份分类

### SDR to HDR / SDR 转 HDR

Full backups include the game's HDR settings. Select compatibility settings on import to apply them. Resetting Quality or switching pipeline profiles leaves HDR settings unchanged. A full reset restores HDR defaults. Restart the game after first enabling conversion. The HDR output format is negotiated automatically for the active path; legacy `NRHdrOutput` values no longer select the format. Existing HDR brightness and method settings are retained. TrueHDR limits the target to 2000 nits while preserving the saved peak for RenoFX.

SDR 转 HDR 按游戏保存，归入完整备份的兼容项。导入时需勾选兼容设置才会应用。重置画质页或切换全链路预设会保留 HDR 设置。完整重置才会恢复 HDR 默认值。首次启用转换后需重启游戏。HDR 输出格式根据实际路径自动协商，旧 `NRHdrOutput` 值不再选择输出格式，已有 HDR 亮度与算法设置仍保留。TrueHDR 最高按 2000 尼特处理，保留 RenoFX 所用的峰值设置。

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

未知 `settings` 键可作为未应用数据保留并在预览中说明，不能按名称猜测类型或写入 INI；除前文列出的旧版迁移外，缺失字段保留当前值，显式零或 `false` 按值处理。未知顶层字段／metadata、重复键、非法类型／数值及未来 `schema_version` 拒绝；未来游戏配置 schema 或只读策略不能被预设覆盖。预设 schema 与 INI `ConfigVersion` 独立。

真实默认只从现有 `Setting::fallback` 读取，当前值从 `Setting::Get()`／实际状态读取；未注册字段复用生产 loader 的现有常量、解析器和状态，不在规则表建立第二套默认值。尤其 `UiTheme` 的缺失值依赖新安装／已有配置分类，不能简单写死一种主题。

应用应复用现有 Store／Persist／SettingEffect 与配置锁、epoch 机制：模型选择与 feature 重建需保持同一 runtime turn；批量变更只触发所需的 history／host-history／recreate，不能逐行反复重建。`NeuralUplift` 启用、共同分辨率、语言和主题分别复用其现有入口；`UiTheme` 应同步主题选择及 `ui::SetTheme`，语言码用现有语言表与 `StoreUiLanguage`，布局写入 `UiMode`。

正式 `NRPresentSdrRestorePolicy`、HDR policy 和 scope 必须遵守各自的 writable／版本保护、锁及 scope 成对回读验证；导入内容不直接提供版本戳。scope 的“键缺失／继承”和 `EnableHooks` 等 attach 策略的“未显式配置”都有语义，完整备份不能把它们错误固化为显式选择。`EnableHooks`、`DX11Source`、`ForeignNr` 属启动期策略，恢复配置后应提示重启，不能声称钩子已热切换。

规则表本身只提供元数据，不实现上述适配器。主线必须为表内非注册字段提供类型、读取、验证、应用和持久化；未接入项应明确显示不支持，不能宣称 full 已完整恢复。完整备份仍只覆盖允许的插件设置，不保证跨游戏、API、SDR/HDR 或运行时版本兼容；建议在预览中明确显示兼容项和重启要求。

## 当前游戏的六 Slot

Slot 不是共享预设 schema 的扩展。独立文件为 `%LOCALAPPDATA%\NR Nexus\Profiles\<32hex-id>\slots.json`，实现见 [profile_store.hpp](../profile_store.hpp)、[profile_templates.hpp](../profile_templates.hpp) 和 [profile_runtime.hpp](../profile_runtime.hpp)。

manifest 严格包含 `format="nr-nexus-profiles"`、`schema_version=1`、无符号 64 位 `revision`、`owner`、`selected`、`last_applied` 和 `slots`。`slots` 恰好六个固定 ID：`official_lite`、`official_balanced`、`official_max`、`custom_slot_1`、`custom_slot_2`、`custom_slot_3`；显示名称不是 ID。每项包含 `name`（最多 128 UTF-8 字节）、`populated`、`template_version`（正 uint32）、`overrides`、`snapshot`。官方初始 populated，自定义初始为空；未选择时 `selected` 为空字符串。

资源策略独立存入同目录的 `slots.json.resource-strategy.json`，不把新键写入主文件的 `last_applied`、`snapshot` 或 `overrides`，扩展与主文件内容绑定。新版本只在扩展与主文件内容匹配时恢复显式 0 或 1–3；扩展缺失、损坏或因旧版写入而失配时，原方案仍可用，新策略回到 0。备份这两个文件可保留全部新设置。共享预设仍直接携带质量字段，不使用槽扩展格式。

槽位中的配置对象必须通过[受管字段和归档白名单](../profile_templates.hpp)及类型、范围校验。遇到未来的 `template_version` 时请升级后再应用。`last_applied` 用于核对游戏运行设置与上次选择，分享时不会用它补齐自定义槽的缺失项。

INI 的 `ProfileGameId` 是随机 128 位身份，以 32 位十六进制定位目录；runtime 的 `owner` 为小写 EXE 路径 UTF-16 字节的 SHA-256 摘要（64 位十六进制），不是原始路径，也不是可分享预设字段。迁移安装位置或复制 INI 后若 owner 不符，会创建新 ID、复制 Slot 数据并保留当前游戏配置，不自动应用；不承诺自动合并不同商店／安装版本。首次升级不自动套用官方模板；重启仅在运行配置与 `last_applied` 匹配时恢复选中关联，外部重载导致配置变化时解除关联而不捕获为 override。

写入用同目录安全独占 lock 文件和 revision CAS；成功后 revision 加一，失败保持调用方状态。临时文件写入、flush、回读、重解析后通过句柄原子重命名，拒绝不安全路径、重解析点及硬链接。损坏／未来格式文件不覆盖，只读配置不绕过；CAS 冲突需停止并发编辑、重启重载后重试，不自动合并。普通编辑约 500ms 防抖，切换先等待保存成功；保存失败不继续切换。强退可能丢失最后尚未完成的 Slot 写入；ReShade 正常游戏设置的持久化语义独立，不声称磁盘／GPU 原子事务。
