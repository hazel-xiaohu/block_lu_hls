# 按 CSC 结构搬运与按依赖驻留

使用同一个 PEG 工程入口，提供包含 `pb_flat.bin`、`pb_gold.bin` 的目录和一个仿真输出目录。以下命令从工程根目录运行。

```bash
bash experiments/architecture_v1_1/m9_peg8/run.sh "$input_dir" "$output_dir"
```

默认采用八个 PEG，全子操作走 RTL；可用 `AUTO_PEGS=2` 选择双 PEG。`AUTO_MODE=1` 使完整父 DAG 进入调度器，同时按结构抽取少量 SSSSM 组走 RTL，其余子操作用数值模型执行。`AUTO_MODE=0` 全部用数值模型执行。原数字模式入口仍可复现旧对照。普通用户无需选择 CSC 模式、指定目标坐标或提供子操作编号。仿真沿用已验证的 XCZU15EG、2022.2 搬运 IP、浮点 IP 以及当前 flat image 格式。该调度器的 ROM 支持 1 至 511 个父任务，每个最多三个直接前驱。

## 决策边界

- 普通 CSC 搬运进入 `tile_io` 的结构检测路径。Load 校验满结构的列指针与全部行号，每列恰好覆盖 0 至 63 时，按四个 CSC 项一拍解包。Commit 根据装入后保留的结构掩码选择打包器。合法稀疏块走带 fill-in 的原路径。专用的 TSTRF 搬运与 GETRF 双因子输出仍使用各自适配器。
- 父 DAG 在 PL 调度。当前平台的 C++ 子任务展开器按实际读写块构造可连续执行的更新组，在向某个消费者或写者发出命令前刷新有依赖的待处理更新。它也检查工作块和因子块之间的拷贝，且在 scratch 生命周期结束前发完所有更新。同一目标的算术顺序保持不变。
- 每个 PEG 的 `resident_dispatch.sv` 在接收当前描述符时检查后继有效位、GID、任务类型及目标块编号（父任务内的块行编号乘列块数，再加块列编号）。两个 SSSSM 描述符可直接交接时，分别抑制前一条的 Store 和后一条的 Load。整组共用列映射。错 GID 或错目标不能续接。最后一次 Store 获得匹配 ACK 后才能完成，父任务完成前禁止释放有驻留数据的工作区。
- 目标驻留支持任意实际链长。源列合并预取受现有源键和命令容量约束，最多四步、2,048 条源命令。超出后各步分别加载源数据，目标仍然驻留。
- `integration.patch` 基于已验证的 PEG/适配器和原通用 DAG 驱动生成此次集成；源模板与搬运 IP 的依赖路径见 `prepare.py` 和 `run.sh`。子任务规划在宿主侧进行，其耗时不计入 XSim 周期。

## 回归

`fixture.py` 生成一组独立的输入和黄金输出，包含六个父任务、同一目标的相依父任务、同时运行的独立父任务、稀疏链、满结构单次更新和六步满结构链。

```bash
src=experiments/architecture_v1_1/auto_residency
out=artifacts/architecture_v1_1/auto_residency
python3 "$src/fixture.py" "$out/vectors"
AUTO_PEGS=2 bash experiments/architecture_v1_1/m9_peg8/run.sh "$out/vectors" "$out/verified_directed"
AUTO_PEGS=2 AUTO_MODE=1 bash experiments/architecture_v1_1/m9_peg8/run.sh "$m9_input" "$out/verified_m9"
```

`console.log` 中的 `AUTO_TILE` 记录实际进入的 HLS Load/Commit 分支及 ACK；测试同时检查目标 AXI 覆盖范围。`parents.csv` 记录每个父任务的派发和退休时刻。`check_schedule.cpp` 可独立重放整个输入，`test_dependencies.cpp` 和 `dispatch_tb.sv` 分别检查读写依赖和 RTL 所有权。

## 单个父任务的连续 RTL 计时

设置 `AUTO_PROFILE_GID` 后，指定父任务的所有子操作连续走 RTL，其余父任务执行数值模型。为与旧分块基线对照，以下命令关闭跨父任务输入预取，保留任务内源预取及目标驻留。

```bash
AUTO_PEGS=2 AUTO_PROFILE_GID=284 M9_PREFETCH=0 bash experiments/architecture_v1_1/m9_peg8/run.sh "$m9_input" "$out/profile_gid284"
```

