# PBMC 精确模型计数：已实现简化模块的补充修订、数学审计与 Adaptive K 接入指南（v3.1）

> **用途**：本文件是交给 **已经实现大部分/全部简化技术、正在推进 Adaptive K 的 Codex** 的**补充修改文档（delta specification）**，不是让 Codex 从 Gate 0 重新实现所有算法。发布日期：2026-11-28。
>
> **唯一目标计数模式**：无权、非投影的精确伪布尔模型计数（Exact PB Model Counting，以下简称 MC）。**不再为新增简化模块设计 WMC、WPMC 或投影计数 PMC 的功能和验收**。若原仓库保留其他模式，新模块必须显式禁用于这些模式，旧代码行为保持原状；不得误把 PMC 计数当作完整 MC。
>
> **证据边界**：本文件审阅了用户已提供的导师汇报版 v2、PBMC 最终框架 v3.0、Codex 实施指南 v1.0、Multi-row SC 专项、PBMC 源码分析指南。此前源码事实对应仓库提交 `08eb389` 的**历史分析**。**本会话未获取 Codex 当前分支的实际代码、测试日志或提交记录**；“已经实现到 Adaptive K”是用户当前进度陈述，不意味着本文验证了其实现。下面的类名、签名和调度伪码均需 Codex 与**当前分支**核对。
>
> **优先级**：精确计数正确性 > 冲突/回跳/缓存一致性 > 已有实现复用 > 性能 > 名称/文档重构。禁止一次提交把数学修复、Adaptive K、缓存重写和性能优化混到一起。

## 0. Codex 首先要理解的任务状态和交付物

### 0.1 当前不是重新开发，而是补充审计与小步修改

用户已按旧指导完成简化技术编码，工作推进至 Adaptive K。Codex 收到本文件后：

1. **保存当前工作**：检查 git status、当前分支/commit、既有规则开关、缓存模式、已有验收结果；不要覆盖未提交的改动，也不要声称未经执行的测试已通过。
2. **输出「文档 v3.1 vs 现有代码」差异矩阵**：`已有且正确 / 已有但重复 / 已有但需修正 / 尚未实现 / 本次明确不做`。每条附实际文件、函数、测试命令、证据。
3. **复用已实现的各规则**。合并 BRS 仅指统一**调度入口与语义**；如果当前独立 `.h/.cc` 已成熟，允许保留物理文件并由 BRS 包装或转接。除非测试证明必要，否则不要批量删文件、重写底层算法。
4. **先封闭正确性风险**：重复传播、无效 Reason、目标行自证、Multi-row SC 依赖循环、旧 cache key、回跳丢状态、等式失真与不完整 MC 自由变量计数。
5. **然后在独立提交中完成 Adaptive K**：根仅计算一次，阶段按当前剩余变量数选择**可选增强路径**；原生 UP/BRS、必要状态维护与精确证明绝不被 K 或预算跳过。
6. **提供验收报告**：数学判据、最小反例、随机完整模型集合差分、实际完整 MC 数值对照、开关/预算/K 参数、性能统计及 commit。未通过精确性，停止调参。

建议的新增输出文件（合并入仓库已有同类文件即可，不要强制再造目录）：

```text
docs/inprocessing/
  revision_v3_1_code_delta.md        # 当前分支差异、改变与保留决策
  revision_v3_1_math_contract.md     # 数学性质及证明对应源码
  revision_v3_1_test_results.md      # MC-only 完整测试与反例
  adaptive_k_audit.md                # K 计算时点、公式、开关、日志
  advisor_brief_v3_1.md              # 供用户向师兄、导师汇报的精炼版本
```

### 0.2 原有文档与本补充文档的关系

| 用户提供的文件 | 继续负责 | 本文件增加/修订 |
|---|---|---|
| `PBMC_简化技术_理论证明_等式不等式_冲突学习与递归实施_导师汇报版_v2.md` | 各规则理论、两类输入测例、冲突与 Reason 原理 | 更新 BRS 合并口径、输入等式拆分后统一 `>=` 内核、RPR 与事件状态的最终解释 |
| `PBMC_Final_Simplification_Framework_v3.0_CN.md` | 三阶段技术选型、non-LP/LP 家族与 K 推导 | 明确 Stage I 只显示 BRS+BICP，取消重复基础扫描；Adaptive K 不重新发明新规则 |
| `PBMC_Recursive_Simplification_Codex_Implementation_Guide_v1.0_CN.md` | 独立文件、Gate、Overlay、CacheBypass 和测试原则 | 由于实现已推进至 K，本次不重跑从零 Gate；按差异补丁与回归完成 |
| `PBMC_Pairwise_MultiRow_SC_Codex_Guide_v1.0_CN.md` | SC 精确双行界、候选、依赖与 undo | 提醒 Occurrence List、Top-Q 和证明依赖，检查已有实现而不是覆盖 |
| `PBMC_CODE_ARCHITECTURE_AND_EXTENSION_GUIDE_CN(1).md` / `PBMC_SIMPLIFICATION_TECHNIQUES_INTEGRATION_GUIDE_CN(1).md` | 历史 PBMC `08eb389` 结构和函数定位 | 当前分支按实际调用链重新验证，不把旧行号当硬约束 |

**文档优先级**：数学精确性和当前真实源码事实优先；本补充文档中对既有实施方式的修订优先于旧文档的重复实现建议；未提及的数学规则继续使用旧专章，不自动认定已废弃。

### 0.3 本轮变更清单（Codex 应逐项核实）

| 编号 | 最新统一决策 | 修改类型 | 是否要重新实现数学规则？ |
|---|---|---|---|
| D01 | **BRS = 原生 UP + 逻辑 RV + BasicCheck/RIR**，只保留**一条权威传播路径** | 调度/命名去重 | 否 |
| D02 | 节点不物理执行 EDPLLSim 式 RV 删列；通过 trail、残余 gap 和视图表达 | 数据流去重 | 否 |
| D03 | **RoundingSat 全搜索期在线**，传播、Reason、冲突分析、决策与回跳持续使用 | 架构确认 | 否 |
| D04 | 区分 **Input Canonicalization** 与 **Coefficient Simplification**；现有 RoundingSat `postProcess()` 已做 CS/GCD/CD | 执行时点去重 | 否 |
| D05 | 等式先做好必要的正系数/同变量聚合；可选 Equality-GCD 预检查；最终内部统一为 `>=` 两半边 | 等式数学/接口审计 | 视现状，仅小补丁 |
| D06 | 递归 CS→GCD→CD 只针对**真实 residual 状态变化的 dirty 行**，不每次全量再跑 | 性能与正确性 | 否 |
| D07 | RPR 增强为**有序规范签名 + 精确 hash 分组**，支持同向和反向平行 | 已有实现审计/优化 | 仅必要增量 |
| D08 | Multi-row SC 使用现有/派生 **Occurrence List、Top-Q、Dirty-row** 寻找 pair | 已有实现优化/验收 | 否 |
| D09 | 简化输出统一事件协议：蕴含、已满足、实际变行、证明冗余、真实冲突、完成计数 | 状态适配 | 否 |
| D10 | RUP 的反证是在**移除目标行**后的其他保留行上进行，探测冲突不得进入主搜索冲突分析 | 证明作用域 | 否 |
| D11 | K 根一次、基于原始结构 Jaccard shrinkage，作用于三阶段**可选高成本增强** | 当前主要编码事项 | 新独立策略模块 |
| D12 | **仅完整无权 MC**，取消新增 WMC/WPMC/PMC 设计和测试义务，其他模式须有安全禁用门 | 范围收敛 | 否 |

---

## 1. 统一数学与计数语义：给老师汇报时先说这个

### 1.1 原始输入与搜索内核是两个层次

原 OPB 允许的逻辑形式可写作：

$$
C:\quad \sum_i a_i\ell_i\ \bowtie\ k,\qquad \bowtie\in\{\ge,\le,=\},\quad\ell_i\in\{x_i,\bar x_i\}.
$$

先以**精确整数**合并相同变量的贡献，使用恒等式 `\bar x=1-x` 做负系数正系数化，移除净零项并调整 RHS。规范化后进入搜索核心的单条约束形式为：

$$
C:\quad \sum_i a_i\ell_i\ge k,\qquad a_i\in\mathbb Z_{>0}.
$$

其中每个变量在一条规范行中只有一个极性的文字，不把 `x` 与 `\bar x` 视作独立变量。可对输入等式保留 `source_equality_id` / 两个内部方向的元数据，但不要求每个递归规则再写三套 `>=/<=/=` 分支。

对于正系数行 `S=\sum_i a_i\ell_i`，定义 `A=\sum_i a_i`，有：

$$
S\le k\quad\Longleftrightarrow\quad\sum_i a_i\bar\ell_i\ge A-k.
$$

$$
S=k\quad\Longleftrightarrow\quad
\begin{cases}
S\ge k,\\
\sum_i a_i\bar\ell_i\ge A-k.
\end{cases}
$$

**千万不要把原等式直接套用 `>=` 的 CS 公式**。例如 `5x+2y=2` 只有 `(0,1)` 一个模型；直接改成 `2x+2y=2` 则有两个模型。必须先拆为两条方向不等式，再对各方向执行安全规则。

### 1.2 Equality-GCD：拆分前可做的精确整数预检查

令规范等式 `S=k` 的系数 GCD 为 `g=gcd(a_1,...,a_t)`（移除常量后，RHS 已同步调整）。则：

$$
g\nmid k\ \Longrightarrow\ \text{UNSAT},\qquad
g\mid k\ \Longrightarrow\ \sum_i(a_i/g)\ell_i=k/g.
$$

例如 `2x+4y=3`：`g=2`，但 `2` 不整除 `3`，因此无完整模型。对 `>=` 不等式 GCD 不能要求整除，正确约分为：

$$
\sum_i a_i\ell_i\ge k
\quad\Longleftrightarrow\quad
\sum_i\frac{a_i}{g}\ell_i\ge\left\lceil\frac{k}{g}\right\rceil.
$$

**实施时点要尊重用户当前进度**：当前旧根预处理器已能运行，Codex 正做 Adaptive K。本轮先审计 parser 是否已有正确的等式展开及精确归一化；Equality-GCD 可以作为**独立、可关、可测试的 pre-split enhancement**，不为它而重写整个 `PBInstance::simplifyRenumberedConstraint()`。如果做 K 的原始行特征捕获，必须保留展开前等式单行的 metadata，详见第 9 节。

### 1.3 动态残余行、gap 与 slack

