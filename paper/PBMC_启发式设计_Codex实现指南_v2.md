# PBMC 启发式设计与源码对齐实现指南 v2

修订日期：2026-12-17。适用当前 `src/` 工程布局。策略入口已统一为 `-heuristic=NAME`，默认 `vcis`，其语义仍为 TD + 静态 VCIS；第 8 至 10 节记录历史实现，现行接口见第 11 节。完整当前输入/输出清单见 [启发式说明](../docs/heuristics/README.md)，本轮变化见第 11 节。

## 1 当前源码事实与原指南的差异

| 功能 | 当前源码入口 | 核实结果 |
| --- | --- | --- |
| 静态系数评分和相位 | `src/core/Instance.cc::computeVarCoeffScore` | 逐行贡献截断、聚合、全局最大值归一化，并记录最大单行贡献的文字相位 |
| TD 与静态 VCIS 合成 | `src/core/Counter.cc::setExtraVarScore/addCoeffVarScore` | 按策略计算 TD 或合入 VCIS |
| TD 分数 | `src/core/Counter.cc::computeTDScore` | 按 TD 质心距离缩放至 coef；实际可能因变量数、密度或树宽条件跳过 |
| 最终选择 | `src/core/ComponentManager.cc::pickBranchVar` 的 PB 重载 | VS=1 以 exscore 为首关键字，再频率，再 activity；VS=0 使用频率与 exscore 之和及活动度阈值 |
| 相位使用 | `src/core/Main.cc`、`Counter.cc::copyPBInsPhase/count_main` | Main 按 useCoeffPhase 决定是否复制系数相位，count_main 从 phase 决定第一分支 |
| 已迁移的结构策略 | `src/core/heuristic.h/.cc` | Random、Wdeg、DomWdeg、DHP、DHP-P、BC、BC-P、DomWdeg-P、SHP |
| 当前残余行视图 | `ComponentManager::effectiveRow/buildHeuristicView` | 读取化简覆盖层、扣除真实赋值贡献；结构视图保存支持，numeric=true 时保存精确系数和 gap |
| P 状态 | `HeuristicPathState`、Component 和 Decision | 不可变候选顺序与分支独立游标；第二值分支和子组件从决策快照继承 |
| 当前配置 | `src/core/Config.cc/.h` | heuristic 默认 vcis；支持 TD、静态/动态 VCIS 与结构策略的统一名称；随机种子默认 1 |

默认 `-heuristic=vcis` 通过原 Legacy 评分选择器执行 TD + 静态 VCIS，并非新增只用 VCIS 的算法。`td`、`vcis`、`dyvcis` 等已成为正式统一名称；`gpmc/hp` 等未实现名称仍不能使用。旧目录 `core/`、覆盖目录 `pbmc-mod/` 已不再是当前构建入口；`archive/upstream-overlays/` 是历史材料。

### 1.1 TD 与静态 VCIS 的真实关系

设缩放常数为 C，固定为 100。TD 生成有效分数时：

```text
TD(x) = C * (max_distance - distance[x]) / max_distance
exscore(x) = (TD(x) + StaticVCIS(x)) / 2
```

这是实际合成方式，不是把 GPMC 的完整变量选择压成一个标量后简单相加。VS=1 的比较次序是 exscore、当前有效残余行的变量出现频率、当前 activity；VS=0 的阈值规则并不构成普通的全序，不能拿一个统一排序函数冒充完全相同的行为。分量分解会重新统计未满足有效行的出现频率。2026-12-15 修正了 PB 重载的活动度索引：0 基变量 v 对应 RoundingSat 的 activity[v+1]；Glucose 的 vec 重载仍使用其正确的 0 基索引。

有三个必须保留的配置分支：

- `-heuristic=legacy` 不计算 TD 或 VCIS 额外分数。
- 请求 TD 但 computeTDScore 被条件跳过时，仍可能执行 addCoeffVarScore，得到 StaticVCIS/2。TD 开关打开不等于 TD 分数实际非零。

### 1.2 静态 VCIS 与论文公式不能混写

原指南给出的理想化公式是变量关联行上的平均 a/k。当前实现的单行贡献实际为：

