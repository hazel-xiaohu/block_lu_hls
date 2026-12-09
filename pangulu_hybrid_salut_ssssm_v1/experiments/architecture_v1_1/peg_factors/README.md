# 4×4 PEG 的 TSTRF 和 GETRF 候选版

入口为 `ssssm_memory_tile.sv`。一个 PEG 执行一个最多 64×64 的子块，四个 PE 分别持有物理目标列。保留 GESSM 候选版和 SSSSM 冻结版的独立运行入口。

## 调度和数值约定

`panel_step.sv` 按逻辑列 k 递增。主元列所有者使用共享 FP32 除法器计算倒数，随后将最多四项送入原 lane 的乘法器。乘积绕过减法器，同时写回工作区和本地源列槽。最后一项写回后，同组最多四个 PE 各自处理一个后继列。每个 PE 每拍从自己的四个行 bank 各取至多一行。列映射和逆映射使读取、跨 PE 广播和按逻辑列导出使用同一套行列坐标。下一组访问前排空乘减写回，同一目标位置始终按升序 k 执行独立 FP32 乘法、减法。

| 操作 | 除数 | 发布到本地源槽的行 | 更新后继列 j 的标量与行 | 输出 |
| --- | --- | --- | --- | --- |
| TSTRF | 输入 U[k,k] | A(:,k) 的结构行 | 存在 U[k,j] 时，以其数值更新源列和目标列结构的交集 | 原结构 A |
| GETRF | 已更新的 W[k,k] | L(:,k) 严格对角线以下的结构行 | 从目标 PE 读取 W[k,j]，绝对值小于 FP32 1e-30 时跳过，其余使用已发布行 | 单位下三角 L 及上三角 U |

两种任务均使用 v1.0 的主元保护约定，绝对值小于等于 `abs(pivot_eps)` 的除数改用 `pivot_eps`。GETRF 对应工程冻结的固定符号结构分解，采用预定行序。TSTRF 实现已有上三角 U 的面板右解。

## 接口和提交

- 使用现有 Block_Task_Descriptor 的 opcode、gid、rows、cols、inner_dim。CSC 模式取 variant=2。GETRF 需要方块且 inner_dim=rows。TSTRF 可以是矩形且 inner_dim=cols。列置换 column_map 是整个 0–63 的双射，支持有效列映射到任意物理位置。
- dispatch 握手时锁存列映射、维度、主元阈值和目标地址。`panel_k` 和每个 PE 的 `panel_j` 索引驻留的结构和 U 系数，组合查询结果需对应当前任务。`panel_source_mask` 对 GETRF 取 L 结构，对 TSTRF 取 A 结构。`panel_target_mask`、`panel_u_present`、`panel_u` 和 `panel_u_diag` 用于 TSTRF。提交阶段由 `j` 查询逻辑输出列的结构。测试台建模这些只读查询端口，系统接入时需要提供相应数据和读端口。
- 输入目标 CSC 使用原 AXI Load 通道。TSTRF 沿用 A 的单次 CSC Commit。GETRF 先向 dst 写 L，再向 dst_u 写 U。两处缓冲区须按 32 字节对齐、容量足够且互不重叠。输出显式保留掩码定义的结构零，列内按行号升序排列。GETRF 使用 `factor_csc_store.cpp` 生成的写适配器，两次写回复用同一物理 AXI 接口。成功 ACK 需等待最后一份输出的所有 AXI B 响应。写响应出错返回状态 3；若 U 写失败，DDR 中可能已有 L，下游须按任务成功完成事件发布结果。
- 本地已解列无需外部源列命令。TSTRF 的外部 U 系数与结构查询仍存在。周期包含目标 CSC 的 AXI Load、Compute、Commit 和完成握手，假定上述元数据已就绪。

## 重放

在 Vivado / Vitis HLS 2022.2 环境执行 `./run.sh`，可用 XILINX_SETTINGS 指向工具环境脚本。脚本校验两份基线的 SHA256，综合 GETRF 写适配器和 TSTRF 固定结构 DMA 以生成 XSim 所需的 Verilog IP，并打印工作目录。可按顺序传入已有的两个 HLS 工程父目录，分别含 factor_store/sol/syn/verilog 和 tstrf_dma/sol/syn/verilog。