对当前赋值 `\sigma`，已真文字贡献 `T`，未赋值文字最大贡献 `U`：

$$
T=\sum_{\sigma(\ell_i)=1}a_i,\qquad
U=\sum_{\sigma(\ell_i)=\mathrm{undef}}a_i.
$$

$$
\boxed{\mathrm{gap}=k-T,\qquad\mathrm{slack}=U-\mathrm{gap}.}
$$

对规范行，单行状态完全由：

$$
\begin{cases}
\mathrm{gap}\le0 &\Rightarrow \text{当前已满足},\\
\mathrm{gap}>U &\Rightarrow \text{真实节点冲突},\\
0<\mathrm{gap}\le U,\ a_j>\mathrm{slack}&\Rightarrow \ell_j=1\text{ 为强制赋值},\\
\text{其余}&\Rightarrow\text{仍活跃}.
\end{cases}
$$

**不要混淆三种缩紧**：`a_j <- min(a_j,gap)` 是 CS；`a_j <- a_j/g` 且 `gap <- ceil(gap/g)` 是 GCD；PBMC 仅为 cache key 把小于最小剩余系数的正 gap 提升到该系数，是 key canonicalization，**不修改真实传播约束**。

### 1.4 MC 唯一计数不变量

当前**全部剩余变量**的完整模型计数满足：

$$
\operatorname{Count}(F)
=\operatorname{Count}(F|_{x=0})+\operatorname{Count}(F|_{x=1}).
$$

变量不相交的独立组件以及真正自由的 `f` 个布尔变量满足：

$$
\operatorname{Count}(F)=2^f\prod_{h=1}^{d}\operatorname{Count}(F_h).
$$

- 一项 forced assignment 只保留原有的唯一取值，不额外贡献因子 2；
- 一个完全自由、此前未结算的布尔变量贡献 2；
- 返回 `CONFLICT` 只使**当前真实分支/组件计数贡献 0**，不能不经过合法回跳就让整棵搜索树为 0；
- 多行 SC / RSR / RUP 必须保证**整个保留约束系统的模型集合**不变，而非只保持 SAT；
- 任何变量消元、投影语义、权重重构均不在本轮新增模块范围内。

---

## 2. 源码生命周期：RoundingSat 在整个搜索期间持续运行

### 2.1 按历史 `08eb389` 代码指南的基线流程

```text
OPB 输入
  ↓
PBInstance 现有预处理
  ├─ renumberVar()
  ├─ makeRenumberedCoeffPositive()
  ├─ simplifyRenumberedConstraint()      [原有 unit/RV/二项 probing]
  └─ getRenumberedOpb()
  ↓
RoundingSat parser/addInputConstraint()
  ├─ equality 展开为两方向 `>=`
  ├─ ConstrExp 正规化
  └─ postProcess(): removeUnitsAndZeroes → CS(saturate) → GCD → Cardinality Detection
  ↓
RoundingSat attach + 根传播
  ↓
ComponentManager::init() [冻结公式副本、Occurrence Lists、初始组件与缓存相关存储]
  ↓
PBcounter::count_main() [显式搜索状态机，反复执行直到计数完成]
  ├─ RoundingSat 决策/trail/UP/Reason/冲突分析/回跳 [持续在线]
  ├─ 新增 Recursive Simplification [传播之后、分解之前]
  ├─ Component Decomposition + Cache
  └─ Branching / sum / product / backtrack
```

这是**基于旧代码指南的定位**；Codex 必须按当前分支重新定位 parser、postProcess 调用处、`count_main`、`splitComponent` 内部 cache lookup，以及已集成的调度器，不要再假定所有行号未变。

### 2.2 区分三个完全不同的时机

| 阶段 | 谁运行 | 做什么 | 不要误解成什么 |
|---|---|---|---|
| **Input Canonicalization** | PBInstance / RoundingSat parser | 统一符号、等式拆分、正系数/同变量合并 | 不是在每个搜索节点运行一次 |
| **Constraint Construction/PostProcess** | RoundingSat ConstrExp | 对正在构造的行执行 CS/GCD/CD | 不是每次 UP 后都重新对所有当前残余行规范化 |
| **Search Propagation** | RoundingSat watched solver | 每个决策/回跳/正式新蕴含后传播、保留 Reason 和冲突分析能力 | 不是只在初始化或发生冲突时才使用 |
| **Recursive Residual Simplification** | 新 Simplifier | 对当前 `trail` 条件下的 residual view 运行额外的简化、跨行推理、冗余删除 | 不是复制一套 RoundingSat solver |

后续构造学习约束时，RoundingSat 的 `postProcess()` 也可能执行 CS/GCD/CD，但那是在**正在构造的学习约束对象**上，不能当作递归内每个旧残余行已被处理。

### 2.3 新模块在 `count_main()` 的准确逻辑位置

```text
进入一个新的 Decision / Component 状态
       │
       ▼
[RoundingSat UP to fixpoint] ─── true conflict ──→ [PBMC 原冲突分析/条件学习/回跳或回溯]
       │ no conflict                                           │
       ▼                                                       └─→ 恢复后重新 UP
[syncAssign + BRS residual-state check]
       │
       ▼
[BICP (AP + FLP)]
       │
       ▼
[Stage II: dirty-residual CS → GCD → CD → Multi-row SC → normalize changed rows]
       │
       ▼
[Stage III: RPR → Generalized RSR → RUP]
       │
       ├─ new valid implication ───────────────→ [enqueue with Reason] → [RoundingSat UP]
       │
       ├─ real node conflict ─────────────────→ [PBMC conflict protocol / safe 0 + backtrack]
       │
       ├─ proved redundant / row changed ────→ [overlay, undo, index, propagation consistency]
       │
       └─ no pending mandatory work / optional budget exhausted
       ▼
[Finalize residual/assignment/accounting state]
       ▼
[ComponentManager.splitComponent() + cache lookup]
       ▼
[cache hit: reuse result] / [cache miss: PBMC branch via RoundingSat decide()]
       ▼
[child states repeat UP → simplify → decomposition → cache → branch]
```

**BRS 的 UP 就是最上方那一次 `runPropagationWithoutLearnt()`，并非调度器内又重复完整 UP。** 如果当前分支实现了 `BRS.run()` 内部再调用 UP，则在 `count_main()` 不要重复调用同一个 propagation；保持唯一权威 trail/qhead/Reason 接口即可。

### 2.4 搜索与冲突学习是“有冲突才触发”，不是每节点固定阶段

- 无冲突：先 UP、再简化、最后分解；
- BICP 的单侧试探冲突：推出相反赋值 `IMPLIED`，**不是**主节点 `CONFLICT`；
- RUP 否定目标约束的临时冲突：说明目标行冗余 `ROW_REMOVED`，**不是**主节点 `CONFLICT`；
- 当前真实状态冲突：已有可用 PB 证明时使用原有分析/选择性学习/`limlevel` 回跳；没有可学习的 PB Reason 但有严格数学无解证明时，**当前分支计 0、进行安全的计数回溯**；
- 新推导后继续 UP；回跳到新状态后也继续 UP，**不能在同一个已经冲突的节点不停简化直至不冲突**。

### 2.5 EDPLLSim 式 RV 删除列 vs PBMC 原生 UP + 残余 gap

**决定**：节点内不再物理删全局约束矩阵的固定变量列，不新增独立 `RV` 扫描。由 RoundingSat trail 和 ComponentManager/residual overlay 基于当前赋值逻辑计算：

$$
C:5x+2y+z\ge4,\quad x=1
\quad\Longrightarrow\quad 2y+z\ge-1.
$$

数学上这是 RV；实现上 solver 旧行保持不变，在残余视图中 `gap=4-5=-1`，BRS 标为当前已满足。这样已有 Reason、watch 和回跳无需重建。若 Codex 先前真的在每次 UP 后修改 `rs::Constr` 或 ComponentManager 冻结矩阵，请立刻列为**安全阻塞项**：需要证明 watch/reason/undo/cache 同步或撤销该物理修改，不能仅因为小测例通过就保留。

---

## 3. Stage I 最终修订：BRS 与 BICP

### 3.1 统一名称：BRS = Basic Row Simplification

**BRS（Basic Row Simplification，基本行简化）**是框架层的**单个模块/入口**，覆盖旧文档分开的 `UP`、逻辑 `RV`、`BasicCheck` 和 `RIR` 的基本职责；不是一条新提出的数学定理，也不应为了合并而重写成熟的 RoundingSat watcher。

- **UP**：基于 `a_j>slack` 推出必须赋真的 literal，或在负 slack 时发现冲突；真实赋值进入 RoundingSat trail，由其管理 Reason。
- **逻辑 RV**：用现有 trail 计算残余 gap，忽略已经固定的 literal，**不复制并删改整张矩阵**；`syncAssign()` 是求解器向 ComponentManager 的状态同步，不是又一次数学 RV。
- **BasicCheck/RIR**：对每条有必要检查的残余行判断恒真、冲突和继续活跃；真正当前节点已满足的行交由已有 component 构造逻辑忽略，或按审计后的可回溯 active-mask 维护。

数学判据（全部为规范单个 `>=` 行）：

$$
\mathrm{gap}\le0\Rightarrow\operatorname{RowInactive},\qquad
\mathrm{gap}>U\Rightarrow\operatorname{Conflict},\qquad
a_j>U-\mathrm{gap}\Rightarrow\ell_j=1.
$$

**测例**：`5x+2y+z>=4` 有 `U=8, slack=4`，故 `x=1`；代入后的残余 gap `4-5=-1`，当前行失活。该例在同一原始输入上的其他未被约束变量仍须正确参与自由变量计数。

**Codex 改动要求**：

1. 如果现有 `BasicCheckRule` 和 `IndividualRowRule` 都完整遍历了同一条行，则只保留**一次行活动界计算**，把结果共享给事件处理或原函数；必要时内部文件名不变，仅对外统一 `BRS`。
2. 如果 `count_main()` 已执行 `runPropagationWithoutLearnt(true)`，BRS **不得无条件再次调用完整传播**；但在新赋值提交后，必须让原生传播处理新的 pending trail。
3. 如果某一行原生 `searchComponent()` 已判断满足，不再额外制造与该行一致的永久删除操作；防止 `ROW_INACTIVE` 被误当跨节点的 `ROW_REMOVED`。
4. BRS 只能报告当前真实状态下的冲突，不要用临时探测的副作用来报冲突。
5. 在写论文/导师汇报时称“原生传播与残余行检查的统一基础层”，不把 BRS 作为一个未经验证的新数学算法贡献。

