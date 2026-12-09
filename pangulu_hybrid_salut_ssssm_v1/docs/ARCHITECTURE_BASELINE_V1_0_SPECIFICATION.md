# Architecture Baseline v1.0 Specification

**状态：Frozen，单 Compute PE。** 冻结顶层为 `block_factor_tile`，生产配置为 `STREAMED_SSSSM=0`。源码、浮点 IP 包装器、接口定义、测试向量、综合配置和原始报告均由冻结清单标识。[冻结目录](../baselines/architecture_v1.0/) · [48 项 SHA-256 清单](../baselines/architecture_v1.0/SHA256SUMS)

| 接口或状态 | 冻结约定 |
|---|---|
| Block Task | `Block_Task_Descriptor` 为 247 位。opcode 2 位，GID、A/L/U 句柄和三个 tile 坐标各 32 位，rows、cols、inner_dim 各 7 位。`task_valid && task_ready` 接收一次。 |
| Micro-op | `Sparse_Update_MicroOp` 为 52 位。源列与目标列各 6 位，FP32 标量 32 位，包数 7 位，末条标志 1 位。包提供八个行号、FP32 数值和有效掩码。 |
| 四类控制 | GETRF 按驻留主元展开更新并投影 L/U。GESSM 使用已解分量和 L 对角。TSTRF 按 U 的前驱更新并缩放。SSSSM 按目标列、内维子块、升序 k 展开。四者共用更新执行端。 |
| 队列和 Active | 4 × 148 位，含 52 位指令、32 位切片号、64 位行掩码。满时允许同拍出队、入队。执行端在 OP 握手时锁存描述符。每接受一个包才递减 7 位 `packets_left`。零包直接进入排空。受阻期间保持上下文。 |
| 工作区 | 八个 bank，各 512 × 32 位，共 16 KiB。bank = row mod 8，地址 = floor(row/8) × 64 + col。每个包在每个 bank 最多更新一行。更新先做 FP32 乘法，再做 FP32 减法。 |
| Store 与 ACK | 写回排空后发送 512 个 256 位 stripe，背压时保持数据。最后一个 stripe 握手后等待同 GID 的 ACK，匹配握手释放工作区，产生一次 done。GETRF 必须等 L/U 两种必需结果都持久化。 |
| Reset 与重用 | 同步高有效，取消当前任务，清除 FIFO、Active、余包、未退休写与提交状态。清单含显式清零 Active 及余包的修复。单 PE ACK 只带 32 位 GID，系统重用 GID 前须排空旧响应。 |

逐字段位序、控制器源码和复位修补记录见[原始接口说明](../baselines/architecture_v1.0/README.md)及[类型定义](../baselines/architecture_v1.0/rtl/block_task_pkg.sv)。

| 冻结证据 | XSim / Vivado 2022.2 结果 |
|---|---|
| 数值回归 | 原始三个 SSSSM 共 12,288 个 FP32 字零差异。M9 GID 15 的 46 个实际目标子块通过。六个定向与三个 M9 边界因子用例通过。 |
| 背压及生命周期 | 12 个种子，最长连续满队列 765 拍。五处 Reset 后均运行恢复任务。错误及重复 ACK 被检查。257 个连续任务累计 257 次 ACK，跨一次 32 位 GID 回绕。 |
| 长任务 | PL 规划器、FIFO、取包器在带背压接收器上完成 131,072 条更新、145,408 个包的逐项检查。 |
| XCZU15EG OOC | `xczu15eg-ffvb1156-2-i`，前端顶层 `block_task_controller`，2,677 LUT、2,682 FF；其中 FIFO 为 112 LUT、7 FF、0 BRAM。除法 IP 为黑盒。此资源口径为控制前端，整 PE 与布局布线需分别测量。 |

验证表述为 *Extensive simulation-based verification under directed and randomized backpressure and reset scenarios.* 回归证据来自定向与随机仿真。[验证汇总](../baselines/architecture_v1.0/reports/summary.txt) · [综合报告](../baselines/architecture_v1.0/reports/task_controller_util.rpt)

冻结归档的 SHA-256 为 `c6d3c079cfb01afa0db22cb64070b6efeea03457367c6c4625152c3ae1d6d421`。复现入口 `baselines/architecture_v1.0/run.sh all /tmp` 会校验清单并在外部目录运行。[冻结归档](../artifacts/block_task_v1/architecture_v1.0.tar.gz)
