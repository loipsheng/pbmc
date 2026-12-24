# PBMC Component Cache 单次记录排序

> 2026-12-18 更新。PBCSim 已固定使用单次排序，移除排序切换、构键计时开关及 `scripts/compare_cache_keys.py`。下文记录当时的开发和测量过程。

> 当前接口更新（2026-12-16）：已删除 `-cs`、`-simp-cache`、旧缓存及模式切换。本文的旧参数和测量仅作为历史记录；当前只有残余内容缓存，`-cache-max-cells=0` 关闭，默认20。参见[项目 README](../../README.md)。

后续实现更新见 [EDPLLSim/PBMC 逐项复核](cache_edpllsim_followup_20261215_CN.md)：该轮新增数值模板 ID 排序、同 LHS 最大 gap 合并、residual gap 饱和及可选 N*M 准入。本文下述实现与测量保留为当时版本记录。

审查及实现日期：2026-12-14。

本次按用户确认的范围修改 PBMC，保留当前缓存键格式，只删除重复的记录排序。EDPLLSim 两份源码均未修改。

## 源码核查与可行性

| 项目 | EDPLLSim 参考实现 | 当前 PBMC residual cache |
| --- | --- | --- |
| 约束方向 | `<=` | 正系数、带符号文字的 `>=` |
| 构键阶段的 GCD 规范化 | 有 | 构键函数不另做 GCD 规范化 |
| 相同 LHS 的冗余合并 | 保留最小 RHS | 保留每条记录，不合并 |
| 等式 | 普通行表示 | 保留 EqualityGroup 的上下两侧及活跃状态 |
| 第一遍记录排序 | 规范化 LHS/RHS | 完整残余记录的字节字典序 |
| 第二遍记录排序 | 数值 Template ID/RHS | 模板编码后完整记录的字节字典序 |
| ID 编码 | 排序后差分编码 | 绝对 ID 的 varint 编码 |
| 模板相等 | hash 定位后完整内容判等 | hash 定位后完整内容判等 |

PBMC 的 `RowTemplatePool::find()` 对 LHS 模板完整字节判等，模板不含 gap。因此同一池中，模板 ID 可以可靠标识模板内容；hash 冲突不会把不同模板当作相同模板。

但直接照搬 EDPLLSim 的去重和差分编码会改变 PBMC 现有键格式及等式记录规则。本次采用更小的修改：`ComponentManager::referenceKey()` 可以跳过记录排序，随后仍由 `ComponentCache::compactKey()` 对最终编码的记录排序。每行内部文字的排序继续保留。

## 修改与正确性边界

旧路径：残余行生成 → 完整记录排序 → 快照序列化/解析 → probe/acquire 模板 → 编码记录排序 → 完整缓存键。

新路径：残余行生成 → 快照序列化/解析 → probe/acquire 模板 → 编码记录排序 → 完整缓存键。

在固定模板池中，把记录映射成模板编码记录之后再排序，结果与输入记录的排列无关。因此第一次排序可以删除。默认 `referenceKey(component, assigns)` 仍返回排序后的规范参考键；只有缓存内部的瞬时快照选择跳过该排序。

插入时的模板分配顺序可能随之改变，所以不能跨两个独立模板池逐字节比较 ID 键。需要比较计数和缓存行为，并在同一个池中验证乱序记录仍能命中。

查询仍只调用 `probe()`，插入仍调用 `acquire()`。没有删除或合并重复记录，同一模板出现多次仍各持有一次引用；释放路径未修改。求解约束、等式分组、准入判断、容量限制和淘汰算法未修改。ID 分配顺序可能影响 varint 长度及预算边界下的淘汰时机，不能承诺任何实例的命中次数绝对不变。

## 开关与测量

- 默认：`-cache-key-single-sort`，只在 residual cache 生效。
- 旧路径：`-no-cache-key-single-sort`。
- 可选计时：`-cache-key-profile`，默认关闭，普通运行不读取构键计时器。
- `-verb=2` 下输出 `Cache key order`、`Cache key profiling`；启用计时后增加 `Cache key builds` 和 `Cache key time`。

`Cache key time` 累加快照生成、快照解析、compact 构键的时间，包含模板访问、最终排序及未命中的提前返回，不包含缓存桶搜索和淘汰。`Cache key builds` 是这些阶段的调用次数，不是分量数。

模板请求次数可能变化：lookup 遇到第一个不存在的模板就返回，改变记录遍历顺序会改变提前返回前的 probe 次数。

