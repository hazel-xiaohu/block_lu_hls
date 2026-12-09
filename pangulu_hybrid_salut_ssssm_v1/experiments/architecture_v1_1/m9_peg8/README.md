# M9 的八 PEG 执行与 XSim 回归

一个 M9 父任务由原始 GID 标识。阵列有八个原版 4×4 PEG，每个 PEG 的四个 PE、十六条 FP32 lane、列工作区和固定结构 TSTRF DMA 均来自已验证的单 PEG 工程。一个 PEG 接收同一父任务的一串至多 64×64 的指令，完成后才接受下一个 GID。

## 阵列与共享接口

- `graph.py` 从实际 pb_flat.bin 导出三前驱 ROM，校验直接入度及所有矩阵读写冲突的传递依赖。M9 的 285 个 GID、590 条边形成的偏序宽度为 14，即最多有 14 个父任务两两无先后依赖。执行期间有多少个 PEG 同时工作还取决于各任务的耗时和共享池竞争。矩阵尺寸取父任务的 rows/cols/inner_dim，末块有效维度为 397。
- `dag_dispatch.sv` 每拍至多向一个空闲 PEG 分配一个就绪 GID，选最小就绪 GID，并轮转选择空闲 PEG。每个父 GID 分配一次。每个 PEG 只持有一个 GID，父任务结束事件按 owner 和 GID 匹配。零子操作 GID 也有一次分配和退休。
- `cluster.sv` 实例化八个 ssssm_memory_tile。每个 owner 输入连续的子操作和一个父任务结束标志。完成一次子操作须收到匹配 GID 的成功结果，GETRF 的结果规则包含 L、U 双提交。阵列在 PEG 空闲且 GID 匹配时才接收结束标志。错误结果锁存全局错误并停止后续分派。
- `shared_pool.sv` 对 AXI 读、写和源列分别轮转仲裁。读、写可重叠，每个方向同一时刻有一个 outstanding burst；读所有者保持到 RLAST 握手，写所有者保持到 B 握手。源列所有者保持到最后一拍响应。共享 AXI 使用 32 字节 INCR 拍。测试台为每个所有者分配独立的临时 AXI 地址区，在整个任务序列间维护同一份 M9 矩阵池。
- `peg_link.sv` 描述子操作、驻留描述符、当前符号结构和 U 系数的接口。父任务展开、CSC 打包和任务间矩阵池采用主机 C++ 实现，在 XSim 中经 DPI 接入。部署时需将这些服务接到主机/存储系统上。当前交付范围为 RTL 阵列与系统仿真。

## 跨 64×64 边界的数值顺序

`model.hpp` 的 execute 对每个父 GID 生成有序子操作。GETRF 包含对角分解、上下方面板求解和后继更新；GESSM 先扩展符号可达行以保存中间值，再前代及向下更新；TSTRF 依次右解、向右更新并保留 A 的结构；SSSSM 按内维子块递增更新。目标位置每次依次执行舍入到 FP32 的乘法和减法。GETRF/GESSM 派生更新沿用原有的小系数检查；TSTRF/SSSSM 输入显式存储的零系数遵循其任务语义。结构上无交集的更新可跳过。临时结果来自正在执行的父任务或已提交的前驱。pb_gold.bin 仅在最终校验时打开。

`service.cpp` 在 RTL 运行时向 AXI 提供真实 CSC 输入，从 PEG 的 AXI 写拍重建 L/U 或 A。子任务成功返回后才写入共享数值模型并继续展开。GESSM/SSSSM 的四列分组使用源行重叠及行 bank 负载。快速数值路径用独立的四列、四行 bank 更新循环执行相同的子块运算。原始输入中每个 lane 的行号、FP32 位模式及填充均参与最终的 64 位逐字比较。

## 重放和计量

使用 Vivado/XSim、Vitis HLS 2022.2 及支持 C++20 的 g++，在本目录执行：

```bash
./run.sh 3
```

脚本默认用同工程板级发布的 M9 输入和参考。可用 M9_SD 指定包含 pb_flat.bin 和 pb_gold.bin 的目录。首次运行会综合两个 DMA 仿真 IP。若已有相同源版本的 HLS 工程，可设置 FACTOR_HLS 和 TSTRF_HLS 分别指向包含 factor_store 和 tstrf_dma 的父目录。