```text
c(j,x) = RHS 为零时 1，否则 min(1, abs(coefficient) / abs(RHS))
sum(x) = 所有关联项 c(j,x) 之和
avg(x) = sum(x) / vars
StaticVCIS(x) = C * avg(x) / max_y avg(y)   // 全零时保持零
```

代码中的分母是 `varCoeffScoreVec.size()`，也就是变量总数；它不是变量 x 的出现次数。正常的非零情形中，共同分母在最大值归一化后抵消，因此最终等价于 C * sum(x) / max_y sum(y)。

例如原稿中的两行 `8x1+2x2+4x3>=10` 与 `3x1+6x2>=6`，理想关联均值为 0.65、0.60、0.40；当前源码的累计值为 1.30、1.20、0.40，归一化得 1、12/13、4/13，再乘 C。两者对 x3 的相对权重不同。

Static 原行为保留。这里的 sum(x) 仅用于解释源码中的跨约束累计，不代表新增 sum 启发式或另设 TD 合成方式；本轮不额外增加静态 mean/sum 变种。

### 1.3 静态 phase 与实验控制

computeVarCoeffScore 在计算单行贡献时，以严格大于更新最大值及相位；正文字对应正相位，负文字对应负相位，并列保留先遇到的文字。初始相位为 -1。`setMaxCoeffVarPhase` 当前只把相位初始化为 -1，不能根据函数名误认为它实现了另一套最大系数选择。

当前 `-vcis=off` 同时令 useVCIS=false、useCoeffPhase=false。因此 `legacy -td -vcis=off` 与默认静态 VCIS 的比较同时改变分数和初始相位，不能声称隔离了评分因素。新增动态模式要保留与静态模式相同的系数相位；独立的相位消融作为后续配置任务，不能偷偷改变旧开关语义。

PB 重载中 activity 当前使用 activity[v]，而 RoundingSat 变量与 phase/Pos 使用 v+1。该偏移需要单独审计；本次不在静态基线中静默修正，以免混入另一项行为变化。

## 2 新动态评分的定义

以下是用户设计的候选方法，并非已存在的 PBMC 论文方法。只在真实传播和化简稳定、组件缓存及分解尚需决定变量时计算。以当前有效的正系数文字行表示：

```text
sum(a(j,i) * literal_i) >= s(j)
U(j) = 所有未赋值有效文字的系数之和
L(j) = U(j) - s(j)
```

如果 effectiveRow 的内容已经删除已赋值项，RHS 直接作为 gap；如果仍有已赋值项，只扣除仍保留的真文字贡献，避免重复扣减。已满足行 s<=0 跳过；s>U 是未处理冲突，不能继续给出正常决策。

U 包含整个行支持，不能只对 eligible 变量求和。使用当前覆盖层系数；不能读回母版系数代替化简结果。等式按当前两侧有效行分别计分，学习约束不额外纳入结构视图；改变此政策须单独命名。

### 2.1 Dynamic Gap VCIS

对变量 x 的当前关联活跃行集合 Omega(x)：

```text
GapMean(x) = mean_j min(a(j,x), s(j)) / s(j)
```

无活跃关联行时为零。每行贡献在 [0,1]。例如 `10x1+8x2+6x3+6x4+2x5>=20` 赋值 x1=x5=1 后，残余行是 `8x2+6x3+6x4>=8`。x2 的原单行比例为 8/20，动态比例为 1。

这里采用关联行 mean 是新设计的明确选择，不是声称完全照抄静态代码的聚合分母。

### 2.2 T 紧度与 Gap Tightness

```text
T(j) = s(j) / U(j)
GapTightMean(x) = mean_j T(j) * min(1, a(j,x)/s(j))
                = mean_j min(a(j,x),s(j)) / U(j)
```

T 在 (0,1]；它是数值紧度，不是满足概率。仅保留上述 GapMean 和 GapTightMean 两种动态项，不实现独立 sum 模式。mean 是对变量关联行贡献的聚合，与后续“TD 分数和 PB 分数相加再除以 2”是不同层次；TD 合成只沿用源码原式。

若 a<=s，乘积简化为 a/U，显式 gap 被抵消；若整行先饱和至 s，系数与 U 仍会变化。不能宣称这一乘积总是同时保留两项独立的 gap 信息。

例子：

