# 如龙8 Xbox DX12：只读场景识别

在仓库根目录，用 Pillow、NumPy 及已保存的客户端图运行：

    python -B tools/game-test/lad8_scene.py --image <4k-client.png> --reference-dir <approved-local-refs> --state slot
    python -B tools/game-test/lad8_scene.py --image <880x495-past-preview.png> --preview --reference-dir <approved-local-refs> --state world

识别状态为 title（标题提示）、main（主菜单）、slot（同一 02 存档行）、no/yes（读档确认焦点）、world（已验证的固定游戏画面）。输入是 3840×2160 的游戏客户端画面，或显式使用 --preview 传历史工具保留的 880×495 缩图，不套其他 UI 布局或任意游戏场景。普通状态的 scores 是局部相关系数；确认态依次输出弹框背景相关、问题文字的最佳相关，以及 Yes、No 的金色焦点比例。匹配退出 0，无匹配退出 1，无法读取或几何不符退出 2。

参考图使用历史 f43 游戏流程的同一套 880×495 RGB 文件，按所需场景提供 title-prompt.png、main-menu.png、manual-slot-02.png、confirm-read-02.png、yes-highlight.png、stationary-world.png。确认 No 需要两张参考图（No 背景、Yes 问题字样）；确认 Yes 只用 Yes 参考图。流程应在打开确认弹框前独立核 02。保留参考图在获准的本机 D 盘位置，由 --reference-dir 明确传入；不将玩家截图和存档提交到仓库。复用原 LANCZOS 缩放与三处存档区域。确认态沿用后续已在历史真图验证的简中小范围修正：弹框背景、窄问题文字区和金色焦点须同向，且另一个按钮不能也亮。

原 f43 Xbox 实机验证过标题、02 和游戏世界，Nexus 设置通过 DEV 变更。旧 AppsFolder 启动返回成功状态而未直接绑定任务的进程，因此这里迁的是证据判断，不进行启动、输入、配置修改或退出，也不将世界图识别等同于 NR 成功或实际上屏。可从已独立拥有进程、确认前台的现有测试器调用 Python 函数，或在已有证据上用 CLI。