对照脚本为 `compare_cache_keys.py`（已随旧模式移除）。它交替运行新旧路径，核对每个实例各轮完成结果的精确计数，记录构键时间、模板请求次数、lookup/hit/insert/reduce、命中率、进程 Peak RSS 和整体墙钟时间。超时会终止整个进程组并记录失败，不能作为更快的求解结果。

```bash
python3 scripts/compare_cache_keys.py \
  --solver build/PBCSim-stats --out /tmp/cache-profile.csv --repeats 5 \
  --solver-option=-ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  --solver-option=-vs=0 \
  benchmarks/opb/graph/random-gnm-graph-37.mtx.opb
```

增加 `--no-profile` 后测量关闭构键计时器的正常运行时间。性能测试应在编译、回归测试等其他工作结束后串行运行。Peak RSS 是整个进程的内存峰值，不能解释成模板池或键自身的内存大小。

## 验证

`reference-key-test` 验证新旧配置下的记录乱序命中、同 LHS 不同 RHS、等式两侧以及引用数保持，并保留现有快照冻结、缺失模板查询、hash 冲突及回收检查。测试通过重排 Component 的约束列表生成新快照，不绕过快照生命周期检查。

`run_gate_2e.py` 对 8 组固定配置和 30 个确定性随机可满足实例，分别验证 legacy、bypass、新 residual、旧 residual 的计数与枚举 oracle 一致。小实例未触发淘汰时，同时核对新旧 residual 的 lookup/hit/insert/reduce 次数一致。

性能样本和回归结果见下方实测记录；小样本只用于验证测量路径及初步观察，不代表大规模实例的性能结论。

## 实测记录

Release、GLPK 关闭，完整回归 **46/46 通过**。补充的同 LHS 检查确认了两个活跃单行实际共享模板且 gap 不同，避免输入预处理改变模板后误测。

以下使用前述全禁用简化的配置，缓存容量默认 4000 MB；每实例、每路径重复 5 次，交替先后顺序。构键耗时来自开启 profile 的独立批次；整体耗时和 Peak RSS 来自关闭 profile 的独立批次。表中时间及内存为中位数，左右分别为旧路径 / 新路径。

| 实例 | 构键时间 ms | 整体墙钟时间 s | 模板请求次数 | 命中率 | Peak RSS KiB |
| --- | --- | --- | --- | --- | --- |
| graph/random-gnm-graph-37 | 5.162 / 5.128 | 0.05742 / 0.05613 | 6485 / 6374 | 38.24% / 38.24% | 8192 / 7936 |
| graph/ba-random-graph-205 | 133.773 / 133.825 | 1.88935 / 2.00344 | 170626 / 170367 | 47.13% / 47.13% | 17152 / 16896 |
| knapsack/312-26-6 | 0.423 / 0.415 | 0.00527 / 0.00498 | 395 / 395 | 13.75% / 13.75% | 7680 / 7680 |
| knapsack/636-24-1 | 0.634 / 0.658 | 0.00750 / 0.00730 | 406 / 406 | 45.63% / 45.63% | 7680 / 7680 |

所有轮次新旧计数一致，依次为 `11414`、`2738880`、`108`、`7036530`，lookup/hit/insert 次数也一致。上述默认容量样本没有触发淘汰。

构键时间有升有降；第二个实例关闭 profile 的整体时间中位数增加约 6%，而开启 profile 的另一批次方向相反。因此这些数据不能支持稳定加速的结论，也不能把小幅 RSS 变化归因为键存储减少。本次没有缩短键格式或减少记录数量。保留旧路径开关可用于后续更大规模对照。

原始结果：[开启计时](cache_key_profile.csv)、[关闭计时](cache_key_unprofiled.csv)。完整文件名见 CSV。复现时在示例命令末尾同时传入这四个实例，关闭计时批次增加 `--no-profile`。

另对 `ba-random-graph-205.mtx.opb` 设置 `-cs=1`、每路径限时 15 秒，两条路径均超时，未取得可比较的完整计数或最终淘汰统计；记录在 [1 MB 超时数据](cache_key_1mb_timeout.csv)，不纳入性能表。

使用 `-cs=4`、关闭 profile 再各运行一次，两条路径均完成，计数同为 `2738880`，均触发 **4 次淘汰**，Peak RSS 均为 12800 KiB。旧路径 lookup/hit/insert 为 `58486/26920/31566`，新路径为 `58445/26907/31538`；预算边界下的缓存行为存在小幅差异，符合模板 ID 分配及编码长度变化的预期。该轮检查与测试目标编译部分重叠，整体耗时仅保留原始数据，不作为独立性能结论。数据见 [4 MB 淘汰检查](cache_key_eviction.csv)。