| 当前有效行中 x 的系数 | s | U | Gap 贡献 | T | GapTight 贡献 |
| --- | --- | --- | --- | --- | --- |
| 5 | 5 | 100 | 1 | 0.05 | 0.05 |
| 5 | 15 | 21 | 1/3 | 5/7 | 5/21 |

这些是指定系数表示下的手算值；若求解器饱和或改变系数，必须以改变后的表示重新计算。满足或冲突判断仍使用精确整数。Slack 只用于解释和原有传播，不新增独立 Slack 启发式。

## 3 动态项与 TD 合成的设计

### 3.1 保留 TD 并替换静态附加项

新增动态模式使用：

```text
D(x) = GapMean(x) 或 GapTightMean(x)
PB(x) = C * D(x) / max_{eligible y} D(y)   // 最大值为零时全部为零
ExtraDynamic(x) = (FrozenTD(x) + PB(x)) / 2
```

动态归一化范围明确为当前组件 eligible 变量，而静态基线是在初始化时对全体变量归一化。这是新策略的一部分，需要在实验中记录。原始动态分数与合成分数分开保存、测试和统计。

在 setExtraVarScore 中，必须在合入 StaticVCIS 之前保存 TD-only 快照。不能把现有 exscore 直接再加动态项，否则会同时保留静态和动态 VCIS。也不要通过反推 `2*exscore-static` 恢复 TD，因为外部分数路径和开关分支并不共享同一个表达式。

### 3.2 兼容的命令行方案

当前统一名称如下。

| 参数组合 | 语义 | 当前状态 |
| --- | --- | --- |
| heuristic=vcis（默认） | TD 与原静态 VCIS | 已实现 |
| heuristic=td | TD，无静态 VCIS，沿用旧 vcis=off 的系数相位关闭行为 | 已实现；有相位混杂 |
| heuristic=legacy | 无 TD/VCIS 附加分，保留系数相位 | 已实现 |
| heuristic=dyvcis | TD + Dynamic GapMean | 已实现 |
| heuristic=dyvcis-tight | TD + GapTightMean | 已实现 |
| heuristic=dyvcis-p | 综合排序复用 | 已实现 |
| heuristic=dyvcis-tight-p | 对应综合排序复用 | 已实现 |

当前动态策略通过其 heuristic 名称自动选择 TD 框架，要求 VS=1。内部仍使用 Legacy 评分选择器；旧 TD/VCIS 选择开关已删除。TD 实际被跳过时记录 TD 状态，数值按 FrozenTD=0 合成。当前工程已统一为 exact MC，LP 为必需依赖。

VS=0 的动态接线和相位独立控制仍未实现。不增加 only、static mean、tight sum 等额外实验模式。`vcis` 名称表示已有 TD 组合，结构分区名称沿用 dhp。

## 4 P 模式设计与已有结构 P 的区别

现有 DHP-P 保存全部割集，BC-P 保存最高中心性并列者，DomWdeg-P 保存最小比值并列者。它们不使用 Top-K，也没有可配置 pool_size。SHP 使用独立的根静态顺序游标。

没有 -P 的策略不建立、不消费、不继承可复用候选池。每次选择所需的 eligible 集合、临时评分数组或一次性割集不属于持久候选池。非 P 的 DHP/BC 每次决策重算，Legacy 读取静态 exscore；新增非 P 动态模式在每次决策前重新计算动态项。公共状态结构中存在空 pending 字段不代表该模式启用了池。

动态 P 在刷新时排序当前分量的全部可选变量，立即选择首项，后代过滤复用余下顺序。只剩一个候选时直接选择，候选耗尽时释放该分支的列表引用。策略名的 `-p` 自动启用候选复用。

动态策略使用 VS=1，按 ExtraDynamic、当前残余出现频率、活动度降序选点，完全相同时用稳定变量 ID 升序。

复用现有不可变列表与分支游标生命周期：组件保存输入状态，决策节点保存选点后的后代初始快照；子组件和相反赋值分支分别继承，回跳释放离开的状态。缓存命中不恢复旧队列，候选信息不进入计数缓存 key。

每次消费仅过滤当前 eligible 集合；评分过时本来就是 P 的近似，不因每次化简自动清空。保守失效策略可以后续独立命名。刷新失败或队列耗尽不能当作叶子或 UNSAT，应走明确回退。静态 VCIS 的 P 模式暂不新增，因为其附加项本来不重算；若以后缓存 TD/频率/activity 的综合排序，应作为不同实验策略定义。

