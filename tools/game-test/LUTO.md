# Luto：验证标题菜单采集边界

    python -B tools/game-test/luto_scene.py --before <existing-ocr.json>
    python -B tools/game-test/luto_scene.py --before <before-ocr.json> --after <after-ocr.json>

输入是项目现有 OCR 工具的 JSON（含 lines，每行含 text、words）。忽略空格和英文大小写，要求在同一语言同时读到「新游戏／选项／制作团队／退出到桌面」或原英文对应四项。匹配退出 0，无匹配退出 1，输入读取/格式异常退出 2。给两份输入时确认的是采集两端的画面，中间行为仍看实际采集回执。

2026-12-05 的原现场用这四项识别确认主菜单，核完实际运行库后采集，再用同一规则验证末端。固定工具只复用标题识别，未覆盖加载存档、转镜、模块/补帧判定或游戏启动和退出。沿用现有 OCR/采集器与 DEV 配置接口；标题匹配不是玩法或上屏证据，不用于此前暂停的菜单三角调查。
