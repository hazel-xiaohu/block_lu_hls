# 4×4 PEG 上的 GESSM 候选实现

入口为 ssssm_memory_tile.sv。支持固定结构 CSC 到 CSC 的本地 GESSM，对角 L 块和目标块行数相同，块内行列范围为 1–64。跨块依赖由上层 DAG 满足。SSSSM 沿用冻结版本的描述符与执行协议。GETRF/TSTRF 返回状态 2。

plan_gessm.schedule 根据 A 的已存行、L 的下三角结构逐列传播潜在可达行，按源重叠和预计工作量分配目标列。主机只产生结构信息。每个源命令返回一个带对角的 L 列片段，分发给组内订阅的列。GESSM 的四字 Micro-op 含源命令序号、物理目标列、主元元数据和严格下三角行掩码。主元元数据占用原标量字，低六位是 k，bit 6 表示 L[k,k] 已存储；无任何源行时用序号 0xffff，只执行系数检查。表和结构需对应同一任务版本，和冻结 PEG 一样在 dispatch 前就绪。

每个 owner PE 的 gessm_step 在前序本地写回排空后通过 lane 读口读取 W[k,j]。绝对值小于 FP32 1e-30 的系数跳过；其余系数遇到缺失或极小对角时中止并返回状态 4。单位对角直接广播，其余送 PEG 共享除法器，商写回 W[k,j] 后进入乘减。动态跳过会归还相应的已就绪源槽订阅。除法器同时服务一个请求，按 PE 编号仲裁。目标中间值可以在原 CSC 结构之外，Store 根据逻辑列 j 的 a_target_mask 屏蔽后才送 DMA。集成方需在该端口供应当前 A 的已存行掩码。GESSM 始终执行普通 Load 与 Commit，共用 SSSSM 的 GID 匹配 ACK 规则。

运行 ./run.sh 使用 Vivado/XSim 2022.2，先核验依赖基线校验和，再解包原始 FP32 向量，生成 GESSM 符号计划及目标 CSC 映像，运行异址和允许无更新 SSSSM 原地完成两套回归。脚本输出工作目录及 results/gessm.csv 和 results/ssssm_regression.csv。GESSM 参考采用 architecture_v1.0 冻结的 ga 输出，逐个核对 512 个 stripe 和每个 CSC 写拍。101、104 是 13×5、64×5 测试；107 是 M9 GID 3 的一个 64×64 子问题。109 测共享列动态跳过和仅有对角时的缩放，110 测缺失对角时禁止写回和成功 ACK，111 测四列同拍更新和中间非结构行。每种模式均逐子块核对冻结 GID 15 的 46 项 SSSSM 周期和事务计数。
