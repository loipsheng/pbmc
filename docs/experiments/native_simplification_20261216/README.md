# 原生数据集简化示例实测（2026-12-16）

> 当前接口更新（2026-12-16）：已删除 `-cs`、`-simp-cache`、旧缓存及模式切换。本文的旧参数和测量仅作为历史记录；当前只有残余内容缓存，`-cache-max-cells=0` 关闭，默认20。参见[项目 README](../../../README.md)。

这组实例经过筛选，用于展示所选原生实例的简化收益。所有输入来自 `benchmarks/opb/knapsack/`，直接使用原文件，未做裁剪、拼接、复制或预先简化。

## 配置与方法

- AMD Ryzen 9 7950X，Linux x86_64，Release 构建，GLPK 4.65。
- 同一求解器、相同分支启发式 legacy、默认 VS=1、`-no-td -cs=128 -simp-cache=residual -verb=2`。
- 基线 `-ablation=1:2:3:4:5:6:7:8:9:10`：只保留固定 BRS。
- 增强 `-ablation=1:2:3:4:5:6:7:8:9`：固定 BRS + RIR-LP。
- 每项配置重复三次，串行运行，逐轮交换先后顺序。120 秒为外部截止时间；最终十二次运行均正常完成，表中不是超时时间。
- 取外部墙钟中位数。两个配置所有重复的精确计数相同。

## 结果

| 原生实例编号 | 变量 / 约束 | 固定 BRS | BRS + RIR-LP | 加速 | 精确计数 |
|---|---:|---:|---:|---:|---:|
| `556-74-10` | 74 / 10 | 46.06 s | 19.25 s | 2.39× | 15775294 |
| `590-249-4` | 249 / 4 | 1.23 s | 0.29 s | 4.18× | 156340626 |

### k-dim-knapsack-bench-556-74-10.opb

| 轮次 | 固定 BRS | BRS + RIR-LP |
|---:|---:|---:|
| 1 | [46.244322 s](k-dim-knapsack-bench-556-74-10-1-BRS.log) | [19.249629 s](k-dim-knapsack-bench-556-74-10-1-BRS_RIR-LP.log) |
| 2 | [46.060103 s](k-dim-knapsack-bench-556-74-10-2-BRS.log) | [19.450393 s](k-dim-knapsack-bench-556-74-10-2-BRS_RIR-LP.log) |
| 3 | [45.960451 s](k-dim-knapsack-bench-556-74-10-3-BRS.log) | [19.171936 s](k-dim-knapsack-bench-556-74-10-3-BRS_RIR-LP.log) |

决策数：1,461,062 → 74,946。RIR-LP 在整个搜索过程中累计删除 44,193 次残余行；这是跨分支累计值，不能解释为根输入减少了同样条数。

### k-dim-knapsack-bench-590-249-4.opb

| 轮次 | 固定 BRS | BRS + RIR-LP |
|---:|---:|---:|
| 1 | [1.236241 s](k-dim-knapsack-bench-590-249-4-1-BRS.log) | [0.293532 s](k-dim-knapsack-bench-590-249-4-1-BRS_RIR-LP.log) |
| 2 | [1.222283 s](k-dim-knapsack-bench-590-249-4-2-BRS.log) | [0.292994 s](k-dim-knapsack-bench-590-249-4-2-BRS_RIR-LP.log) |
| 3 | [1.227399 s](k-dim-knapsack-bench-590-249-4-3-BRS.log) | [0.293460 s](k-dim-knapsack-bench-590-249-4-3-BRS_RIR-LP.log) |

决策数：16,324 → 980。RIR-LP 在整个搜索过程中累计删除 2 次残余行；这是跨分支累计值，不能解释为根输入减少了同样条数。

第二个实例还能独立核对计数：它要求 249 个布尔变量中恰好选 4 个。三条容量约束各自最大的四项系数和分别为 23,477、32,408、11,421，均不超过容量 23,859、42,596、17,429，因此均为冗余约束，计数为 `C(249,4)=156340626`。第一个实例通过同程序不同简化配置交叉核对，不将其宣称为独立穷举验证。

## 筛选范围与边界

初筛横跨 Graph、Auction、Knapsack，后续根据原生背包约束的冗余性筛选候选。共保存 118 次初筛运行，其中 62 次达到外部时限，详见 [screening.csv](screening.csv)。初筛使用两个并发任务，包含编号调整前后的同算法构建，时间仅用于选择候选；上表统一使用最终构建串行重测。

选择标准包含基线耗时与简化收益，因此这是一组经过筛选的演示实例。主例基线实测约 46 秒，属于几十秒量级。第二例更短，用于快速复现。全开所有技术的短时试跑存在变慢或超时情况，不能从单项 RIR-LP 的收益推断默认全开更快。

## 复现与原始记录

在仓库根目录构建 `make JOBS=4`，按根 README 的原生实例命令运行。每组命令依次是固定 BRS、BRS+RIR-LP，重复三轮并轮换先后顺序。计时与参数详见原始记录。

- [runs.csv](runs.csv)：每次的时间、计数、决策数及删行统计。
- [runs.json](runs.json)：完整命令、统计、CPU 信息、程序及输入 SHA256。
- 原始 stdout/stderr 日志链接列在上述逐轮表格中。

程序 SHA256：`0fe1ece778d7b4646da3df9aed797ce2011876cf9874f0e38144d17388ea4759`。

- `benchmarks/opb/knapsack/k-dim-knapsack-bench-556-74-10.opb`：`d8613c4db3bdb3fde410eac2acf39339d6a57aaa4a4356dee6bef4081472abb4`
- `benchmarks/opb/knapsack/k-dim-knapsack-bench-590-249-4.opb`：`6d52e3add15540a173147d58c8702fa80c7fb6fc65c74b18790aa8842e902a09`