仿真比较完整的 FP32 stripe 和 DDR 中的 CSC 列指针、行号、数值及尾部填充。100、102 包含零主元；103、105 分别覆盖四个和三个 PE 同拍发射；106、108 分别取自 M9 GID 0 和 GID 159 的 64×64 子块。每个成功 GETRF 检查 8,192 个 FP32 字，每个 TSTRF 检查 4,096 个。另有两组 AXI 写错误注入，随后在同一仿真连续执行 TSTRF、SSSSM 验证恢复。

结果保存在工作目录 results/panels.csv、results/gessm.csv 和 results/ssssm_regression.csv。copy 和 inplace 两种模式仅改变无更新 SSSSM 的处理。新增两类任务在两套回归中均实际执行 Load、Compute 和 Commit。

## 后继列组跳过

panel_step 在 PUBLISH 等缩放写回排空。若当前逻辑列已是最后一列，或已解源列没有可更新的行，直接结束该列的组遍历。其余列每拍可以检查一个四 PE 目标列组。GROUP_READ 根据逻辑后继范围及行掩码判定是否存在候选更新；TSTRF 还检查 U 的结构位及源、目标行交集。GETRF 有候选时才读 W[k,j]，若组内所有候选系数都满足原有微小值条件，则在 GROUP_CAPTURE 结束该组。有效组保留原有写回排空顺序。TSTRF 仍区分 U 中显式存储的零和结构缺位。

同输入基线保存在 artifacts/architecture_v1_1/peg_factors/panels.csv。上一轮的 artifacts/architecture_v1_1/peg_factors_group_skip/group_skip.csv 按测试列出发布时整体跳过的组、结构检查后跳过的组、系数检查后跳过的组和实际发射的组。与基线相比，前三类每组分别节省 4、3、2 拍。该轮基准保留了各组跳过次数与实测周期，供固定结构 DMA 版本对照。

## 固定结构 TSTRF 的 Load、Commit 和空列

顶层参数 `TSTRF_OPTIONS[2:0]` 默认为 7。bit 0 启用紧凑 Load，bit 1 启用紧凑 Commit，bit 2 在 TSTRF 的 PIVOT_READ 处跳过没有任何结构行的逻辑列。选项在 dispatch 锁存。只要启用一个 I/O 选项，目标数据就由 `tstrf_io.cpp` 生成的专用适配器处理。适配器与其他任务复用同一条 256-bit AXI 端口。集成方提供的 A 源、目标行掩码须与本任务的 CSC 一致。结构内的零值也参加计算。

- Load 校验 CSC 指针与列内严格递增的行索引，按列合并属于同一八行组的记录。273 位包从高到低包含 8 位有效掩码、9 位逻辑 stripe 地址和 256 位数据。地址为 `{row[5:3], col[5:0]}`，由 PEG 转换到实际列所有者。缺位 lane 在已传输的 stripe 内填零，整条缺位的 stripe 由 TSTRF 行掩码屏蔽。紧凑 Load 以成功 DMA 完成信号结束，支持零个数据包。
- Commit 使用 Load 解析得到的最多 512 条地址及掩码，以 CSC 顺序从 PEG 请求计算结果，将 FP32 值与原结构行号重新打包，沿用列指针并清零末拍填充。地址请求与返回数据通过独立的流握手，允许背压。零项块仍提交含 65 个指针的 CSC 头部。AXI 所有写响应成功后才允许发 GID ACK。
- 空列跳过在倒数和缩放之前执行。A 中没有结构项的列既不会获得 TSTRF 更新，也没有可广播的已解项。非空列仍按原逻辑列序发布。保持同一组先前已验证的 U 结构判定、乘减顺序和主元保护。

`./run.sh` 在打印的工作目录下生成 `results/tstrf_stages.csv`。其中 `group_skip_baseline` 在当前快照关闭三个选项重放，逐项对照上一版归档；`load_only`、`commit_only`、`both_io` 为仅开启各 I/O 选项的 XSim；`copy` 和 `inplace` 为全部三个选项开启的系统回归。仅测 Commit 时，专用适配器仍发出 512 条 Load stripe，同时在解码中保存 Commit 所需的地址清单，Load 周期也计入实测值。定向用例还包括 512 个有效 stripe 的满结构块（含显式零）、紧接其后的全空块、TSTRF 同址写回、非法重复行及读写 AXI 错误后的任务恢复。
