# Architecture Baseline v1.1 Integration Plan

**Sparse Memory Integration and Multi-PE Evaluation**。首个交付范围为单 PE 的 SSSSM 目标块。顺序为目标块稀疏 I/O、M9 单 PE 端到端、M9 双 PE、更多 PE 扩展。后续各阶段以[单 PE 冻结规格](ARCHITECTURE_BASELINE_V1_0_SPECIFICATION.md)作为计算与接口对照。

## 单 PE 目标块 I/O

一次 dispatch 同时传递冻结的块描述符、V0/V1/V2 选择和两个 32 B 对齐的 DDR 起始地址。每个在途任务独占一套适配器、目标工作区和可容纳最坏情况的目的缓冲。SSSSM 的 Controller、FIFO、Active、算术和 accumulator 均取自 v1.0 清单。外层控制器锁存 GID 与地址，在 Load 后等待 PE 输出就绪，启动 Commit，等适配器完成且 AXI 响应成功后发送匹配 GID 的 ACK。PE 的 done 再转为可背压的任务结果。格式错误、本端不支持的描述符、AXI 错误分别返回状态 1、2、3。失败输出在调用方发布新指针前保持私有，先行收到的 fill-in 记录也须随失败事务丢弃。[集成顶层](../experiments/architecture_v1_1/ssssm_memory_tile.sv) · [任务时序控制](../experiments/architecture_v1_1/ssssm_memory_control.sv)

| 版本 | DDR 装入 | DDR 提交 | PE 本地交换 |
|---|---|---|---|
| V0 | 稠密，512 拍 | 稠密，512 拍 | 每方向 512 个 stripe |
| V1 | CSC | 稠密，512 拍 | 同 V0 |
| V2 | CSC | CSC | 同 V0 |

复用已有 256 位 AXI 目标块 DMA。CSC 采用 65 个 32 位列指针，补齐到 9 拍，之后每拍放四个 64 位行号/FP32 记录。每个 CSC 缓冲最坏需要 1,033 拍。Load 验证列指针、行号边界和列内严格递增，重建缺省为 +0 的 stripe。Commit 保存所有原始结构位置，包括结果为正负零的位置；只对原来缺失且最终幅值位非零的位置建立新记录。每列按行升序输出，重建全部列指针，新增日志按列、行排序。原先缺失、经多次更新又消去的位置不占记录。带结构约束的 SSSSM 继续使用符号掩码，允许动态填充的任务在调度时启用 allow_fill。[DMA 核](../experiments/block_task_v1/csc_io/tile_io.cpp)

### 仿真与验收口径

- 同一 XSim 快照运行三种模式，重用 51 个冻结 SSSSM 用例的输入与独立 FP32 gold。每块逐字检查 512 × 8 个输出，同时核对 DDR 全部有效拍（含表头、行号、FP32 及补齐）、新增记录和提交应答。单独重跑原始 SSSSM golden 和九个因子用例。因子测试使用冻结接口。[原始 SSSSM 重跑记录](../artifacts/architecture_v1_1/golden.xsim.log.gz) · [因子任务重跑记录](../artifacts/architecture_v1_1/factors.xsim.log.gz)
- 定向闭环先写入三个夹在已有行之间或两侧的 fill-in，再让后继任务从该 DDR 目的地址读取。后继任务启用原结构约束，更新前一事务插入的位置，保留变成零的结构项，略过掩码外的行。测试台从前一提交的实际内存映像构造符号查询结果。
- SSSSM 源 L/U 及符号索引查询端本轮由仿真存储模型提供。目标块数据走 HLS 导出的 AXI 主口。AXI 从端每方向支持一个在途 burst，AR 后等待三拍，AW 后等待两拍。三种模式使用同一模型。总线活动按成功握手计数。有效 FP32 读数量剔除列指针、行号、补齐，单独保留真实 R/W beat 数。Load 和 Commit 均从 DMA start 计至 done（含两端），任务从 dispatch 握手计至匹配 ACK 握手。
- 复现命令为 `experiments/architecture_v1_1/run.sh`，默认写入新的临时目录。结果中 `tile_id=150000+32×tile_row+tile_col` 对应 M9 GID 15 的局部目标坐标。每个变体的汇总是同一组 46 个单 PE 子块各自从 dispatch 至 ACK 的周期之和。[逐块结果](../artifacts/architecture_v1_1/per_tile.csv) · [三组对照](../artifacts/architecture_v1_1/comparison.csv)

### GID 15 的 46 个目标子块