| 参数 | 八个 RTL PEG 的覆盖范围 |
| --- | --- |
| 0 | 全量父任务经 RTL 调度，子操作走快速数值路径。 |
| 1 | 在快速数值路径上增加每个 PEG 和四类子操作的实际 RTL 抽查。 |
| 3（默认） | 在模式 1 上，再让 GID 15、26、159、284 四个完整父任务的每个子操作经过实际 PEG、AXI 和共享源接口。 |
| 2 | 全部 GID 的每个子操作都经过实际 PEG 和共享接口，耗时最长。 |
| 4 | 将 GID 70、71 定向到 PEG 0，两个父任务的首个子块走实际 RTL。 |
| pair | 用同一个模式 4 的 XSim snapshot 做预取关闭、开启的配对对照。 |

快速数值路径为每个子操作占用一个驱动节拍，未建模该子操作的 AXI 和算术延迟。因此模式 0、1、3 的全程 tick、峰值在途数及流量只描述相应测试。系统级 RTL 周期需要模式 2；主机展开、描述符准备、PS/DDR 实际延迟及布线频率另行测量。

`pool_tb.sv` 独立检验八个同时请求者在背压下的读、写及源列归属。完整回归输出 parents.csv、per_parent.csv、per_peg.csv 和 XSim 日志。父任务审计直接从输入 DAG 检查 285 次唯一分配与退休、590 条依赖及 owner 连续性。

独立的 `replay.cpp` 读取 XSim 的父 GID 分配表，用八个工作线程按真实依赖重放全部子块，逐次经过与 RTL 服务相同的 CSC 打包、解包及命令编译。GESSM/SSSSM 从四路指令列表解码源列序号、行掩码及广播标量，并核对源槽订阅者和请求行集合；GETRF/TSTRF 执行其面板数值模型。此回归给出全量指令和最终存储字的数值检查。`ownership_tb.sv` 另测八个 owner 的乱序退休、错误 GID 和父任务失败时禁止释放依赖。

## 下一父任务的输入预取

在八 PEG 集群顶层，把 `eligible` 接为 `8'hff` 可以从八个 PEG 中任选执行者，把 `prefetch_enable` 置 1 开启预取。有空闲且可接任务的 PEG 时直接分派。当候选 PEG 都忙而下一 GID 的所有前驱均已提交时，调度器锁存一个 `reserved_gid/reserved_pe`。该 PEG 继续执行原 GID，其他空闲 PEG 仍可接收后续就绪任务。旧 GID 退休且输入准备好后，调度器才提升预留任务为当前任务。

生产者根据 `reservation` 提供 `descriptor_valid`、32 字节对齐的 `descriptor_addr` 和以 256-bit 拍为单位的 `descriptor_beats`，在提升之前保持描述符稳定。预取对象为下一 GID 首个子块的 CSC 目标输入，包含列指针、行号与 FP32 值。首个子块发给 PEG 的 `src` 必须等于该描述符的地址，内存分配器须在这次输入消费期间保证数据稳定。零拍描述符无需访问内存。后续子块以及 L/U 源列由原接口按需供应。

`parent_input_stage.sv` 提供一份全局缓冲。最大输入为 9 拍列指针加 1,024 拍行号和值，共 33,056 字节。目标 PEG 进入 Compute、Store 或等待 ACK 后即可开始读取，目标 PEG 已空闲时也可开始。预取和当前任务的读请求使用同一 AXI 读口，按 burst 轮转，预取每个 burst 最长 16 拍并在 4 KiB 处切分。后续由匹配的 PEG/GID/地址范围访问缓存，支持 R 通道背压。首子块 DMA 对每个输入拍读取一次，全部返回后即可复用缓存。AXI 写及源列通道继续使用原仲裁规则。预取读错误锁存到集群 error。

执行 `./run.sh pair` 可用同一个 XSim snapshot 比较预取关闭及开启。该定向用例将 M9 的 GID 70 和 71 都绑定至 PEG 0，各自首个 SSSSM 子块经过实际 RTL，其他子块参与完整数值计算。两次使用相同的依赖、输入、AXI 延迟和黄金输出。结果包括 `comparison.csv` 和两侧的 `prefetch_trace.csv`。`same_peg_compute` 统计下一 GID 实际接收 AXI R 拍时同一 PEG 处于 RUN 的拍数，`same_peg_issue` 进一步要求当拍至少一个有效计算 lane 发射。`M9_PREFETCH` 行的 `parents` 计数只包括经过预留再提升的 GID，总分派数见 `M9_OWNERSHIP`。默认 M9 动态调度使用全部八个 PEG。可用 `M9_PREFETCH=0` 运行关闭预取的普通回归，并可将 `M9_WORK_ROOT` 指向持久目录保存仿真工作区。