## 5 残余视图和数值内核

结构启发式原先只需 support。新增数值接口要保存与 support 一一对齐的正系数和精确 gap，U 每行计算一次。默认结构路径不必收集大整数系数，避免给 DHP/BC 引入无关的转换开销。

使用现有 effectiveRow 和真实赋值过滤。先合并重复变量、正负文字对消由导入/覆盖层规范化负责；若数值视图仍有同一变量的多个项，应报不符合规范，不能把它们当独立出现次数。变量统一使用稳定的 0 基组件 ID。

评分内核与搜索控制分离，返回与 view.variables 对齐的 GapMean、GapTightMean。精确计算 gap、系数与 U，仅最后计算有界比例时转换到浮点；避免分子分母分别转 double 导致 inf/inf。浮点仅影响排序，不参与删行、推理或计数。

## 6 DHP 等已有实现的边界

DHP、DHP-P、BC、BC-P、SHP、Random、Wdeg、DomWdeg、DomWdeg-P 已有代码及回归测试。DHP 使用“约束为顶点、变量为超边”的对偶超图；PaToH seed 默认 1，每次调用显式设定。SHP 在根稳定后、首次分解前按广度顺序建立静态排列，之后只扫描分支局部游标。

这些策略位于独立 HeuristicEngine 路径，不自动叠加 TD 的 exscore。不要为了实现动态 VCIS 修改它们的数学定义，也不把 DHP-P 当作 Gap-P 的替代实现。新数值字段和接口须保持这些策略及其默认选择行为回归。

## 7 初版实施顺序和验收门槛（历史）

1. 完成当前指南的源码审查与修订，保留旧静态行为并列出差异。
2. 实现数值残余视图与纯动态评分内核；验证手算、负文字、覆盖层收缩/删除/撤销、满足行、冲突行和大整数。此阶段不宣称新 CLI 模式已可运行。
3. 保存 TD-only 快照，扩展配置，在 VS=1 的 Legacy 路径接入 gap 和 gap-tight；相位保持静态模式一致，验证默认路径不变与不兼容配置拒绝。
4. 接入 pool_size、gap-p 和 gap-tight-p。验证 K=1 与非 P 逐决策一致，K>1 的组件/双分支/回跳独立性，以及候选耗尽重算。
5. 增加原始评分、重算次数、P 命中与跳过、TD 状态和评分耗时统计；开展受控消融。
6. 不扩展其他聚合或 only 模式；后续新增研究策略需用户另行提出。

第一阶段代码落在 `src/core/heuristic.h/.cc` 与 `ComponentManager.cc`；TD 接线阶段才修改 Counter/Config。当前工程通过 CMake 引用 src，不再同步历史 archive。

正确性验收要求：默认 Legacy 的参数与语义不变；新模式仅改变合法选点；小实例与独立穷举计数相同；每次只使用真实稳定状态；不同组件/分支不误共享可变队列。全局计数一致性检查不能替代手算评分和生命周期测试。

性能实验固定程序版本、相位、TD 设置、简化规则、缓存、回跳、资源上限与种子，分别报告完成数、超时、决策数、组件分解/缓存命中、视图构建时间、评分和候选管理时间。不能只通过已完成子集的平均时间排名。

## 8 初版交付状态（历史）

已完成指南修订及第 2 步：HeuristicRow 增加可选的对齐系数和 gap；buildHeuristicView 默认保持结构路径，仅 numeric=true 时收集精确数值；computeDynamicPBScores 返回 GapMean、GapTightMean。

验证包含静态 VCIS 实际归一化锁定、动态手算、非连续 ID、仅部分变量 eligible 时 U 仍覆盖全行、零关联、满足/冲突、截断、4096 位大整数、负文字赋值、覆盖层删除/收缩和回溯恢复。普通构建 46/46、GLPK 构建 52/52 回归通过。

第 3、4 步已接入：Counter 在合入静态 VCIS 前保存 TD-only 快照；动态配置关闭旧静态附加项，在当前稳定组件上计算并归一化动态项，再与 TD 相加除以 2。非 P 模式不保存池；P 模式按综合排序保存 Top-K，并复用组件/决策的分支独立状态。P 命中时不收集数值行、不重算评分，K=1 不建立可复用池。

