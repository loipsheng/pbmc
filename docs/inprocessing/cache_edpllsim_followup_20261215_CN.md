# EDPLLSim → PBMC 缓存设计逐项复核（2026-12-15）

> 当前接口更新（2026-12-16）：已删除 `-cs`、`-simp-cache`、旧缓存及模式切换。本文的旧参数和测量仅作为历史记录；当前只有残余内容缓存，`-cache-max-cells=0` 关闭，默认20。参见[项目 README](../../README.md)。

> 配置语义更新（2026-12-16）：当前 `-cache-max-cells` 默认20，0表示关闭缓存。本文记录旧版0=不限的历史行为；当前实现与验证见[最新审查报告](cache_design_audit_20261216_CN.md)。

后续更新：entry 懒淘汰已实现，见 [懒淘汰与等式/排序复核](cache_lazy_20261215_CN.md)。下文第 1 节记录实现前的状态；第 6 节已补正 `simplify()` 调用 `sortMatrix()` 的事实。

本轮指定参考版本为 `AAAI_EDPLLSim-main/`；没有修改该目录。PBMC 的“修改前”指上一轮内存管理优化后的状态。本轮进一步加入数值模板 ID 排序、普通 >= 行的最大 gap 合并、residual key 的 Boolean gap saturation 和可配置准入。

## 1. 懒处理：已有哪一层，尚缺哪一层

