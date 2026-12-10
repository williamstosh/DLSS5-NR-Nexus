# 森林之子 Steam／DX11：Day 00

在仓库根执行：

```powershell
./tools/game-test/run-steam-game.ps1 -Game forest -Scene window -Preflight
./tools/game-test/run-steam-game.ps1 -Game forest -Scene day-00 -Preflight
./tools/game-test/run-steam-game.ps1 -Game forest -Scene day-00
```

- `window` 核对本次游戏窗口及插件映射；`day-00` 依次确认「单人游戏」「继续」「首个 Day 00」三处真实画面，每处确认后点击一次。场景必须同时符合旧正例地形和点击后的 Unity 存档激活日志。已证流程使用鼠标；尚无该流程的手柄实机结果。
- 使用 4K 简中现有玩家设置。输入参考来自 D 盘私有 `.local/game-test/forest-reference/`（960×540 灰阶 `main.png`、`single.png`、`saves.png`、`world.png`），也可传 `-ReferenceDirectory`。要求唯一对应 Day 00 标记的本地单人档；核验并保护现有存档树、游戏设置和已安装候选。不会改 PlayerPrefs、分辨率或安装。
- 进档后可用 `-CaptureScript` 和 `-CaptureSeconds` 启动公共采集；同一流程负责候选映射、前台、进程退出和原件校验。采集结果与实际画面质量按各自回执判断。
- 旧 10/28 会话确实自动进入首个 Day 00、采集和恢复；12/01 普通 5cf907a 候选再确认了同一场景、XeFG 启动及恢复。旧成功用 Steam URI。新入口不复用旧 URI 的归属推断，使用本次独有 `-applaunch` 标记；当前路径、旧图和原日志已离线核过，新组合首次实机待验。
