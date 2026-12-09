# 非满结构 SSSSM 的 CSC Load 对照

本实验使用既有 GID 284 计数器和连续 XSim 入口。只有真实 SSSSM 且普通 CSC 适配器已经根据列指针选择非满结构分支时，新 Load 才接管。保持原 AXI 读 burst、驻留组、列映射、源预取、乘减和 Commit。实验接入点固定在工程归档的 Vitis HLS 2022.2 已验证 RTL，脚本对替换位置作唯一性检查。

每个非空列从已装入的 payload RAM 读取连续 256 位拍，每拍最多拆出四个有效项。首末拍按列指针屏蔽，行号必须符合严格递增和边界约束。列内缓冲保留原始 FP32 位、行掩码及非空 stripe 掩码，组装完成后只传非空八行 stripe。Commit 原有的结构掩码存储继续由原控制器写入，包括显式正零、负零。

每个新目标仍有 512 次 PEG 本地零写，与 payload 的 AXI 填充重叠。非空 stripe 在本地清零结束后才能覆盖相应地址。空 stripe 由此得到确定零值，续算步骤保留工作区。该版本减少跨适配器的 stripe 数据传输，并没有消除所有本地写入。

## 复现

从工程根目录执行。输出目录应与基线分开。

```bash
src=experiments/architecture_v1_1/auto_residency
arch=artifacts/architecture_v1_1/auto_residency
sd=artifacts/compact_lu/gessm_stage3/products8/direct_base/banks8/shared4/profile3/board150/delivery/sd_M9
AUTO_PEGS=2 M9_PREFETCH=0 AUTO_SPARSE_LOAD=1 AUTO_PROFILE_GID=284 \
  bash "$src/run.sh" "$sd" "$arch/sparse_load_gid284"
python3 "$src/sparse_load/compare.py" "$arch/profile_gid284" "$arch/sparse_load_gid284"
```

`comparison.csv` 对比 25 组 Load、父任务 dispatch 到最终 ACK 及各阶段和握手计数。`group_comparison.csv` 给出逐组对照。`audit.svh` 检查本地清零、非空 stripe 完整性及每个 FP32 字。独立的 `column_tb.sv` 检查跨拍边界、非法行号、重复行号及背压。

## GID 284 实测结果

25 个非满结构组的 Load 合计从 102,618 拍降至 43,869 拍，节省 58,749 拍。逐组均有收益，范围为 169 至 6,898 拍。父任务 dispatch 到最终 ACK 从 796,120 拍降至 738,441 拍，实收 57,679 拍。端到端少收回的 1,070 拍全部发生在目标编号 26 和 34 的 RUN，分别增加 202 拍和 868 拍。在这两组中，缩短 Load 后，部分源列准备时间暴露在 RUN 内。

送入 PEG 的非满结构目标数据从 12,800 条 stripe 减到 5,045 条，每组另外在本地执行 512 次零写。父任务目标读写各为 22,717、22,880 AXI 数据拍，源请求 7,420 次、返回 39,646 拍，两版相同。96 个子操作均走 RTL，2,016,372 次有效 lane 更新一致，M9 黄金输出 2,944,080 字零差异。
