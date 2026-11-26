# 冻结版 Block-LU 架构：分页、4 LU + 4 SSSSM、GETRF 稀疏归并

本页对应 2026-11-26 已上板的 sparse-fold 基线；图中只画实际启用的数据通路。GitHub 保留的是源码与测量记录，不包含生成的 bit、XSA、ELF、矩阵或仿真缓存。

```mermaid
flowchart TB
    subgraph PS["处理器端 · Cortex-A53"]
        A["① SD：预打包的矩阵和任务图"] --> B["② 窗口管理：每次最多 64 个任务"]
    end
    subgraph PL["FPGA · 单个加速 IP"]
        C["③ 调度器：依赖计数、就绪队列、冲突检查"]
        D["④ LU 执行组：PE 0–3<br/>GETRF / GESSM / TSTRF"]
        E["⑤ 更新执行组：PE 4–7<br/>SSSSM"]
        F["⑥ 共享矩阵池服务：轮询、按列供数、写回确认"]
        G["⑦ 共享面板缓存：4 个逻辑 bank，URAM"]
        C -->|"发射命令"| D
        C -->|"发射命令"| E
        D -.->|"提交确认后报告完成"| C
        E -.->|"提交确认后报告完成"| C
        D <-->|"列请求与提交"| F
        E <-->|"列请求与提交"| F
        F <--> G
    end
    H[("⑧ DDR：窗口 DAG、描述符、列指针及四路 CSC4 数据")]
    B -->|"准备数据"| H
    B -->|"配置并启动窗口"| C
    H -->|"窗口任务与依赖"| C
    F <-->|"读写数据池"| H
```

PS 每次将窗口内矩阵 ID 重映射，并在前一窗口结束后启动下一窗口。窗口内由 PL 发射没有未完成前驱且没有数据冲突的任务；worker 只取当前所需的列。矩阵池提交确认和调度器完成确认是两个不同的握手：只有前者完成，worker 才可以报告任务完成并使后继就绪。四个缓存 bank 不是四个独立 DDR 服务端；八个 worker 的请求由同一个服务仲裁。

| 模块 | 对应源码入口（冻结版行号） |
|---|---|
| ① SD 输入 | [裸机入口](../experiments/m9_tstrf_empty_ab/main_diag.c#L74)、[镜像解析](../vitis_paged_w64/paged.c#L8) |
| ② 窗口管理 | [局部描述符与依赖重映射](../vitis_paged_w64/paged.c#L53)、[按窗发射](../experiments/m9_tstrf_empty_ab/main_diag.c#L88) |
| ③ 调度与回收 | [依赖初始化](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L2049)、[冲突检查](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L435)、[选择在途 PE 并读完成事件](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L2104)、[释放后继](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L2174) |
| ④ LU 执行组 | [4 个实例](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L3397)、[GETRF 符号 U 前驱](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L1535)、[仅对 A 列已有行归并](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L1579)、[TSTRF 空列快路径](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L1637)、[GESSM 仍顺序扫 k](../baselines/20261126_getrf_sparse_fold/src/pb_roll_paged_panels.inc#L156) |
| ⑤ SSSSM 执行组 | [4 个实例](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L3401)、[读 U 列并选择 L 列](../baselines/20261126_getrf_sparse_fold/src/pb_roll_paged_panels.inc#L155)、[四路流式归并更新](../baselines/20261126_getrf_sparse_fold/src/pb_csc_kernels_project.cpp#L2302) |
| ⑥ 矩阵池服务 | [八路请求仲裁](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L909)、[提交、失效和确认](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L1025) |
| ⑦ 面板缓存 | [bank 和存储绑定](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L765)、[命中判断](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L944) |
| ⑧ DDR / AXI | [DAG、描述符、元数据和四路数据的接口](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L3533)、[32-bit 行号和 FP32 数值解码](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L1352) |

从 [DATAFLOW 顶层装配](../baselines/20261126_getrf_sparse_fold/src/hybrid_parallel4x4_rolling.cpp#L3348) 和 [实际编译参数](../baselines/20261126_getrf_sparse_fold/hls.app) 可以核对哪些分支进入了 bitstream。后者保留原构建机的绝对路径以便审计，不是可移植的构建入口。

**板测基线。** M2：1 个 GETRF，316.090361 ms，190,812 个参考 word 零差异。M9：285 个任务、5 个窗口，10,410.878 ms，2,944,080 个参考 word 零差异。此处时间仅为逐窗提交等待之和。详见[逐窗口配对数据](../baselines/20261126_getrf_sparse_fold/board_windows.csv)。本版不包含实验中的 GESSM 符号行号遍历，也不包含新的逐 PE 分阶段诊断寄存器。