### 3.2 BICP：AP + FLP 的单个双向探测引擎

名称沿用 **Bidirectional Implication and Conflict Probing（BICP）**；AP 和 FLP 不应分别做两轮相同变量的 `0/1` 试探。对未赋值变量 `x`，使用同一个严格可回滚的 ProbeEngine：

$$
P_0=\operatorname{UP}(F\land\bar x),\qquad
P_1=\operatorname{UP}(F\land x).
$$

| `P0` | `P1` | 可以严格得出的结果 | 主循环事件 |
|---|---|---|---|
| 冲突 | 未冲突 | `F` 蕴含 `x=1` | `IMPLIED(x)` |
| 未冲突 | 冲突 | `F` 蕴含 `x=0` | `IMPLIED(\bar x)` |
| 冲突 | 冲突 | 当前真实公式 `F` 不可满足 | `CONFLICT`（需独立证明/Reason） |
| 均未冲突 | 均未冲突 | 两侧共同推出的每个文字 `y` 在 F 中必真 | `IMPLIED(y)` |
| 任一侧预算未完成 | 其他状态 | 只能接受**已有充分证明**的结论；不作未经证实的推断 | `UNKNOWN`/无改动 |

数学根据：

$$
(F\land x\models y)\land(F\land\bar x\models y)
\quad\Longrightarrow\quad F\models y.
$$

$$
F\land\bar x\models\bot\quad\Longrightarrow\quad F\models x.
$$

**不等式 FLP 测例**：

$$
F:\quad x+y\ge1,\quad x+z\ge1,\quad y+z\le1.
$$

临时 `x=0` 强制 `y=z=1`，违反第三条，故正式推断 `x=1`，**不是**把真实根节点计数设为 0。原公式共有 `3` 个模型。

**等式测例**：`x+y=1` 的内部两方向必须都参与假设传播；试探 `x=0` 得 `y=1`，试探 `x=1` 得 `y=0`，没有共同固定文字。不能把“探测到互补关系”误作“根节点 y 已固定”。等式自身恰有 `2` 个模型。

**工程底线**：临时 trail、watches、qhead、Reason、decision levels、overlay、组件/缓存状态和计数记账均不得泄漏到正式搜索；非根蕴含需要 RoundingSat 可用且证明正确的 Reason（或合法 guarded consequence），不能直接 `decide(implied_lit)`；临时 probe 的矛盾不直接触发主搜索的学习约束流程。

### 3.3 与 Adaptive K 的关系

BRS 的必要传播/状态维护是**always-on 基础功能**；BICP 属于有预算的增强型 Non-LP 探测，可由 K 策略选择是否尝试。K 绝不能在大分量时关闭 UP 或禁止已经有 pending literal 的传播。

---

## 4. Stage II 最终修订：根 postProcess 复用与递归残余变换

### 4.1 版本 A 保持不变

用户已确认：

$$
\boxed{\text{CS}\ \longrightarrow\ \text{GCD}\ \longrightarrow\ \text{Cardinality Detection}}.
$$

RoundingSat `ConstrExp::postProcess()` 在**构造约束**时已经使用 `removeUnitsAndZeroes → saturate → divideByGCD → simplifyToCardinality(true)`，学习约束构造也可能调用。**数学实现优先复用 RoundingSat**；绝不能将已有 `postProcess()` 宣称为本研究首次提出的 CS/GCD/CD。

但根输入某条约束被规范化，不代表它在**后来某次变量固定后的残余 gap** 下也已经被规范化。递归版的研究对象是动态 residual formula，而非重复扫描原行。

### 4.2 CS（Coefficient Saturation）：规范 PB 不等式的单行等价式

对 `gap>0` 的残余行：

$$
\boxed{
\sum_i a_i\ell_i\ge\mathrm{gap}
\quad\Longleftrightarrow\quad
\sum_i\min(a_i,\mathrm{gap})\ell_i\ge\mathrm{gap}.
}
$$

**测例**：`7x+5y+2z>=7` 在初始化时没有 CS/GCD/CD 收益；若搜索中 `z=1`，残余为 `7x+5y>=5`，经 CS 成为 `5x+5y>=5`，再 GCD 成为 `x+y>=1`。在固定 `z=1` 的作用域中两式都对应 `(x,y)` 的 `3` 个模型。**这是递归重新触发的合理性，而不是新数学规则**。

### 4.3 GCD：不等式进位，不是等式任意进位

令 `g=gcd(a_1,...,a_t)`：

$$
\sum_i a_i\ell_i\ge\mathrm{gap}
\quad\Longleftrightarrow\quad
\sum_i(a_i/g)\ell_i\ge\left\lceil\frac{\mathrm{gap}}{g}\right\rceil.
$$

- 等式在拆分前做整除检查；拆分之后，各方向按 `>=` 的规则处理；
- 含负 RHS/其他极性时用**数学上正确的整数 ceil/floor**，不要依赖浮点运算或 C++ 向零截断；
- 使用精确整数/有理数，不允许 `double` 的 `EPS` 推断影响删行、冲突或固定变量。

### 4.4 Cardinality Detection：证明不同系数可以等价于单位系数行

目标是检验：

$$
\sum_{i=1}^t a_i\ell_i\ge k
\quad\Longleftrightarrow\quad
\sum_{i=1}^t\ell_i\ge q.
$$

将正系数升序排为 `a_(1) ≤ ... ≤ a_(t)`。充分且必要的判据（针对 `1≤q≤t`、规范正系数且非恒真/冲突的单行）：

$$
\boxed{
\sum_{i=t-q+2}^{t} a_{(i)}<k
\qquad\text{且}\qquad
\sum_{i=1}^{q}a_{(i)}\ge k.
}
$$

第一项是“最大的 `q-1` 个系数之和仍不能满足”，`q=1` 时空和为 0；第二项是“最小的 q 个系数之和已足以满足”。任意更多真文字的和不会更小，因此上式精确描述真假集合。

**测例**：`3x+3y+2z>=5`，升序 `(2,3,3)`。取 `q=2`：最大 `q-1` 系数 `3<5`，最小 `q` 系数 `2+3=5`，所以等价于 `x+y+z>=2`，二者都是 `4` 个模型。

**等式反例**：`3x+3y+2z=5` 不能替换为 `x+y+z=2`；原等式只允许 `(x,z)=(1,1),y=0` 或 `(y,z)=(1,1),x=0`，共 `2` 个模型；后者有 `3` 个。必须保证已将等式展开成两个方向，并分别保持等价。

### 4.5 动态 CS/GCD/CD 的避免重复规则

对 Codex 当前已实现规则做以下审计：

1. 根 `postProcess` 已规范化的行，在**没有新的 trail 赋值、残余 gap/支持集/系数变化**前，不能每个节点无意义重新调用一套相同的 CS/GCD/CD。
2. 当任一文字赋值使该行的残余系数列表或 gap 改变，或 Multi-row SC 提交改变该行后，标记 `dirty`/revision，再尝试版本 A。
3. 如果需要借助 RoundingSat `ConstrExp` 规范化，**只对临时/可回溯 residual 对象调用安全接口**，不原地修改已 attach 的 `rs::Constr`。
4. `NO_GAIN` 的重试要带 `(row_content_revision, assignment_scope_revision)` 去重；同一数学状态下不可无限重复。
5. `ROW_CHANGED` 仅在确实 commit 改写后返回；只读 dry-run 不允许发已改写事件。
6. 改写后同步 solver 可见语义、ComponentManager、gap、occurrence、RPR index、Undo 和新缓存身份；没有经过审计的全链闭环时，仅运行 dry-run 或 CacheBypass 并阻止不安全提交。**CacheBypass 不等于自动修复传播/分解。**

### 4.6 Pairwise Multi-row SC：与单行 CS 本质不同

选目标行 `C:a\ell+R>=k`，其他**保留且当前有效的约束集合** `G` 严格证明：

$$
G\models R\ge L_R,\qquad L_R\ge0.
$$

则（`0≤L_R<k`）：