`parent_timing.csv` 给出父任务 dispatch、最后一次成功提交 ACK 和 retire 的时钟。`per_tile.csv` 与 `per_opcode.csv` 分别保存逐子操作与分类计数，`ssssm_groups.csv` 按驻留组汇总。Load 从子操作接收到首次 RUN，Store 从首次进入 STORE 到提交 ACK。RUN 内按有效 lane 发射、无发射且有等源、面板除法、缩放、列组准备、排空或在途更新、其余控制逐拍归类。子操作总占用包括完成握手。只有参考数据、DAG、全部子操作的 RTL 覆盖、总线传输拍数和阶段之和均通过检查，才输出 `PROFILE_PASS`。

### GETRF 双因子流式提交

工作版默认启用 `AUTO_FACTOR_COMMIT=1`。每个 GETRF 依次输出 L 和 U。写入器按列内行序压紧每个 stripe 的有效项，保留显式零，允许残余项跨列拼拍。每拍写四项，最多 16 拍一笔突发。每个因子的 9 拍列指针在记录区写响应收齐后写出。外层控制器在两个因子均完成后才提交 ACK。

复现 GID 284 对照时，两组均设 `AUTO_PEGS=2 AUTO_PROFILE_GID=284 M9_PREFETCH=0 AUTO_SPARSE_LOAD=1`，只将 `AUTO_FACTOR_COMMIT` 分别设为 0 和 1，各用一个输出目录。运行结束后，用下列命令核对周期、传输与因子映像。

```bash
python3 experiments/architecture_v1_1/auto_residency/factor_commit/compare.py "$old_dir" "$new_dir"
```

GETRF 和 TSTRF 的工作版默认开启 `AUTO_SKIP_EMPTY_SCALE=1`。控制器在当前主元的倒数就绪时锁存由 `solved_rows` 生成的 16 位掩码，每位覆盖 4 行；每次发送后清除最低有效位。设为 0 可复现逐组扫描的周期。在 `AUTO_PROFILE_GID` 仿真中，`SCALE_CHECK` 对每个面板子操作记录非空发射组数、有效缩放行数和等缩放写回的 PUBLISH 周期。 单父任务 XSim 对照后，运行 `python3 experiments/architecture_v1_1/auto_residency/compare_scale.py "$old_dir" "$new_dir"` 可生成 `scale_comparison.csv` 和 `scale_per_panel.csv`。

同一主元内的列组重叠默认开启（`AUTO_OVERLAP_GROUPS=1`）。当前组最后一次发射之后，控制器下一拍读取下一物理列组；行更新的写回沿用发射时锁存的地址。最后一组完成或被结构、数值条件跳过时，等在途写回排空后才递增主元或完成任务。`AUTO_OVERLAP_GROUPS=0` 可复现逐组排空。使用相同的单父任务配置分别运行两版后，执行 `python3 experiments/architecture_v1_1/auto_residency/compare_groups.py "$old_dir" "$new_dir"` 可得到逐面板及分类对照，分别统计组间和主元边界的 DRAIN、下一组准备与在途更新或实际写回的重叠。


## PEG 的 BRAM 工作区与共享 CSC Commit

板级构建和 DAG 仿真共用 `peg_factors/peg_lane.sv` 中的 BRAM 目标块累加器。4×4 PEG 的每个 lane 使用两片 RAMB18 组成工作区，每片支持同拍一读一写。同址读写时读出写入前的数据。

板级构建和当前 DAG 仿真默认把 `tile_io` 和 `tstrf_io` 的通用 `commit_stream` 提到 `ssssm_memory_tile.shared_commit`。任务派发时锁存的 `fixed_dma` 选择调用者，私有结构表、AXI 写响应、HLS 完成握手和 fill-in 通知随调用者路由。紧凑 TSTRF 写回、GETRF 的两份因子写回以及满结构快速写回使用原入口。`AUTO_SHARED_COMMIT=0` 可在同一个 DAG 仿真入口重跑双实例对照。

从工程根目录运行以下命令。单 PEG 面积对照使用 XCZU15EG、6.667 ns、层级保留和 RuntimeOptimized，与归档的 `worker_verified` 一致。

```bash
bash experiments/architecture_v1_1/auto_residency/shared_commit/test_owners.sh /tmp/peg-commit-test
bash experiments/architecture_v1_1/peg_board/build_core.sh /tmp/peg-commit-ooc worker
```

定向对照在同一个 PEG 上连续交替通用和 TSTRF 调用者，逐项检查 CSC 镜像、fill-in、GID/ACK、写响应和周期；紧凑提交另行重放。资源与 XSim 对照结果保存在 `artifacts/architecture_v1_1/peg_board/shared_commit/`。
