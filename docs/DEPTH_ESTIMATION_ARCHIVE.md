# Archived depth-estimation experiment / 深度估算研究归档

This branch keeps the last revision before Depth Anything V2 Small (DA2) was retired from the player build: `c1feafa9f0ed76ede2f2d08dac101843285e80f3`. See [model setup and dependency pins](../host/temporal-lock.json), [export recipe](../tools/export-temporal-depth.py), [GPU backend](../temporal/depth.hpp), and [worker](../temporal/depth_worker.hpp). Model weights and binaries are not distributed in this note. Use this snapshot with its matching setup scripts and notices for historical research; it is not a current player package.

本分支保留 DA2 在玩家构建退役前的最后一版源码。输入模型、转换方法、权重来源及许可见上述链接。真实游戏深度缓冲与光流是不同功能，不随模型估深一起退役。

### GPU cost per inference / 单次推理 GPU 耗时

RTX 5090 D, ONNX Runtime DirectML 1.24.4, DirectML 1.15.4. Same 4K source image; 8 warm-ups and 16 measured executions for completed arms, D3D12 queue timestamps, 2026-12-08. Memory is sampled process-local GPU memory including the runtime and tensors. These figures measure inference, not changes in total game frame time.

| Actual model input / 实际模型输入 | GPU P50 (ms) | GPU P95 (ms) | Peak / 进程显存峰值 (GiB) |
| --- | ---: | ---: | ---: |
| 518 × 294 | 2.567 | 2.973 | 0.49 |
| 1274 × 714 | 25.898 | 26.533 | 1.41 |
| 1918 × 1078 | 113.832 | 116.806 | 4.46 |
| 3836 × 2156 | — | — | — |

At 4K the session initialized, but the first warm-up did not finish within 45 seconds. No measured inference time, peak VRAM or explicit out-of-memory result was obtained. 各档使用同一张 4K 源图，成功档均预热 8 次、测量 16 次；表中尺寸是推理输入而非游戏输出。4K 档仅完成建会话，45 秒内未完成首次预热。

### Results in gameplay / 实机结果

- In one *Stray* Dead City capture (2026-12-02, independent XeFG, NR off), GPU markers around DA2 measured 3.150 ms P50 and 3.159 ms P95 across 212 matched frames. This is the model's GPU interval, not a corresponding drop in FPS.
- A separate *Stray* 4K intermittent-depth run (2026-12-08) completed 21/21 model anchors. None of the 308 candidate decisions satisfied whole-viewport coverage, so the consumer selected the plane in all 308 cases. This applies to the recorded scene and settings, not to every game.
- 《迷失》死城独立 XeFG、关闭 NR 的 212 个对应帧上，DA2 队列标记的中位/P95 为 3.150/3.159 ms。另一组 4K 间歇估深实测虽然完成了全部 21 个锚点，但该场景的 308 次候选均未满足全视口覆盖，最终选择平面。