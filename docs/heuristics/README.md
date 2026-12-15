# 启发式基准实验

`scripts/compare_heuristics.py` 串行比较 Legacy、DHP、DHP-P、BC、BC-P 和 SHP，保存可复现命令、求解器与实例 SHA256、原始日志、逐次 JSONL 检查点、完整 JSON 报告和 CSV 汇总。

默认从 Auction、Knapsack、Graph、CostGraph 四个数据族中，在指定变量范围内按声明变量数分位点选样，不使用求解时间筛选实例。每个种子执行一轮，逐实例、逐轮轮换策略执行顺序。比较使用同一求解器、TD 关闭、Legacy VS=1、Legacy 回退和相同资源限制。

```bash
python3 scripts/compare_heuristics.py --solver build/pbmc \
  --output docs/heuristics/example-plain --profile plain \
  --min-vars 20 --max-vars 100 --sample-per-family 3 \
  --timeout 2 --seeds 1 2 3
```

`--profile plain` 关闭全部可选递归化简、保留固定 BRS，使用 Legacy 缓存；`--profile residual` 开启递归化简、使用残余缓存。默认缓存预算 128 MiB，虚拟地址空间上限 4096 MiB。输出目录必须不存在。所有进程串行执行；墙钟超时由外层终止当前求解器，不把未完成结果记为计数零。

默认 profile 为 plain。显式指定实例时，将实例参数放在选项之前，或用 `--` 与 `--seeds` 这样的可变长选项分隔。

计数检查只比较成功运行之间的一致性，不构成独立正确性证明。超时日志不一定含完整统计，缺失值保留为空。PAR-2 将超时、内存限制和错误统一记为两倍时限；成功运行的时间中位数、决策数、缓存命中和启发式耗时只根据已完成运行计算。跨算法比较时应优先看完成数和同一实例上的配对时间，不能直接比较各算法不同已完成集合上的平均时间。

日期为 2026-12-03 的本轮实验使用短时限小样本，结论用于筛选后续长时限实验，不代表整个数据集排名。实际结果见同目录中的实验报告。

[2026-12-03 首轮结果与结论](RESULTS_20261203_CN.md)包含 288 次正式比较、完整原始数据链接和下一轮实验建议。

开启递归化简的初步试跑曾触发 RUP 临时 ProofSolver 的地址空间耗尽，见 [原异常诊断](residual-rup-diagnosis.txt)、[修复前试跑汇总](residual-pilot-summary.csv) 和 [实例清单](residual-pilot-manifest.json)。该问题已修复并通过普通构建 44 项、GLPK 构建 50 项回归，详见 [RUP 修复与同参数复测](RUP_RESOURCE_FIX_20261203_CN.md)。历史内存失败不能解释为某种启发式较差；后续可用新构建显式选择 `--profile residual` 重新比较。

求解器默认输出已改为人类可读摘要；实验脚本显式使用 `-verb=2` 收集完整统计。计数与统计由 `scripts/pbmc_output.py` 解析，同时兼容新摘要和历史 `c s`/`c o` 日志。摘要采用墙钟简化耗时，详细日志保留原分项 CPU 计时口径，分析时须区分。
