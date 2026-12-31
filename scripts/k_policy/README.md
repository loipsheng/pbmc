# Kv 和 Kc 重算对照实验

以下命令从项目根目录运行。实验二进制、CSV 和预处理输出都在 `build/k-policy/` 下。实验使用现有 Release 构建的编译和链接参数，单独编译简化器副本，保留正式程序和原测例。每个进程只读一个原始 OPB。

## 复现

```bash
make JOBS=4
python3 scripts/k_policy/build.py
python3 scripts/k_policy/sample.py
python3 scripts/k_policy/run.py pre --jobs 16 --timeout 900
python3 scripts/k_policy/run.py rec --jobs 10 --timeout 5 --list build/k-policy/sample.txt
python3 scripts/k_policy/build.py --isolate
python3 scripts/k_policy/run.py rec --kc-only --tag=-kc --jobs 10 --timeout 5 --list build/k-policy/sample.txt
for i in 1 2 3
do
  python3 scripts/k_policy/run.py rec --tag="-small$i" --jobs 3 --timeout 30 --list build/k-policy/small.txt
  python3 scripts/k_policy/run.py rec --isolate --tag="-parts$i" --jobs 3 --timeout 30 --list build/k-policy/small.txt
done
python3 scripts/k_policy/analyze.py small parts rec rec-kc pre
python3 scripts/k_policy/check.py
```

相同任务和标签会续跑，包含超时的记录也会保留。需要独立复测时使用新标签。原始运行使用多个并发进程，耗时会受机器负载影响。各组内部比较配对测例，跨批次不直接比较秒数。批处理按输入次序轮换策略次序。若有之前正式版的预处理 CSV，则优先调度历史耗时长的输入，并在汇总时逐字节比对单轮输出。

## 口径

- `pre.csv` 的 `one` 为一次根阈值计算、外层一轮。`fixed` 为一次根阈值计算、外层至不动点。`dynamic` 为外层至不动点并在后续每一轮重算 Kv 和 Kc。三者都保留 BICP 局部不动点、SB-LP 后的传播、连续 LP 和后置 Cardinality。若出现冲突、全部满足，或一轮内没有新增正式赋值且没有改写或删除约束，结束迭代。第 100 轮仍未收敛时报告错误。所有轮次在同一内存实例上运行。
- `rec.csv` 比较固定与双阈值重算。两组都对原始 OPB 运行默认 PBCSim，每次进入节点简化只执行一轮。主样本为 Auction、Knapsack 各 120 例和 Graph 六个子类各 20 例，按变量数、行数、文件名排序，取等分区间中点。每次从子进程启动起限时 5 秒。先按完成数比较，再比较两组都完成的相同输入。
- 所有模式首次采用生产版原始净支持统计。动态组在后续每次进入简化器时，初始 UP 和 BRS 稳定后、BICP 前，按活动分量中剩余行的非固定变量重新统计。互补的同源等式两侧合计一行，已独立改写的不等式分别计。Kv 复用 RootK 的收缩加权 Jaccard 公式，Kc 是平均行宽向下取整。阈值在本轮内保持不变。变量数、活动行数及目标宽度判定与正式版相同。遇到终态时不再计算阈值。
- `rec-kc.csv` 是独立配对复测，固定 Kv，仅更新 Kc。`rec-parts*.csv` 对不超过 20 变量的 118 例分别启用固定、仅 Kv、仅 Kc、同时重算。为隔离选路影响，单阈值实验同样计算两个候选值，只应用指定项。三次重复汇总取各指标的中位数。`check.py` 对小例原始输入、三组预处理输出及递归结果独立枚举核对。
- `rec-boundary.csv` 是对主对比中两组完成状态不同的输入用 30 秒上限复查，未并入 5 秒主结果。若已保留相应的 `boundary.txt`，可使用 `python3 scripts/k_policy/run.py rec --tag=-boundary --jobs 3 --timeout 30 --list build/k-policy/boundary.txt`。
- `pre-summary.csv` 的 `seconds` 为 PBSim 报告的单例预处理秒数之和。`rec-summary.csv` 和 `rec-kc-summary.csv` 的 `seconds`、LP 调用量、搜索动作等均限共同完成的输入。`capped_seconds` 包含全部输入，超时记 5 秒。`k_seconds` 包含重算支持统计和阈值公式的时间。`sb_lp`、`sc_lp`、`rir_lp` 分别为三个技术的连续 LP 调用次数。`fixed_vars` 只计进入简化器之后新增的正式赋值，初始传播在三组中相同。

## 下游与正确性复核

运行 `python3 scripts/k_policy/downstream.py` 对比 `pre-changes.csv` 的所有不同输入。使用正式版 `./PBCSim` 分别读取三种残余系统，每组每例外部限时 3 秒，并发 14。计数比较只对返回结果的策略生效。求解耗时不含先前的外置预处理时间。该筛选只用于评估输出变化的影响，不能直接推断全量端到端加速比。

补充的 `rec-kc-boundary.csv` 对 Kc 单独重算与固定组完成状态不同的一个输入用 30 秒复核。主实验和补充对比均使用相同的 360 个输入，分别保留各自同批次的固定基线。主实验和预处理各从记录断点续跑了一次。并行执行与机器负载会影响秒数，固定时间内解出数的个别差异可能来自计时波动。

脚本以单个 OPB 为一次进程输入。实验构建脚本检查并替换指定源代码片段，若正式版的结构改变，需先核对实验副本的入口和选路位置。数据包不含二进制文件、原始测例和全量残余 OPB。