EDPLLSim 的 [`ComponentCache::find`](../../AAAI_EDPLLSim-main/src/cache.cc#L896) 只访问当前桶，逐项先判断完整键相等，再检查 insertion age；遇到不匹配且过期的 entry 时删除这个桶的老后缀。因此老 entry 仍有机会命中，hit 不续龄。年龄单位是后续新插入次数，默认 51200。达到 `20*age` 的 entry 数阈值还会沿全局 oldest 链清理至约 1/4；模板按删除批次回收。并非所有维护都靠 lazy expiry。

当时 PBMC 的 entry 仍是字节软预算触发、按年龄删除约一半可删除记录，没有迁移上述 Cachet insertion-age lazy expiry 或全局 oldest 链。`my_time_` 是创建 traversal entry 的序号，也不能直接冒充 EDPLLSim 的新缓存插入序号。

PBMC **已有模板层的延迟回收**：release 只减引用、入零引用队列；普通回收累计到 256 项后处理一半，预算压力和生命周期清理会处理全部排队项。查询只 probe，不因 miss 创建模板。本轮保留这些规则；没有将模板的懒回收描述成 entry 的年龄懒淘汰。要迁移后者，需要同时维护 active/root 保护、bucket 顺序和后代污染树，不能直接套用 EDPLLSim 的 suffix 删除。

## 2. N*M 准入

EDPLLSim 的 [`MAX_MATRIX=20`](../../AAAI_EDPLLSim-main/src/linear_constraint.h#L19) 和 [`findCache/insertCache`](../../AAAI_EDPLLSim-main/src/linear_constraint.cc#L1065) 同时限制查询和插入：只有当前 `getN()*getM() <= cache_matrix_limit` 才构键。EDPLLSim 中 limit<=0 关闭缓存。它是构键/缓存准入策略，不是内存预算。

PBMC 此前没有这层限制。本轮增加：

```bash
-cache-max-cells=20   # N*M <= 20 才构键、lookup、存计数
-cache-max-cells=0    # 默认：沿用 PBMC 原来的不限制规模
```

PBMC 的 0 表示 unlimited，与 EDPLLSim 参数的 0 语义不同，选项说明已写明。没有证据表明 EDPLLSim 的最优阈值也适合 PBMC，因此默认行为保持原样，20 可显式复现。N 取 component.nVars()，M 取 component.nlongCls()，在冻结该 entry 快照时计算；等式两侧分别计入 M。普通子 component 只含未赋值变量和遍历得到的活跃行；root 的静态管理 component 则可能含之后被根传播固定的变量。这里不是对合并后的 unique rows 再计算 N*M。

乘法使用 uint64_t。legacy 和 residual 均支持，bypass 继续完全绕开缓存。超阈值时仍建立轻量 traversal entry，以维持父子树、回跳和污染清理；它不保存 packed/residual key，不进行真实 lookup，不保存计数或模板引用。`Cache admission skip` 统计被拒绝的快照数，lookup/hit 不把这些跳过项算作 miss。原有 peak entry 统计包含搜索管理记录，不应解释成已成功准入的计数项数量。

## 3. 模板 ID 排序、最大 RHS 和 gap saturation

### 实际参考版本与用户记忆的区别

`AAAI_EDPLLSim-main/src/cache.cc` 目前仍有两遍排序：`ComponentNormalizer::normalize` 第 300 行按完整 normalized LHS/RHS 排序、同 LHS 留最小 RHS；`BuildComponentKey` 第 170 行再按数值 TemplateID/RHS 排序。`linear_constraint.cc` 的输入矩阵排序是另外一处。也就是说，这份指定代码尚未完全采用“只按模板 ID 排序后合并”的版本。

用户提出的优化成立，条件是这里的 ID 必须为**按当前 LHS 内容寻址的 RowTemplateID**，不能拿原始 ClID/solver constraint ID 替代。相同完整 LHS 在同一池中有相同 TemplateID，排序整数 ID 后同 LHS 自然相邻。模板不要求按 LHS 大小获得 ID，只要求内容相同才相等、活跃引用期间 ID 稳定。

### PBMC 本轮处理

默认路径现在是：真实残余行 → 不排序的内容快照 → probe/acquire 模板 → 按数值 TemplateID 排序 → 普通单行同 ID 保留最大 residual gap → 编码完整 key → hash 定位、完整 bytes 判等。

对同一个 LHS，

```text
L >= g1  AND  L >= g2  <=>  L >= max(g1,g2)
```

因此保留最大 RHS 的判断正确；赋值后实际比较的是 residual gap，而不是原约束的 RHS。文字符号、局部变量位置、真实系数都属于模板。不同 LHS 之间不合并。比较 gap 使用精确正整数的 magnitude，不使用 varint/整条记录 bytes 的字典序来冒充数值大小。TemplateID 同样按 uint64_t 数值比较；ULEB128 的字典序不是整数序。

等式仍是一个原子双侧记录，保留 lower/upper 的模板、gap 和 active 状态；本轮不把上下侧混入普通 >= 行的最大 gap 合并。等式记录按数值 ID 元组及数值 gap 排序。去掉的普通弱行会退还多余模板引用，resident entry 仅持有实际编码行的引用，引用数组也按保留量分配。

默认 `-cache-key-single-sort` 不再对完整行记录做字典序排序；每个 LHS 内部的文字位置排序仍然保留。用于诊断的 canonical `referenceKey()` 和显式 `-no-cache-key-single-sort` 仍可做原始完整记录排序，但它们最终也经过新的 ID 排序与合并，不能称为旧版 key 管理的完整 A/B 开关。

### 与 PBMC gap saturation 的关系

PBMC 论文第 3.3 节和旧 `searchComponent()` 使用的是：

```text
若 0 < gap < min(剩余正系数)，则 key 中 gap := min(剩余正系数)
```

正系数 Boolean LHS 的取值要么是 0，要么至少是这个最小系数，因此这一区间内的阈值有相同模型集合。它是**单行阈值规范化**；同 LHS 最大 gap 则是**多行中的弱约束删除**，两者不是同一个操作。例如 `3x+5y>=1` 和 `>=2` 都饱和成 `>=3`；而 `3x+5y>=4` 与 `>=6` 的合取保留 `>=6`，不会由这一饱和规则自行合并。

修改前只有旧 component traversal 的 `gaps_` 使用它，residual referenceKey 写的是精确未饱和 gap。本轮已在 residual key 的每个有效行中加入该规范化，再进行模板 ID 分组、最大 gap 选择。约束求解数据和 overlay 不受此 key 规范化修改。同 LHS 的最小系数相同，且有效 gap 为正时，`sat(g)=max(g,min_coefficient)`，所以 `sat(max(g1,g2)) = max(sat(g1),sat(g2))`；这也证明两项规范化可以一致地组合。

这也不同于 CS 的系数 saturation：CS 将过大系数截到 gap，可能改变 LHS；PBMC cache gap saturation 是在上述条件下提高 key 中的 gap。`>=` 若另行做 GCD 规约，阈值应取数学 ceil；本轮没有引入 GCD key 规约，不能直接搬 EDPLLSim `<=` 的 floor。

## 4. Boolean 变量域

判断正确：当前 residual component 的未赋值变量域统一是 `{0,1}`，无需像 EDPLLSim 那样逐变量编码 `[lower,upper]`。已固定变量通过剩余变量列表、删去其项和调整 gap 表示。

但“没有整数域数组”不等于可以删掉变量列表：PBMC 仍保留全局变量 ID 列表和 LHS 中带符号的局部位置，区分变量数量/身份和支持。自由变量的计数因子由搜索处理，不能随意从 key/value 一侧单独删除。本轮没有将所有来源不同的同构 component 自动合并。

## 5. CS/SC 改写后的缓存身份

[`effectiveRow`](../../src/core/ComponentManager.cc#L230) 优先读取 SimpRows 中该 RowVersionID 的当前 overlay；没有 overlay 才读冻结的原始 row。随后扣除为真文字贡献、移除已赋值变量，并编码当前剩余的文字位置、符号、系数和 gap。

| 变化 | 模板和完整 component key 的处理 |
| --- | --- |
| LHS 系数/符号/剩余支持改变 | 按新 LHS 内容 probe；已有相同内容则复用，否则 miss，完成后插入时 acquire 新模板 |
| LHS 不变、RHS 改变 | 共享 LHS 模板，gap 进入 component key；若经饱和/弱行删除等规范化后等价，则可以命中同一个完整 key |
| 回跳恢复旧 LHS/RHS | 旧模板和旧计数仍可命中；已回收则重新建立，不依赖旧 ID 恒定 |
| 已存的旧 entry | 不原地改写其模板或 key，继续表示冻结时的残余系统 |

所以“改变就插入新的”应准确表述为：**新内容查找/新完整 key**，不意味着每次变化必分配一个新 ID，也不意味着要覆盖旧模板。lookup 只 probe；只有之后需要存计数时才 acquire。模板引用防止仍有 resident key 使用的 ID 被回收复用。

PBMC 在进入 component 时冻结 pending snapshot，子递归期间 CS/SC 的临时改写不会重写这个 pending key；递归完成时以该 entry 快照存入对应计数。等价简化允许这种快照保留；不能在返回时随手读取当前子层公式替代它。

legacy key 的原始 ClID 只在公式结构不变时足够；源码禁止 legacy 消费 overlay，CS/SC 等在 legacy 下不提交上述结构修改。这是 residual 模板路径存在的原因。

## 6. linear_constraint 的全矩阵字典序排序

[`LinearConstraint::read`](../../AAAI_EDPLLSim-main/src/linear_constraint.cc#L163) 两个入口默认对 `matrix` 做一次字典序排序：系数向量在前，最后一列 RHS 在后。它统一输入行排列，也将相同系数行按 RHS 排在一起；单独这次 sort 不会删除冗余行。`operator==` 仍直接比较 domains 和 matrix，因此从该相等定义可推知，这种统一行顺序也有利于历史上直接把完整状态作为键的方案。排序还会固定后续遍历和先后选择顺序。

此外，`simplify()` 第 400 行在 `ctag` 为真时还会调用 `sortMatrix()`，并非只在读入时排序。变量消去、SC、RIR、平行行和子集冗余删除等产生矩阵变化会设置这个标记。`sortMatrix()` 按完整行排序，并在 global_state_enabled 时同步调整 mPID。这处调用是恢复改写后顺序的重要步骤，之前聊天答复漏述了它。

当前实际缓存改用 ComponentKeyBuilder，后者会对**当前**规范化行及模板 ID 再处理。简化结束时恢复矩阵顺序与缓存键的独立排序是两层操作；本轮 PBMC 的缓存正确性不要求模仿 EDPLLSim 对原始 matrix 的整体重排。

PBMC 无需为缓存对 solver 的所有约束重新排序。它已有 ClID、RowVersion、solver ID、occurrence 和等式侧绑定；运行时为缓存擅自移动公式数组会牵涉这些绑定。只对临时缓存记录排序即可，并应继续保留“每行内部按文字/变量位置整理”的内容规范化。

## 验证与观测

启用 GLPK 的 Release 全量 CTest **53/53 通过**。reference-key-test 新增/扩展：同 LHS 合并后仅保留一个模板引用、去弱行仍命中/去强行不命中、255/256 数值边界、Boolean gap saturation、两种缓存的 N*M 边界、LHS 改写建立不同模板、仅 RHS 改写共享模板、恢复旧内容重新命中，以及原有回收、快照、等式及内存账本检查。

run_gate_2e.py 对固定测例及 30 个确定性随机可满足输入继续枚举 oracle 对照；额外覆盖 legacy/residual 的 1、20 两档准入，并在随机输入中开启全部简化验证 residual 的 0/1/20 三档。MC/WMC/PMC/WPMC 的基础示例另行核对三档准入结果一致。

复现：

```bash
cmake --build build-reviewer-lp -j2
ctest --test-dir build-reviewer-lp --output-on-failure -j2
```

本轮还与上一轮优化后的 executable 比较：Release、相同本地 GMP/GLPK、PaToH 关闭，`-no-td -mode=0 -simp-cache=residual -vs=0 -ablation=1:2:3:4:5:6:7:8:9:10:11:12`，关闭构键计时。四个输入、修改前/修改后不限规模/修改后阈值20、各三次，共 **36/36 完成且精确计数一致**。每轮交替执行方向，未与构建或测试并行；不是大规模性能结论。

| 输入 | 上一轮版本 s | 本轮不限规模 s | 本轮 N*M<=20 s | 精确计数 |
| --- | --- | --- | --- | --- |
| graph/random-gnm-graph-37.mtx.opb | 0.011932 | 0.012029 | 0.013360 | 11414 |
| graph/ba-random-graph-205.mtx.opb | 0.200929 | 0.207629 | 0.217804 | 2738880 |
| knapsack/k-dim-knapsack-bench-312-26-6.opb | 0.003360 | 0.003495 | 0.003027 | 108 |
| knapsack/k-dim-knapsack-bench-636-24-1.opb | 0.003500 | 0.003454 | 0.003572 | 7036530 |

时间为整体墙钟中位数。这些样本没有显示本轮稳定加速，也不能据此认为阈值 20 更好；因此默认不改为 20。图实例主要是子句，重复相同 LHS 的机会不足；单元测试证明弱行合并确实减掉 key 记录和持有引用，不能把结构上的收益直接等同于全程加速。

默认不限规模的四个样本，前后 lookup/hit/insert 次数相同。阈值 20 改变准入和搜索复用，查询统计只包含准入后的尝试，所以命中率分母也改变，不能仅凭命中率提高判断更快。

[原始配对 CSV](cache_edpllsim_followup_20261215_paired.csv)保留各轮状态、计数、时间、RSS 和查询/插入统计；基线 executable 及临时 runner 位于 `/tmp/pbmc-cache-followup/`。这里的“上一轮版本”已经包含此前的内存增量统计优化，与上一份报告中修复逐项全表重算之前的基线不同，不应混用加速比。


缓存实现与 reference-key-test 两个编译单元的 ASan/UBSan 检查通过，链接其余 Release 库。当前 ptrace 环境不支持 LeakSanitizer，成功运行设置 `ASAN_OPTIONS=detect_leaks=0`；没有宣称完成泄漏检测或全程序插桩。

配对基线 SHA256：`5cbc0c05a56a35f0879cf6ea95c2e03a96d1bb5cc4c5ecb13b675052141a39a6`。
本轮 executable SHA256：`8b593e8d68cd99f535335088e19ade0b10e0a5b86adce3a64700f2a34e13f039`。
