# Luto：验证标题菜单采集边界

已有本次测试确权的 `Luto-Win64-Shipping.exe` 和前台 HWND 时，调用公共 OCR 会话来验证采集边界：

    from luto_scene import confirm_owned_title
    confirm_owned_title(session, deadline, phase="before")
    # Run the existing caller's bounded capture.
    confirm_owned_title(session, deadline, phase="after")

`deadline` 以 `time.monotonic()` 为时钟，在上层采集和退出预算内传入。该函数保存同一窗口的实际 OCR 与图，并写标题回执；不向游戏发键、改配置或替上层退出。旧 `-applaunch` 未将本次请求与 Shipping 绑定，固定入口不自动启动或认领玩家进程。

## 离线核旧证

    python -B tools/game-test/luto_scene.py --before <existing-ocr.json>
    python -B tools/game-test/luto_scene.py --before <before-ocr.json> --after <after-ocr.json>

输入是项目现有 OCR 工具的 JSON（含 lines，每行含 text、words）。忽略空格和英文大小写，要求在同一语言同时读到「新游戏／选项／制作团队／退出到桌面」或原英文对应四项。匹配退出 0，无匹配退出 1，输入读取/格式异常退出 2。给两份输入时确认的是采集两端的画面，中间行为仍看实际采集回执。

2026-12-05 的原现场用这四项识别确认主菜单，核完实际运行库后采集，再用同一规则验证末端。固定工具复用标题识别和已确权窗口的采集边界检查；尚无确认有效的自动进档或转镜路径。沿用现有 OCR/采集器与 DEV 配置接口；标题匹配不是玩法或上屏证据，不用于此前暂停的菜单三角调查。