$$
\boxed{a'=\min(a,k-L_R)}
$$

并且：

$$
\boxed{G\land(a\ell+R\ge k)\equiv G\land(a'\ell+R\ge k).}
$$

若 `L_R≥k`，由 `G` 直接蕴含目标行，应交给冗余删除，而不是盲目令目标某系数为零。**该规则是「全系统等价」，通常并非单行自身等价**，因此依赖的辅助行不能随后以错误顺序被无证明地删除。

对任意一条辅助行 `H:L_h≥k_h` 和非负有理比例 `λ`，有安全下界：

$$
R\ge \lambda k_h+
\min_{\mathbf x\in\{0,1\}^V}(R-\lambda L_h).
$$

写成变量的仿射式 `D=c+Σ d_v x_v` 后：

$$
\boxed{\min D=c+\sum_v\min(0,d_v).}
$$

因为 `R` 的值是整数，可以对经精确证明的有理下界向上取整得到整数 `L_R`；计算必须使用精确大整数/有理数。`λ` 可以试有限候选，不能以浮点近似证书执行真实改写。

**双行测例**：

$$
C_1:8x+3y+2z\ge5,\qquad C_2:y+z\ge1.
$$

从 `C2` 推出 `R=3y+2z≥2`，所以 `x` 的系数可以从 `8` 减为 `3`：

$$
C_1':3x+3y+2z\ge5.
$$

整套系统 `C1∧C2` 与 `C1'∧C2` 各有 `4` 个完整模型。**禁止单独比较 C1 和 C1' 并声称二者等价。**

**禁止同时提交多次单项缩紧的反例**：

$$
C_1:5x+5y+5z\ge6,\qquad H:x+y+z\ge2.
$$

在保留 H 时，逐项独立把一个系数 `5→1` 可以成立，但一次性把三个系数全部改成 `1`，新目标行变成 `x+y+z≥6`，原系统 `4` 个模型直接变为 `0` 个。**必须每次 commit 一个改动、更新依赖与残余式后重新证明下一个系数**。

### 4.7 Multi-row SC 配对图与实际索引

不必为候选生成额外构造一个昂贵的全量图对象。把变量—约束二部图实现为 **Occurrence List / 倒排索引** 即可。

目标待强化 `a_j\ell_j+R`，以余项变量支持集 `S_R` 找辅助行：

```text
candidate_helpers := union(occ[var] for var in support(R))
remove target self
filter inactive / wrong scope / no valid shared-reasoning condition
rank by estimated_gain, Jaccard, row size, proof cost
keep bounded Top-Q
for each helper and limited exact lambda:
    derive certified lower bound R >= L_R
    compare a_j' < a_j
    commit only after full-system equivalence verification
```

- `occ` 优先复用/适配 ComponentManager 的 `occlists_`、`occ_pool_`；历史分析表明它们在 `init()` 时基于冻结原始约束建立。**不能在动态系数、失活、回跳后仍不加过滤地使用旧索引。**
- 与 `R` 有重叠的行不一定有收益，Jaccard **只负责排序，不是逻辑证明**。
- 每目标最多 `Q` 条候选、每对最多 `r` 个比例，扫描次数/nnz 工作量计入预算；未证明时保守放弃而不改公式。
- 目标行没变而辅助行变了，也可能获得新界；Dirty-row 唤醒需包含“变化 helper → 相关 targets”。
- 顺序候选 + 共享计算的目标复杂度可接近 `O(r*m*Q*L)` 每轮（候选生成和大整数位操作额外计），不要无上界 `O(m²L²)`。
- 双行规则先保持正系数**仅递减**、不生成新的非零项；条件式 SC、全面 lifting 和多辅助行联合应独立实验，不在本次 K 追加时顺手加入。

---

## 5. Stage III 最终修订：RPR、Generalized RSR、RUP

### 5.1 RPR：沿用 EDPLLSim 行规范化思想，但不要重排 solver 内部约束 ID

**RPR（Removing Parallel Rows）**可分为：

1. **同向平行**：相同线性表达式存在多个下界，保留更严格的下界；若只是精确重复约束，保留一条；
2. **反向平行**：同一表达式同时存在下界和上界，可以直接检查区间是否矛盾、是否收缩为等式；
3. **不同但比例相同的系数**：先做 GCD/精确比例处理再对齐方向、再检查 bound；不能仅按变量支持集相同就断定平行。

规范正系数/正负文字形式下，同向示例：

$$
C_1:2x+3y\ge2,\qquad C_2:2x+3y\ge4.
$$

由 `C2` 蕴含 `C1`，故保留 `C2`。一般式：

$$
(L\ge k_1)\land(L\ge k_2)
\quad\Longleftrightarrow\quad L\ge\max(k_1,k_2).
$$

**反向平行**：正系数 `L=Σ a_i ℓ_i`，`A=Σ a_i`。若另一行是 `Σ a_i \barℓ_i≥k_2`，则：

$$
\sum_i a_i\bar\ell_i\ge k_2
\quad\Longleftrightarrow\quad L\le A-k_2.
$$

因此：

$$
\boxed{k_1\le L\le A-k_2.}
$$

- `k1+k2>A`：上下界矛盾，返回**真实节点冲突**；
- `k1+k2=A`：逻辑上约束到单个等式值 `L=k1`；是否实改等式应独立论证与测试；
- `k1+k2<A`：通常保留上下两个方向；区间非空**不保证** Boolean subset-sum 一定有取值，不能以此判 SAT。

**反向测例**：`x+y+z>=2` 与 `\bar x+\bar y+\bar z>=2`，因 `A=3`、`k1+k2=4>A`，整个公式不可满足；两条单行都没有强制变量，不同于 BRS。把第二条 RHS 改成 `1`，则上界为 `2`，系统等价于 `x+y+z=2`，共有 `3` 个模型。

### 5.2 推荐的统一 RPR 规范签名（含负文字与反向方向）

用普通 Boolean 变量的仿射形式表示规范 PB 行：

$$
L=c+\sum_v b_v x_v,\qquad b_v\in\mathbb Z,\quad c\in\mathbb Z.
$$

例如 `2\bar x+3y>=4` 化成 `-2x+3y>=2`：`c=2`, `b_x=-2`, `b_y=3`, `rhs=k-c=2`。设 `g=gcd(|b_v|)`，对所有非零 `b_v` 除 `g`。再选方向 `s∈{+1,-1}`，令第一个非零系数（按变量 ID）为正，得到统一的**primitive oriented coefficient vector**：

$$
B=\sum_v \frac{s b_v}{g}x_v,\quad\text{首个非零系数为正}.
$$

令 `r=k-c`。对原 `L≥k`，有以下两种 bound 结果：

$$
\begin{cases}
B\ge\lceil r/g\rceil,& s=+1,\\
B\le\lfloor-r/g\rfloor,& s=-1.
\end{cases}
$$

因此 `signature = sorted[(varID, normalized_signed_coefficient)]` 可以作为 **同一线性表达式 B** 的哈希分组键，另保存方向和 bound 类型/值：

```text
canonical RPR group key:
  ordered primitive coefficient vector B
  (the first nonzero signed coefficient of B is positive)

group payload:
  strongest_lower_bound: B >= L
  strongest_upper_bound: B <= U
  provenance row IDs + active proof dependencies
```

**整数 bound 必须使用精确的 ceil/floor**。哈希只用于分桶：碰撞后必须比较**完整有序系数向量**，不能只看 64-bit hash 就认为两行平行。

例：

$$
4x+6y\ge5\quad\Longleftrightarrow\quad 2x+3y\ge3.
$$

$$
2\bar x+3\bar y\ge3\quad\Longleftrightarrow\quad 2x+3y\le2.
$$

二者经上述签名落到同一 primitive `B=2x+3y` 下，同时有 `B≥3` 与 `B≤2`，立即报告冲突。

**注意**：上述是规范签名设计方案，不是声称当前 RPR 代码已经这样实现。Codex 应比对现有 RPR 的 normalization/hash、是否支持 opposite polarity、是否会把 `b` 相同但常数 `c` 不同的行错误分组，以及是否对大整数溢出。

### 5.3 排序优化与复杂度

设 `m` 为当前活跃行数、`L` 为平均行长：

| RPR 实现 | 预期主要工作（忽略任意精度位成本） | 评价 |
|---|---|---|
| 全量两两遍历 | `O(m² L)` | 可做正确性 reference，不宜常开 |
| 每行规范化后整体排序 | 典型 `O(m L log L + m L log m)` | 保证相同签名相邻，适合作基线 |
| 每行规范化后 hash 分组 | 平均 `O(m L log L)` + 分组内精确比较 | 首选（若输入原本已按变量排序可省一部分） |

**只对签名或索引排序**，不要为 RPR 改写已 attach 的 RoundingSat 约束排列、solver CRef、`ComponentManager` 已冻结的 `ClID` 映射。动态 SC/GCD/删除行后更新对应签名和 active membership；回溯后恢复或重建有效索引，避免 stale hash 命中。RPR 不等于组件缓存，二者的 key 和生命周期不能混用。

### 5.4 Generalized RSR：不同系数也可证明蕴含，但必须检查严格充分条件

给定保留行 `Ci: Li≥ki` 与目标行 `Cj: Lj≥kj`，若：

$$
\boxed{
\min_{\mathbf x\in\{0,1\}^{V_i\cup V_j}}(L_j-L_i)
\ge k_j-k_i
}
$$

则：

$$
C_i\models C_j.
$$

证明：`Lj=Li+(Lj-Li)≥ki+(kj-ki)=kj`。因为差值是**对所有 Boolean 赋值**的下界，连不满足源行的点也考虑，判据保守但安全。

把 `Lj-Li=c+Σ d_v x_v` 化为仿射形式后：

$$
\min(L_j-L_i)=c+\sum_v\min(0,d_v).
$$

**正比例扩展**：整数 `p,q>0`，若：

$$
\boxed{
\min(qL_j-pL_i)\ge qk_j-pk_i,
}
$$

同样推出 `Ci ⊨ Cj`。比例/候选上限由预算限制，浮点近似不用于证明。

**不同系数成功例**：`Ci:3x+2y>=3` 与 `Cj:4x+3y+z>=3`，有 `Lj-Li=x+y+z≥0`，RHS 差 0，所以 `Ci` 蕴含 `Cj`。保留 `Ci` 即可，模型数仍为 4（`x=1`，`y,z` 自由）。

**比例 1 检测不出、比例法可检出**：

$$
C_i:3x+2y\ge3,\qquad C_j:x+y\ge1.
$$

取 `p=q=1` 时 min 差 `-3` 小于 RHS 差 `-2`，判据失败；但 `p=1,q=3` 时 `3Lj-Li=y≥0`，且 `3kj-ki=0`，成功证明 `Ci` 蕴含 `Cj`。检测失败**不是**非冗余证明。

**误删反例**：`3x+2y>=3` **不蕴含** `x+y>=2`；赋值 `(x,y)=(1,0)` 满足前者却不满足后者。若源码只凭 support 包含、共享变量或粗略比例就删除，此例必须失败。

### 5.5 RUP：反证式证明目标行冗余；临时冲突不等于主搜索冲突

设 `F=G∧C`，**目标行 C 必须真的从测试前提中排除**。想删除 C，必须证明 `G ⊨ C`：

$$
G\land\neg C\models\bot
\quad\Longrightarrow\quad
G\models C
\quad\Longrightarrow\quad
G\land C\equiv G.
$$

对规范 PB 不等式 `C:Σ a_iℓ_i≥k`，`A=Σ a_i`，精确否定为：

$$
\boxed{\neg C:\quad \sum_i a_i\bar\ell_i\ge A-k+1.}
$$

RUP 通过临时向**不含目标行的有效前提集合**加入 `¬C` 后执行 UP 直到冲突，从而证明冗余。若未通过 UP 推出冲突，只代表 `RUP UNKNOWN/FAILED_TO_PROVE`，**不能声称目标确实必要**。

**测例**：`G={x+y>=1, \bar x+z>=1}`，想删除 `C:y+z>=1`。临时否定 `C` 给 `y=z=0`；第一条推出 `x=1`，第二条推出 `x=0`，矛盾；故 C 冗余。保留 G 的完整模型数为 4，与 G∧C 相同。

**与等式的关系**：初始等式 `S=k` 已展开为下界/上界两半边；如果目标是删除**整条原等式**，必须在去掉两个半边后的其他保留前提下，分别证明两个方向都被蕴含。若只是删除其中一条内部不等式，则可单独证明该方向冗余，而另一半仍保留；不得把“一个方向 RUP 成功”误认为“整个等式可以删”。

**非常容易出错的实现点**：`ComponentManager` 只在分解视图中 mask 掉 C 不够，若 RUP 临时传播仍使用 RoundingSat 已 attach 的 C，则会让 C 证明自己。还要防止使用依赖 C 才导出的 learned 约束作为不受限前提，从而形成循环证明。对当前分支条件有效的删除，必须明确 Undo 与证明作用域。

### 5.6 可选 LP 增强（如已有实现，也要做证书审计）

| LP 技术 | 数学任务 | 必须额外证明 |
|---|---|---|
| SB-LP | 从 LP relaxation 推出 Boolean 变量被固定 | LP bound 对布尔可行集有效，且严格 0/1 结论具备**精确可检查的界/证书** |
| SC-LP | 从其余约束 LP 松弛得到余项 `R` 的有效下界 | 目标行自身不参与自证；系数改写全系统等价；界经精确核验 |
| RIR-LP | 证明其余保留约束已蕴含目标行或证明当前系统不可行 | 不得借助目标自身证明冗余；区分真实冲突与只读局部探测 |

用户 EDPLLSim 曾遇到过大整数下 `double/EPS` 致错误约简的反例，因此 Codex 不可把 LP solver 的 `OPTIMAL` 或浮点容差直接当作精确 PB 计数的删行依据。如果当前 LP 尚未获得可核验证书：保留 `dry-run/unknown`，不得提交改变模型集合的结果；K 策略也不能假装它是已可用的精确 LP 技术。

---

## 6. 简化输出状态：不是新技术，而是“规则 → PBMC”协议

### 6.1 为什么不能全部返回 bool？

同为成功简化：

- UP / BICP 可能得到**必须赋值**；
- CS / Multi-row SC 可能得到**残余行的实际系数变化**；
- RIR 可能发现**当前分支约束已满足**；
- RPR / RSR / RUP 可能得到**经其他约束证明的冗余行删除**；
- RPR 或完整 BICP 可能证明**当前真实节点无解**；
- 对全已满足、自由变量数可结算的分量可能得到**直接计数结果**。

单个 `bool` 无法表达这些后果，尤其不能区分真实冲突与临时假设冲突。

### 6.2 推荐统一事件表

| 事件 | 中文 | 举例/形式 | 后续动作与撤销 |
|---|---|---|---|
| `UNCHANGED` | 本规则未造成变化 | GCD=1；RSR 判据不成立 | 下一规则；不代表该行不冗余 |
| `IMPLIED` | 严格证明新的固定文字 | BICP `F∧¬x→⊥` 得 `x=1` | 提交可用 Reason；回原生 UP |
| `ROW_CHANGED` | 实际提交行的系数/RHS/文字变换 | 残余 `7x+5y>=5` → `x+y>=1` | 更新 overlay / revision / occurrence / cache identity / undo；必要重新传播 |
| `ROW_INACTIVE` | 当前赋值使单行已满足 | `x+y>=1`，当前 `x=1` | 只在有效 scope 中忽略；回跳后可重新激活 |
| `ROW_REMOVED` | 由其他保留行严格证明冗余 | RPR 同向、RSR 蕴含、RUP 成功 | 保持证明依赖、可回溯 mask、拓扑/缓存更新 |
| `CONFLICT` | 当前真实节点公式不可满足 | `gap>U`；反向 RPR 上下界冲突 | 有合法证明→原冲突分析；否则安全当前分支计 0 回溯 |
| `SOLVED` | 当前完整分量可直接完成计数 | 所有剩余行已满足，剩 `f` 自由变量 | 返回正确的 `2^f` 或组件约定的因子，不重复计数 |

**必须严格区分**：

- `RUP_TEMP_CONFLICT`：`G∧¬C` 临时传播矛盾，变为 `ROW_REMOVED`，不转为主搜索 `CONFLICT`；
- `PROBE_ONE_SIDE_CONFLICT`：BICP 一侧临时矛盾，变为 `IMPLIED`；两侧都矛盾且被严格证明，才表明当前真实公式 `CONFLICT`；
- `CACHE_HIT`：缓存子系统计数已知，这是**搜索控制**结果，不是数学简化规则新状态；
- `BUDGET_EXHAUSTED` / `UNKNOWN`：仅说明可选规则停止，不是冲突、非冗余或证明完成；
- `STABLE`：Scheduler 没有未处理的**必要**传播、已提交 delta 已同步且可选工作完成/预算停止，是**循环退出条件**，不是每项规则的专有结果。

### 6.3 推荐接口：互斥终态 + 可并存的变化事件

```cpp
// 概念接口：以 Codex 当前实际结构为准，严禁为替换命名而重写成熟组件。
enum class TerminalStatus { Continue, Conflict, Solved };

struct SimplifyResult {
    TerminalStatus terminal = TerminalStatus::Continue;
    std::vector<ProvedImplication> implied;   // lit + valid reason/proof
    std::vector<RowDelta> committed_row_changes;
    std::vector<RowID> newly_inactive_rows;
    std::vector<ProvedRedundancy> proved_removed_rows;
    OptionalConflictProof conflict;
    bool mandatory_propagation_pending = false;
    bool topology_changed = false;
    bool optional_budget_exhausted = false;
    OptionalExactCount solved_count;
};
```

一轮可能同时发现多个 `ROW_CHANGED` 和 `IMPLIED`，不应强行只返回一个互斥 enum；但**真正 commit 前必须验证每项依赖**。优先处理 `Conflict` 终态（安全放弃当前节点），其后是已有正式 `IMPLIED` 的必要传播，然后处理尚未同步的结构变化，最后允许稳定分解。`Solved` 是另一终态，必须经过当前组件全部变量和因子的计数审计。

### 6.4 SOLVED 与计数 0/1/2^f 的关系

例如 `F:x+y>=1`，若当前 `x=1`，行已满足但 `y` 仍自由，那么剩余完整 MC 贡献 `2`，**不是 1**。如果在其他组件计数中已经纳入 `y` 的自由因子，就不能再次乘 2；要定义明确的 `FactorScope`/组件所有权。真正冲突时当前真实分支贡献 0，但仍应保留另一取值分支的计数机会。

---

## 7. 从技术返回结果到 PBMC 冲突学习、分解、缓存的完整调度协议

### 7.1 必须有且仅有一条正式传播路径

伪代码仅表示**控制语义**，真实实现继续沿用 PBMC `count_main()` 的显式 Decision/Component 状态机，不得重新发明一套递归模型计数求解器。

```cpp
// Conceptual pseudocode; names are not asserted to exist in the current repo.
while (hasSearchWork()) {
    const auto accounting_marker = beginUnaccountedTrailRange();

    while (true) {
        // The canonical propagation engine is RoundingSat.
        auto propagation = propagateUsingExistingPBMCPathToFixpoint();
        if (propagation.real_conflict) {
            handlePBMCConflictOrSafeBacktrack(propagation);
            break;
        }

        syncAssignmentToResidualComponentView();
        auto result = runThreeStageSimplifierWithoutDuplicateUP();

        if (result.terminal == Conflict) {
            handlePBMCConflictOrSafeBacktrack(result.conflict);
            break;
        }
        if (result.terminal == Solved) {
            settleExactMCComponentCountOnce(result.solved_count);
            break;
        }

        // Commit validated local changes, maintaining reversible state and
        // a coherent view for propagation, decomposition, and cache identity.
        commitValidatedChangesAndSynchronize(result);

        if (!result.implied.empty() || hasPendingMandatoryPropagation()) {
            enqueueProvedLiteralsWithoutNewDecisions(result.implied);
            continue; // RoundingSat UP must process them
        }
        if (hasPendingMandatoryRowConsistencyWork()) {
            continue;
        }
        // Optional high-cost work may stop because its shared budget expired.
        break;
    }

    if (nodeWasBacktrackedOrSolved()) continue;

    accountAllNewMCRelevantTrailEventsExactlyOnce(accounting_marker);
    finalizeReversibleResidualViewAndCurrentComponentScope();

    splitComponentsUsingEffectiveResidualFormula();
    lookupCacheOnlyWithVerifiedCompatibleResidualIdentity();
    branchUsingPBMCAndRoundingSatDecisionTrailIfNeeded();
}
```

**注意**：`commitValidatedChangesAndSynchronize` 与 enqueue 的前后细节必须依当前已实现 API 和 proof/reason 约束调整，不能因为伪代码先后位置不同而造成新赋值在组件镜像或行视图中丢失。`Solved/Conflict` 之前产生但已提交的增量 delta 必须按现有回溯/计数协议正确结算或撤销。

### 7.2 真实冲突如何回到 PBMC

- **Propagation 发现冲突**：沿原有 `analyzePBMC2 → ResolveWithoutLit →（满足条件时）bjResolve + attachConstraint` 的选择性学习/回跳机制，或分支记 0 并普通计数回溯。不能变成“每次冲突无条件学习约束”。
- **BRS/RPR/精确 GCD 等数学发现真实无解**：若已构造且校验 RoundingSat 可消费的冲突证明，接原协议；若只有对当前状态合法的严密无解结论，允许**当前分支计数为 0 的安全顺序回溯**，但不能凭空创建非顺序学习或越过受保护的组件层 `limlevel`。
- **BICP 临时 probe 冲突**：要先恢复 probe 状态，再将已严格证明的文字/真实公式 UNSAT 交给正式状态。两侧冲突需要合格的 case-split 证明，不能直接拿任意一侧临时冲突对象冒充当前冲突 Reason。
- **RUP 临时否定冲突**：目标 `ROW_REMOVED`，正式节点不因此返回 0。
- **LP 无精确证书**：`UNKNOWN`，不触发真实冲突、不提交模型集合变更。

### 7.3 回溯一致性与持久依赖

一次普通回溯或非顺序回跳都必须能撤销/维护：

```text
RoundingSat trail + levels + qhead + active Reason references
Residual overlay: row coefficients / gap / active-mask / row revisions
RPR signature index / Multi-row SC candidate generations
BICP probe-specific state (must not survive a completed probe)
Component/Decision stack + independent components
Cache entries or transient cache work objects + pollution cleanup
MC free-variable/count-factor ownership + any unaccounted-trail cursor
```

不能因为本轮只做 MC 就忽略组件账本。无权 MC 的 free-variable factor `2^f` 与分量求和/乘积仍然是最关键的计数正确性条件。

**证明依赖问题**：Multi-row SC 依赖的 helper 后续可以**在更强的独立证明下**删除，但不能形成 `C1` 强化依赖 `C2`、再删 `C2` 的唯一证明却依赖强化后的 `C1` 这种环状证明；事务逐条提交并保持可验证的保留前提。

### 7.4 RoundingSat 与 ComponentManager 的两套约束表示

基于历史源码分析：

- `rs::ConstrExp / CeSuper` 适于构造/推导/规范化；
- 已 attach 的 `rs::Constr` 带 watches、slack、Reason/allocator 生命周期；
- `ComponentManager::init()` 另冻结拷贝，并有自己的 `ClID`、occurrence 和 gap；
- `solver CRef`、`solver logical ID`、`ComponentManager CRef`、`Component ClID` 不应混用。

因此结构变更只在**通过审计的 residual overlay 或安全重建机制**内提交。尤其检查 `splitComponent()` 是否仍在读旧的冻结拓扑、在变系数后仍取旧的 gap/cache key。出现任意不一致应先关闭该结构规则并修复，**不能靠暂时关闭组件 cache 掩盖传播/拓扑错误**。

### 7.5 Cache：允许 bypass，但不能用不正确的键

原 PBMC cache 的关键语义是当前有效变量集合、冻结约束 ID 和各残余 gap。该键成立依赖于每个 ID 对应**不可变的完整文字/系数模板**。下列操作区分对待：

| 变更 | 旧 key 能否直接沿用？ | 最低要求 |
|---|---|---|
| 正式 trail 新赋值（不改模板） | 通常可，必须核对实际 gap 与自由变量范围 | 保持原有 ComponentManager 搜索契约 |
| 已赋值使行满足（按已有逻辑忽略） | 通常可 | 不把普通失活混入永久删除语义 |
| 仅临时计算 CS/GCD/CD 视图，但不改变求解公式 | 原 key 仍反映原公式 | dry-run 不擅自把只读视图当真源分解 |
| 真实系数/极性/RHS 改写 | **不可以只用旧 ID + gap** | 新 immutable template/full residual exact key，或经过测试的 Bypass |
| RSR/RUP 证明冗余并实际影响拓扑 | 旧 key 不可未经审计直接使用 | 与有效公式匹配的 active mask / identity / undo |
| 多行 SC 依赖局部 helper | 需要检查证明和作用域 | 不以单行模板相同替代依赖证明 |

哈希命中**必须完整精确比较 key**；64-bit hash 只是桶索引。根 `K*`、预算、候选排序、启发式评分是性能策略，不属于决定 residual model set 的公式键内容。用户现有 EDPLLSim 的按行规范化、内容哈希和模板分配经验可借鉴，**不得将 EDPLLSim 的整数变量域和 GCD floor 规则机械复制到 PBMC**。

---

## 8. Adaptive K：Codex 现在应重点完成的独立策略层

### 8.1 位置与前置条件

**Adaptive K 不生成数学推导、不决定某个冲突是否为真**。它只是针对同一功能族，在合法且可用的增强简化方法之间选择执行路径/预算。已经通过证明的基础规则不因 K 被关闭；若 K 选择了未经精确验证的 LP 路径，仍必须回退为不更改公式的安全方案。

建议新建或复用独立：

```text
AdaptiveKPolicy.h/.cc         # 根 K 及 stage selection，名称以当前实现为准
RootStructureSnapshot         # K 的原始 support/变量数，保证只捕获一次
AdaptiveKDecision             # stage, current_n, K*, requested path, actual path, fallback reason
AdaptiveKStats                # times, branch counts, budget/exactness gate outcomes
```

如果 Codex 已经建了这些类，**优先比较语义和测试**，不要为了匹配文件名而覆盖。

### 8.2 根只计算一次的公式（延续 EDPLLSim 既定口径）

根原始约束数 `m0`、原变量数 `n0`。每条原约束的**变量支持集** `S_i` 忽略正负文字极性差别，但必须正确合并重复/互补项、移除净零系数。对于两个约束：

$$
J_{ij}=\frac{|S_i\cap S_j|}{|S_i\cup S_j|},\quad
P=\frac{m_0(m_0-1)}{2}.
$$

$$
\boxed{
J_{\mathrm{reg}}=\frac{\sum_{i<j}J_{ij}}{P+1}
\qquad\text{and}\qquad
K^*=\operatorname{clip}_{[1,n_0]}
\left(\left\lfloor n_0(1-J_{\mathrm{reg}})+\frac12\right\rfloor\right).
}
$$

边界：`n0=0` 时 `K*=0`；`m0≤1` 时 `P=0`、`J_reg=0`，`n0>0` 则 `K*=n0`；两个空支持集形成的零并集需明确按 0 计（也可在根数学正确性处理后移除恒真/冲突空行，但**必须保持原 K 口径一致**）。

**采样口径强制说明**：

- K 的 root snapshot 应在**根 probing、已证明固定赋值、RPR/RIR 删除、等式拆分为两条 RoundingSat 约束之前**捕获，统计输入原始约束的支持集；同一个原等式计作**一条**；
- 为防止 `x` 与 `\bar x` 出现在同行导致 support 假增，应先做不会依赖当前解的变量项精确合并；
- 只允许根计算一次，之后搜索分支、回跳、子组件**复用同一个 K***，不重算任何新 Jaccard；
- 如果现有 PBMC 初始化顺序在捕获前已经修改/删除了原公式，Codex 应检查能否在 `PBInstance` 解析后、根预处理前保存 lightweight supports；不能偷换为 postProcess 后的约束数/等式双倍数而不做独立实验标注。

**可手算测例**：`n0=4`，三条支持集：

$$
S_1=\{x_1,x_2\},\quad
S_2=\{x_2,x_3\},\quad
S_3=\{x_2,x_4\}.
$$

每对 Jaccard 均为 `1/3`，`P=3`，因此：

$$
J_{\mathrm{reg}}=\frac{1/3+1/3+1/3}{3+1}=\frac14,
\qquad K^*=\left\lfloor4(1-1/4)+1/2\right\rfloor=3.
$$

根 `n=4` 与 `K*=3` 比较，可以选择 LP 增强候选；若 BRS/其他推理固定一个变量、当前分量 `n=3`，下一阶段就进入 Non-LP 候选。**K 始终为 3**。

### 8.3 在三个功能阶段使用同一个 K*，每次读取当前 n

| 阶段 | 无条件保留的基础功能 | 若当前 `n≤K*` | 若当前 `n>K*` 且有精确证书的 LP 已通过验证 |
|---|---|---|---|
| I Variable | BRS（原生 UP / 残余状态 / 单行 RIR） | 有预算的 BICP（AP+FLP） | 可选 SB-LP |
| II Coefficient | 当前 dirty 的 CS→GCD→CD（版本 A） | 有预算的 Pairwise Multi-row SC | 可选 SC-LP |
| III Constraint | 基础 RPR + 合理预算的 Generalized RSR；必要真冲突检查 | 有预算的 RUP | 可选 RIR-LP |

三阶段顺序和基础路径**始终固定**。选中的高级技术会产生新的正式赋值、行变化或冗余事件，因此在**下一阶段执行时**必须读取已经更新的当前 `n`。这也意味着同一次求解节点中，允许出现：Stage I 看到 `n>K`，变量固定后 Stage II 看到 `n≤K`。这个行为继承 EDPLLSim 的“根 K 固定，当前 N 动态比较”思路。

**不建议把 K 写成**：`if(n>K) skip all simplification`。这会误伤必要 UP、合法冲突检测和廉价基础规范化。

### 8.4 最容易做错的情况：LP 不可用时如何解释 K？

如果已经实现但未提供精确可验证证书的 SB-LP/SC-LP/RIR-LP，**不能在 `n>K` 时真正调用它们来固定/删行/改系数**。要显式定义并记录 fallback：

```text
A: Path NonLP              # LP unsupported/unverified → 保守仍尝试有预算的非 LP
B: Path SkipOptional       # LP unsupported/unverified → 不执行该族的可选增强
C: Path DryRunLP           # 仅记录浮点 LP 结果/成本，禁止 commit
```

这些都是**合法的研究配置**，但不能把 A/B/C 的效果直接报告为“严格 LP/Non-LP Adaptive K 切换收益”。没有经过证书验证的 LP 不是真实的精确计数简化方法。

建议第一轮论文消融独立列出：`Always Non-LP`、`Always exact LP`（仅证明门槛通过后）、`Fixed K`、`Adaptive K`、`K-gated Non-LP budget`。最后一项是不同策略，不要混为一谈。

### 8.5 自适应 K + 工作量预算的正确关系

K 决定优先执行哪类**可选增强**；预算决定该类候选最多尝试多少工作；二者都不能修改数学证明标准。例：

- BICP 限制 `probe variables`、`propagation visits`、`root/instance work cap`；
- Multi-row SC 限制 `Top-Q`、候选有向 pair 数、每对精确比例数和 touched nnz；
- Generalized RSR 限制有向目标/辅助 pair 和多比例；
- RUP 限制目标行数量、临时 UP 工作和总试探开销；
- LP 限制求解次数、bitwidth、证书检查开销。

预算达到上限时，只停止新启动的**可选推理**；已经产生的正式强制赋值必须传播到不动点，已提交行变化必须完成索引、Reason、Undo 和缓存状态同步。`budget_exhausted` 不是 `CONFLICT`，也不能声称每种高成本规则已数学不动点。

### 8.6 Adaptive K 最低正确性测试

| 测例 | 期望 |
|---|---|
| `n0=0` | `K*=0`，无除零/越界 |
| `m0=0` 或 `m0=1`，`n0>0` | `K*=n0`；无 pair |
| 上述 `n0=4,m0=3` Jaccard 示例 | `Jreg=1/4`、`K*=3` |
| 仅两条相同 support、`n0=4` | `J=1`、`P=1`、`Jreg=1/2`、`K*=2` |
| 两条 support 完全不交 | `Jreg=0`、`K*=n0` |
| 同一原等式展开为两半 | `m0` 按原输入计 1，K 不受解析器重复拆分影响 |
| 根 probe 固定变量 | `K*` 不变；阶段 `current_n` 可变 |
| 深层回溯、分解、cache hit | `K*` 不重新计算；`current_n` 读取当前活跃分量变量数 |
| 仅改变 K/预算（规则数学实现不变） | 全部 MC 计数恒与 baseline / brute-force 一致 |
| LP 证书缺失或数值不确定 | 必须拒绝 LP 提交，保守 fallback |

**数值类型**：Jaccard/评分是性能策略，可使用稳定的浮点/有理实现，但边界四舍五入要确定性、可复现；任何近似 Jaccard 都不能进入约束真实性判断。若计算所有 pair 的开销过高，允许明确记录“预算不足使用固定 K/关闭 K”，不可静默把采样值冒充原定全 pair 公式。

---

## 9. 最终操作顺序：针对已实现代码的「只改必要部分」清单

**步骤 A：冻结现状与建立对照**

- 标记当前 commit，保存所有原有规则的代码、开关、统计与测试日志；`--simplify=off`（仅示例）作为旧功能基线。
- 输出当前模式门：只允许无权完整 MC 进入新递归模块；其他模式不在本研究中修改、不新加对应测试方案。
- 先记录当前 Adaptive K 已写到哪里，不重新实施上一个指南的全部 Gate。

**步骤 B：审计 BRS 是否多做了一套 UP/RV/RIR**

- 找 `runPropagationWithoutLearnt`、BRS/BasicCheck、RIR/IndividualRow、`syncAssign`、已有 row dirty queue；画出真实调用关系。
- 若已是一条传播+一次行状态维护，**不改算法**，只统一模块命名和说明；若重复全行扫描/重复 UP/物理改写 attach 行，提交独立最小修复。
- 统计 `propagation_calls`、`forced_literals`、`brs_row_scans`，验证同一强制文字不被重复计为多个算法的成功。

**步骤 C：审计根 normalization 与递归 CS/GCD/CD 是否重复**

- 查 parser equality split、`ConstrExp::postProcess`、学习约束构造时的调用、递归残余行版本。
- 在根没有变更的约束上验证不会无谓第二次 CS/GCD/CD；仅 dirty 或恢复后确实不同的行才执行。
- Equality-GCD 根前检查属于独立小增强，有开关并测试后才进入；**不得趁 Adaptive K 开发重写整个旧预处理器**。

**步骤 D：审计 Stage III 的精确证明与排序哈希**

- RPR 规范签名能否区分同向/反向及大小界，是否只按 hash 判平行，是否误修改 solver 的行 ID/顺序？
- RSR 任意系数/相反极性必须有差值最小界；检查所有删行是否带有效证明和局部可回溯性。
- RUP 测试前提**真的不包含目标行**，临时 assumption/conflict 不污染主 trail；检查 learnt dependence 自证。

**步骤 E：审计 Multi-row SC 及缓存语义**

- 是否使用 Occurrence List，而不是不受控 `for i for j` 全量二重循环？候选是否限 `Top-Q`，扫描费是否计入预算？
- 是否将多个系数在同一旧证明快照下批量缩紧？若是，必须改为逐项 commit/重验证，或提供联合证明。
- 是否因变系数仍使用旧 ClID+gap 而造成伪 cache hit？`cache off` 模式是否是真实 bypass 且组件栈仍完整？
- 是否在 helper 失活/删除后仍保留错误的多行证明依赖？

**步骤 F：单独完成 Adaptive K**

- 根支持集捕获与展开前等式口径、`J_reg` shrinkage、只计算一次；
- `n_current` 按当前分量、当前阶段读取；切换只作用于 optional techniques；
- LP 证书门槛和 fallback 日志齐全；禁用 K 时所有新规则行为/计数与以前的固定策略一致。

**步骤 G：统一 MC 回归后才调性能**

- 执行第 10 节的固定反例和随机穷举；
- 尤其检查 `BRS-only`、`BICP-only`、`CS/GCD/CD-only`、`SC-only`、`RPR-only`、`RSR-only`、`RUP-only`、`all-on`、`all-on+K`；
- 使用同一基线输入、同一 timeout/memory/启发式/cache mode 对比，避免“别的开关变化”污染消融。

### 9.1 哪些事本轮明确**不要**做

- 不因为 BRS 新命名就删除已经被其他模块依赖的 `BasicCheckRule.cc`、`IndividualRowRule.cc`；允许小型 wrapper/alias。
- 不为每个等式再实现单独的 `= / <=` 分支递归算法；现有 parser 已拆分则只做统一内部行规则。
- 不复制 EDPLLSim 物理矩阵 RV 到 RoundingSat 的已 attach `Constr`。
- 不对所有递归节点、所有未变行无预算重做 CS/GCD/CD。
- 不把 K 作为关闭原生 UP、BRS/必要冲突检查的开关。
- 不混入新的变量消元、WMC/WPMC/PMC、d-DNNF 制作或 VCIS/TD 重写项目。
- 不把 LP 浮点极值、Jaccard 接近度、hash 相同、probe UNKNOWN 当作逻辑证明。

---

## 10. 测试矩阵：老师要数学依据，Codex 要可复现精确证据

### 10.1 固定反例（完整 MC；至少覆盖以下 18 类）

| ID | 测例 / 条件 | 主要核验点 | 正确数学结论 |
|---|---|---|---|
| T01 | `5x+2y+z>=4` | BRS 原生 UP，不需要物理 RV | 强制 `x=1`；进一步 RIR 判真 |
| T02 | `2x+3y>=6` | 单行不可行 | 当前真冲突，Count=0 |
| T03 | `2x+3y>=0` | BRS 恒真/自由变量 | 若 x,y 是完整计数域，Count=4 |
| T04 | `5x+2y=2` | 等式上下两个方向 | 唯一模型 `(0,1)`，Count=1；不能对原等式直接 saturation |
| T05 | `2x+4y=3` | Equality-GCD 不整除 | Count=0 |
| T06 | `2x+2y+2z=4` | 等式可整除 | 恰有 2 个变量为真，Count=3 |
| T07 | `3x+3y+2z>=5` | CD 判据 | 等价 `x+y+z>=2`，Count=4 |
| T08 | `3x+3y+2z=5` | CD 不得错误转 exactly-2 | Count=2 |
| T09 | `7x+5y+2z>=7`，当前 `z=1` | 残余 CS/GCD/CD | 条件式 Count=3；残余等价 `x+y>=1` |
| T10 | `8x+3y+2z>=5`, `y+z>=1` | Pairwise SC | 在保留第二行时 x 系数可 `8→3`，Count=4 |
| T11 | `5x+5y+5z>=6`, `x+y+z>=2` | SC 多项并行提交风险 | 原 Count=4；错误同时改 1 后 Count=0 |
| T12 | `x+y+z>=2`, `barx+bary+barz>=2` | RPR 反向平行 | Count=0 |
| T13 | `x+y+z>=2`, `barx+bary+barz>=1` | RPR 反向形成等式 | 恰好 2 真，Count=3 |
| T14 | `4x+6y>=5`, `2x+3y>=3` | RPR GCD / 同向重复 | 两行等价，仅保留一行 |
| T15 | `3x+2y>=3`, `4x+3y+z>=3` | Generalized RSR | 第一行蕴含第二行，Count=4 |
| T16 | `3x+2y>=3`, `x+y>=2` | Generalized RSR 反例 | `x=1,y=0` 是不可误删的反例 |
| T17 | `x+y>=1`, `barx+z>=1`, `y+z>=1` | RUP 删除目标第三行 | 目标冗余，删除前后 Count=4 |
| T18 | `x+y>=1`, `x+z>=1`, `y+z<=1` | BICP FLP | 临时 x=0 冲突，正式推导 x=1；Count=3 |

表中 `barx` 等是便于阅读的**数学文字占位符**，导出真正 OPB 时 Codex 必须使用当前 parser 支持的 `~x1` 等语法；不得直接把本表非标准缩写当成已验证 OPB 文件。

### 10.2 每项结构规则都要验证“完整模型集合”，不只是最终 Count

对于测试变量 `V`，枚举所有 `2^{|V|}` 个原始 Boolean 赋值。令 `F_before` 和 `F_after` 是**相同当前作用域、相同已知赋值条件下**的系统，要求：

$$
\forall\sigma\in\{0,1\}^{V},\quad
\mathbf 1[F_{\mathrm{before}}(\sigma)]
=\mathbf 1[F_{\mathrm{after}}(\sigma)].
$$

这比 `Count(F_before)==Count(F_after)` 更强，也能排除两个错误系统“碰巧模型数相同”的情况。对于新推断固定文字，必须比较 `F` 与 `F∧ℓ` 是否同模型集合；对于局部残余改写须加上合法的当前决策前缀；对于组件计数，独立核对子分量变量集合与自由变量归属。

建议 `n≤14` 的随机 OPB 用独立 oracle 做**赋值集合差分 + 总模型数差分**；失败立即保存种子、最小输入、当前 trail、发生变化的 row/proof、cache mode、K 和是否处于深层回跳。不要把 PBMC 自己的传播/简化器作为唯一 oracle。

### 10.3 RoundingSat、冲突、回跳与缓存专项

- 同一个 `IMPLIED` 不可通过 `decide()` 造成新分支层；非根 Reason 必须可用于后续 PB conflict resolution。
- `RUP` 临时证明 C 删除：当前真实节点不能直接记 0，也不能让临时状态存活到下一搜索节点。
- `BICP` 临时试探两侧：`trail/qhead/Reason/overlay` 完全恢复，预算耗尽 UNKNOWN 不推出假结论。
- RPR 反向冲突需要安全的当前节点冲突证明；没有 PB Reason 时不许虚构 `analyzePBMC2` 可消解的对象。
- `RPR/RSR/SC` 改写后，RoundingSat/ComponentManager/cache 一致；修改已附着约束必须由验证过的重建协议处理。
- 反向平行行重新排序、哈希故意碰撞、相同 supports 不同 coefficients、反极性、巨大系数/negative RHS 的精确比较。
- `SC` 改变辅助行后，未 dirty 的目标行被必要地重新唤醒；回跳后 `PairRevisionKey` 不误复用另一分支的 stale 结果。
- CacheBypass 不损害组件栈、分解乘法、互斥分支求和；重新开启 residual-aware cache 时 Count 仍一致。
- 非顺序 backjump、普通 backtrack、多个层级 Undo、缓存污染清理和末端计数结算至少各有独立例子。

### 10.4 K 消融与统计：只看完整 MC

至少对比（在同一测试集、同一旧根预处理、同一启发式和 cache 合法模式下）：

```text
A0  PBMC baseline (new inprocessing disabled)
A1  BRS/BICP + three-stage simplification, K disabled
A2  same rules, fixed K (with actual branch selection specified)
A3  same rules, root adaptive K
A4  optional: always Non-LP
A5  optional: verified LP (only if exact certificate available)
A6  optional: K-gated Non-LP budget, explicitly not the same as LP switching
```

**每组应记录**：

```text
instances_solved_correctly
exact_count_mismatches               # 必须为 0
run_time / preprocessing_time / search_time
peak_memory
search_nodes / branch_nodes
component_decompositions / component_count
cache_lookups / hits / inserts / bypasses
BRS: row_scans / forced_literals / inactive_rows / real_conflicts
BICP: probes_0 / probes_1 / shared_implications / failed_literals / work / UNKNOWN
CS/GCD/CD: dirty_scans / actual_changed_rows / nnz_delta / reprocess_skips
Multi-row SC: candidate_occ_scans / proposed_pairs / exact_pairs / successful_single_coefficient_rewrites
RPR: canonicalizations / hash_bucket_checks / exact_signature_comparisons / same_direction_drops / opposite_conflicts
RSR: candidate_pairs / ratios / proven_entailments / failed_to_prove
RUP: attempts / temporary_UP_conflicts / rows_removed / UNKNOWN
K: root_compute_calls / K_star / J_reg / per-stage n_before / n_after / chosen_path / actual_path / fallback_reason
budget_exhaustions / proof_rejections / undo_events / trace_mismatches
```

“减小了系数”不能自动当作“增加了分解”；两者要用独立统计验证。如果非 LP/LP 两条路径开销或结果差异，报告成功推断数、删行数、变更数、分解收益、额外开销与求解实例数，而不只比 `K` 的数值。

### 10.5 数学证明与源码对应检查表（代码审查时逐项填写）

| 规则 | 数学证明形式 | 对应源码必须定位到 | 失败时 |
|---|---|---|---|
| BRS | `gap≤0`, `U<gap`, `a>slack` | native UP + residual state + row status | 不执行重复扫描/伪 reason |
| BICP | 两侧 UP + 公共蕴含/failed literal | ProbeEngine state and rollback | UNKNOWN、不提交 |
| CS | 单行 `a→min(a,gap)` 等价 | residual row normalization | 不用未拆等式直接截断 |
| GCD | 整数除法 + ceil；等式 GCD 整除 | exact integer normalizer | 阻止数值不确定改写 |
| CD | 最大 `q-1` 与最小 `q` 两个界 | cardinality detector | 不识别则保留原行 |
| Multi-row SC | `G⊨R≥L` 的系统等价 | paired proof, proposal, commit, dependency | 证明缺失拒绝 |
| RPR | 同向最强 bound/反向区间 | primitive coefficient signature, bounds | hash 碰撞必须精确比较 |
| Generalized RSR | `min(qLj-pLi)≥qkj-pki` | exact affine lower bound | 检测失败保留目标 |
| RUP | `(F\{C})∧¬C→UP ⊥` | isolated proof context (exclude C) | UNKNOWN、保留目标 |
| LP 规则 | exact certifies Boolean-valid bound | proof checker / no FP rounding | 没证书只 dry-run |
| Adaptive K | 一次 root snapshot Jaccard shrinkage | policy + explicit stage decision | 安全回退，Count 不变 |

---

## 11. 给老师与师兄的统一汇报口径（可直接整理成 PPT）

**一、整体定位**：我们的目标是完整无权精确 PB 模型计数。PBMC 负责模型计数、变量分支、组件分解和缓存；RoundingSat 是**整个搜索期间在线**的 PB 推理引擎，负责约束初始化规范化、原生传播、Reason、冲突分析和回跳。新增三阶段框架放在 **RoundingSat 原生传播之后、ComponentManager 分解与缓存之前**；产生正式赋值后再调用原生传播，产生真实冲突后进入原 PBMC 计数安全的冲突/回跳协议。

**二、变量简化**：BRS（Basic Row Simplification）统一调用/复用已有 UP、逻辑 RV 和单行恒真/冲突检查（BasicCheck/RIR），不重写一套物理删列/UP；BICP 把 AP 的公共蕴含和 FLP 的失败假设共享一次双向传播，并采用可回滚探测和预算。BICP 名称是项目模块名称，不声称仅凭“AP+FLP”构成已验证的原创算法。

**三、系数简化**：输入时 RoundingSat 已有 CS/GCD/Cardinality Detection，递归版的作用是在变量固定后的**新 gap** 与 dirty residual 行上再次等价规范化；Multi-row SC 进一步利用其他保留约束提供活动下界，严格保持**整个系统**的模型集合。候选用变量—约束二部图的 Occurrence List、Top-Q 和预算限制筛选；证书不足绝不改写。

**四、约束简化**：RPR 对按变量/系数规范化签名的行进行哈希分组；同向保留更强 bound、反向形成同一表达式的上下界并检查矛盾；Generalized RSR 使用严格的线性差值下界证明不同系数行之间的蕴含；RUP 通过**其他保留约束与目标否定传播冲突**证明目标行冗余。临时证明冲突不是当前节点冲突。

**五、等式与规范化**：原等式先保留整数整除检查机会，再转为两条方向一致的 `>=` 内部不等式。搜索中的简化算法对统一不等式内核运行即可，但任何一个原等式方向都不能无证明丢弃；计数要对全部原始布尔变量保持模型集合不变。

**六、Adaptive K**：先在根对**原输入结构**只计算一次 shrinkage-Jaccard 的 `K*`，整个搜索中保持不变。每个功能阶段以当前剩余变量数 `n` 比较同一 K，选择可选的 Non-LP/已验证 LP 增强路径；BRS、RoundingSat UP 和必要的精确性维护永远不因 K 停止。LP 未经精确核验时只 dry-run 或使用明示 fallback，不得因此损害精确计数。

---

## 12. 直接复制给 Codex 的执行指令（本轮只做增量修订）

> 我已按照先前的 `PBMC_Recursive_Simplification_Codex_Implementation_Guide_v1.0_CN.md` 推进 PBMC 的三阶段简化实现，目前已到 Adaptive K 开发阶段。现新增 `PBMC_Codex_补充修订指南_数学规则_递归框架_AdaptiveK_v3.1_CN.md`，它是**补充修改合同**，不是要求你重做之前每个 Gate。请先读完整文件，再检查我当前工作分支的真实代码、已做的规则、测试与配置。不要覆盖当前未提交改动，不要自动批量删除/重写已实现的 `.h/.cc`。
>
> 首先提交 `revision_v3_1_code_delta.md`：逐项列出 BRS 合并是否已有、UP/RV/RIR 是否重复、RoundingSat 是否始终是唯一正式传播路径、等式是否展开及 root `postProcess` 的调用、递归 CS/GCD/CD 是否只处理 dirty 行、RPR 有无按精确规范签名支持同向和反向、Multi-row SC 是否正确使用 occurrence/Top-Q/依赖与 undo、RUP 是否排除目标行、CacheBypass/新 key 是否正确、返回事件是否与回跳一致，以及 Adaptive K 当前已实现到哪里。每项都附真实文件/函数与测试依据，区分“未发现”与“已证明正确”。
>
> 数学上仅针对**无权、非投影的完整精确模型计数 MC**；本次不要实现、修复、验证新增 WMC/WPMC/PMC 路径，其他计数模式必须安全禁用新增简化模块。先修会影响 exactness 的最小问题，再在独立提交完成根计算一次的 K*：原约束 supports、Jaccard、P/(P+1) shrinkage、固定 K、三个阶段当前 n 动态比较、optional Non-LP/精确 LP 分支和明确预算/fallback；不要让 K 跳过原生 UP 或 BRS。LP 没有精确证书时禁止提交变换。
>
> **一次只改一类问题，保留原规则开关和可回滚提交**。每次提交执行小实例完整模型集合 oracle、完整 MC 精确计数、冲突/回跳、缓存安全、等式双方向、Multi-row SC 依赖和 K 行为测试；有任何 count mismatch，停止性能实验、留下最小反例、回退或修正。最后生成导师汇报短稿和完整验收报告，明确哪些变化真实落地、哪些仍是候选设计。不要把本指南的伪代码视作当前仓库已有 API。

---

## 13. 文件检查、来源和明确未验证事项

本补充文档直接基于同一项目下的以下 Markdown 源文件：

1. `PBMC_简化技术_理论证明_等式不等式_冲突学习与递归实施_导师汇报版_v2.md`：规则公式、不等式与等式案例、RUP/RSR/SC、冲突与 Reason、导师汇报结构。
2. `PBMC_Final_Simplification_Framework_v3.0_CN.md`：已确认的三功能阶段、版本 A、Jaccard shrinkage、预算和缓存语义。
3. `PBMC_Recursive_Simplification_Codex_Implementation_Guide_v1.0_CN.md`：已交付 Codex 的各 Gate、独立 `.h/.cc`、CacheBypass/overlay/Reason/回跳协议。
4. `PBMC_Pairwise_MultiRow_SC_Codex_Guide_v1.0_CN.md`：双行系数强化的系统等价证明、共享求界、候选索引与逐项改写。
5. `PBMC_CODE_ARCHITECTURE_AND_EXTENSION_GUIDE_CN(1).md` 与 `PBMC_SIMPLIFICATION_TECHNIQUES_INTEGRATION_GUIDE_CN(1).md`：历史提交 `08eb389` 的 PBMC/RoundingSat/ComponentManager 调用与生命周期指南。
6. `EDPLLSim_to_PBMC_Simplification_Guide(1).md`：EDPLLSim 原技术与 PB 特化，不等同于当前 PBMC 源码已实现状态。

**不能仅凭文档断言的事项**：当前 Codex 分支是否实际完成每项数学规则；哪个规则已可生产性启用；LP 证书是否已通过；现有 RPR 是否已经支持反向平行；cache V2 是否已部署；Adaptive K 当前 root snapshot 时点；迄今跑了哪些数据集、性能提高多少。这些都必须从当前代码和日志中核实。本文不会伪造编译结果、算法消融成绩或执行状态。


### 本文档生成时的独立验证（不等于 PBMC 当前仓库验收）

- 文档采用单独成行的 `$$` 展示公式，检查了全部公式块成对闭合，数学块内无 `#` 或 `\\#` 字符；避免旧版的 “macro parameter character # in math” 解析错误。
- 已使用 `pandoc --from markdown+tex_math_dollars --to html5 --mathjax` 完成 Markdown→HTML 的基础解析检查。
- 已用独立 Python 小规模布尔穷举核对 T02～T18 中涉及明确计数的代表性测例（包括 Multi-row SC 改写前后和多项错误同时缩紧反例）；数字一致。
- Cardinality Detection 的两个系数和判据，对 `1≤t≤4`、每个正系数 `1..5`、全部相关 RHS、`q` 进行了穷举规则等价检查。
- **没有对 Codex 当前源码执行构建、单项规则验证、LP 证书核验或真实 PBMC 性能实验**。这部分由 Codex 在当前工作分支上完成。