配置示例：`-heuristic=legacy -td -vs=1 -vcis=gap`、`-vcis=gap-tight`、`-vcis=gap-p -vcis-pool-size=16`、`-vcis=gap-tight-p -vcis-pool-size=16`。新增模式仍限 exact MC、无 d-DNNF、无外部 varscore。相位保持静态默认策略。日志打印具体动态名称与重算/P 命中计数；视图构建和评分分别计时。测试覆盖 TD 非零时的合成排序、频率/活动度平分处理、非 P 不复用、K=1 与非 P 决策数一致、K>1 命中以及双分支/分解/回跳。

集成后的完整回归：普通构建 46/46、GLPK 构建 52/52 通过。精确计数回归分别完成 3009 次和 2478 次检查，包含动态模式、K=1 与 K=3，以及简化/缓存/回跳配置变化。没有新增独立 sum 模式，原有静态默认入口继续保留。

## 9 2026-12-15 源码审查与去冗余

已修正活动度编号错误，并取消不需要的行视图：Dom/Random 及 SHP 的搜索选点只建立变量作用域；SHP 仍在根构造一次行视图。结构 P 和动态 P 命中时也只建立作用域，保留候选过滤，避免重复扫描约束。没有增量维护第二套超图或在行变化后使用过期 residual。

动态评分刷新只计算当前请求的 Gap 或 GapTight，省去另一项有理数除法和数组；公开的纯评分函数仍可以同时返回两项供研究/手算验证。数值视图按变量排序一次后同时填充 support 和 coefficient，不再分别排序。P 命中也不准备不用的 TD/频率/activity 数组。

Gap 的贡献仍为 `min(a,s)/s`；GapTight 的贡献仍为 `min(a,s)/U`，其中 U 是该行全部未赋值文字的原系数和，T=`s/U`。满足行不参与均值，负文字按真实赋值扣减 gap，覆盖层变化/Undo 取当前有效内容，最终仍为 `(FrozenTD + PB)/2`。浮点评分只影响选点，不进入 LP 证明或计数缓存键。

审查详情与本轮验证结果见 [启发式与 LP 审查记录](../docs/heuristics/REVIEW_20261215_CN.md)。上一节测试数字属于先前交付，不替代本轮验收。

## 10 统一策略入口（第一版历史）

`-heuristic` 增加 `td/vcis/gap/gap-tight/gap-p/gap-tight-p/external`，与既有结构策略共用命名及日志入口。默认从旧标签 `legacy` 改为 `vcis`，保持旧默认 TD+VCIS 数学行为；显式 `legacy` 现在对应关闭 TD/VCIS 的原频率/活动度基线。

原 TD/VCIS 选择开关只作兼容解析，并解析成真实策略枚举；新名称与旧选择开关冲突时报错。`-heuristic-pool-size`、`-heuristic-scale` 为正式调节参数，旧 `-vcis-pool-size/-coef` 保留别名，冲突值不能按顺序覆盖。TD 的 time/force/图规模等参数仍是选中 TD 策略后的调节项。

详细日志对所有策略统一输出配置名称、关闭复用后的有效名称、policy、scale、seed、fallback、pool、TD 请求、VCIS 类型和相位；包括在根直接求解的情况。实际 TD 状态另行输出，保留动态/结构策略各自的真实运行统计。简洁摘要继续将 `[INFO]` 配置写 stderr，结果写 stdout。

算法评分、P 池生命周期、简化、缓存和计数协议不因接口统一而重写。结构策略默认不再构造不用的 TD 分数；失败回退 `legacy` 使用未叠加 TD 的频率/活动度基线。当前参数与输出表、例子及本轮验证见 [启发式说明](../docs/heuristics/README.md)。

## 11 当前命令与 P 语义

动态入口为 `dyvcis`、`dyvcis-tight`、`dyvcis-p`、`dyvcis-tight-p`。旧兼容参数、候选池开关和大小参数均已移除。结构策略回退到 Legacy，纯 Dom 因布尔域等大已移除。`external` 与 `-varscore` 已移除。当前命令、Wdeg 及 LP 冲突归因、BC 与 DHP-P 分区审查和输出样例见 [启发式说明](../docs/heuristics/README.md)。