| 模式 | 有效 FP32 读 | AR / AW | R / W 拍 | Load 周期 | Commit 周期 | dispatch 至 ACK 周期之和 |
|---|---:|---:|---:|---:|---:|---:|
| V0 | 188,416 | 1,472 / 1,472 | 23,552 / 23,552 | 29,992 | 32,246 | 139,004 |
| V1 | 5,167 | 155 / 1,472 | 1,724 / 23,552 | 60,447 | 32,246 | 144,088 |
| V2 | 5,167 | 155 / 155 | 1,724 / 1,724 | 60,447 | 56,206 | 168,048 |

V2 的目标块总线读写拍数均下降 92.68%，任务周期合计增加 20.89%。V0 切到 V1，Load 多用 30,455 拍，但 dispatch 至 ACK 合计只增加 5,084 拍，规划器从任务接收时就能开始工作。V1 切到 V2，Commit 增加的 23,960 拍全部进入任务周期。现有 Commit 先接收 512 个 stripe，再按列生成有序记录、重建指针并写回；单 PE 无法用下一任务掩盖这段等待。下一次周期实验优先在外围流水化列指针打包与写出，并比较能否在接收 stripe 时提前形成各列结构。以 V1 对照 Commit 周期和 dispatch 至 ACK 周期，同时复查 fill-in 和真实 AXI 流量。高占用率块单独评估稠密存储，三个原始任务中有两个结构完全稠密。

## M9 单 PE 端到端

从现有拆块目录生成任务，只加载有结构的块。161 个矩阵合计 164,864 个逻辑坐标，已存结构的子块有 13,743 个。CPU 按原依赖回放 285 个任务并核对 2,944,080 字，可作为全图参考。优先把 SSSSM 的 L/U 与符号元数据搬运接入共享池，再接三类因子任务。GETRF 需原子发布 L/U 两种输出。为每个块维护逻辑句柄、当前版本、有效列指针、数据长度和已分配容量；新增块延迟发布到成功提交时。先复查 GID 15，再在 XSim 核对四类任务的完成顺序约束、结果字和完整 M9 墙钟周期。[结构统计](../artifacts/block_task_v1/csc_io/m9_split.log) · [CPU 全图回放](../artifacts/block_task_v1/csc_io/m9_replay.log)

## M9 双 PE 与扩展

第一轮只派发 SSSSM。全局 Block Task Queue 选择依赖已完成、目标可写的任务；每个 PE 保持独立控制器、适配器和 accumulator。读操作锁定已发布的源块版本，写任务独占目标块；有别名的不同句柄也需落到同一所有权键。共享 AXI 仲裁层按请求标记 PE 与事务代际，写回独立输出空间。只有所有必需写响应都成功才发布新版本、释放所有权并解锁后继。v1.0 的 32 位 ACK 由外围按 PE/GID/代际核对后生成。Reset 后先排空或隔离旧事务，再复用地址和标识。

双 PE 验收覆盖独立任务并行、同目标争用、生产者/消费者、乱序返回、跨 GID 回绕的迟到与重复 ACK、写响应报错及在途 Reset。先在同一 AXI 模型中对齐串行与并行的最终 DDR 映像和提交记录，再限制总带宽、改变延迟与 outstanding 上限测加速。真实 DDR DMA 性能需后续独立测量。扩大 PE 数量前保留单 PE 和双 PE 在相同配置下的周期、吞吐、每 PE 闲置及仲裁等待。

## 系统计数器

| 计数 | 采样边界 |
|---|---|
| task_cycles | 单任务 dispatch 握手至对应 ACK；系统 wall 从首个 dispatch 至最后一次完成，只计一次时钟。 |
| load_cycles / store_cycles | 各 DMA 活动周期；另计 AXI AR/AW 次数、R/W 数据拍、响应等待。 |
| compute_cycles | 记录执行阶段跨度；另设 update_issue_cycles，只在有效包握手且有有效 lane 时加一。 |
| input_stall_cycles | PE 可接包且正在等待读取的源包、该拍源包未就绪。 |
| bank_stall_cycles | 有待发更新且因目标 bank 端口仲裁被阻塞的周期；CSC8 打包产生的空 lane 单独计。 |
| microop_count / packet_count / valid_lane_count | 分别按指令握手、包握手和握手包的 mask popcount 累计。 |
| commit_wait_cycles | 末尾 Store stripe 握手后至匹配 ACK，单独计写响应及仲裁滞留。 |

系统版使用每 PE 独立的宽计数器，任务边界一致地快照。记录 Load/Compute/Store 同拍活动位图及各互斥组合，保留预取与计算重叠拍；用独立 wall 作吞吐分母。以同频同模型下的墙钟周期、数值正确性和系统级 DDR 流量共同决定下一次优化。
