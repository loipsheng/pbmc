# PBMC 递归简化模块：Codex 分阶段编码、验收与缓存迁移实施指南（v1.2，持续更新）

> **2026-12-15 单一交付构建记录**：见 **17.22**。GLPK 为必要依赖，当前 Makefile 和运行路径见[项目 README](../README.md)，LP 与非 LP 仍在同一个 `Simplifier::run()` 中，仅用 `-ablation` 消融。取消独立 LP 构建入口和无 GLPK 生产变体；历史章节中的双构建路径及结果保留作历史记录，不是当前使用方法。SC 的 occurrence 超图候选定位和按残余 Jaccard 排序已实现，没有 Top-8 截断。

> **2026-12-15 框架审查与去冗余**：第 **17.21** 记录本轮真实顺序、LP 临时精确求解器内存泄漏修复、SC 辅助行筛选修复与 BICP 快照复用。没有重排技术、修改消融编号或恢复预算；Reason/等式/Undo/cache 契约不变。该节同时记录尚未优化的热点，不把一次源码审查称为所有输入上的完整正确性证明。

> **2026-12-14 GLPK 迁移检查**：已核对固定变量边界问题，见 **17.20**。PBMC 当前先消元已赋值变量、更新 residual RHS，GLPK 输入列均为未赋值变量的 `[0,1]`，没有固定列原地更新路径；不把 EDPLLSim 的固定列修复机械套到这里。共享优化入口新增 `GLP_EBOUND` 显式模型错误检查，不能再静默当作 unknown 或 UNSAT；原整数优化、精确复核、Reason/cache 协议不变。

> **2026-12-11 最新合同（优先于下列历史记录）**：普通精确 MC 默认启用所有可用技术，技术启停只用 `-ablation`；总开关和独立 LP 模式均已移除。按用户最新要求，全部简化及 RootK 的候选/work/变量/局部时间等预算也已删除，当前完整扫描范围和复杂度见 **17.19**；17.18 为上一轮有预算接口的历史记录。数值、精确证明、Reason/Undo/等式/cache 安全检查保留，work 仅统计，不控制停止。实际源码为 `src/`，归档不参与构建且不更新；K 仍只有根统计，未启用阶段选路。

> **2026-12-02 修订入口**：本 v1.2 合并用户 v3.1 草稿与实际实现审查。第 17 节为当前增量合同，若与前文历史设计/记录冲突，以第 17 节为准。cache 已迁移；SC incidence/Top-Q、节点预算、normalization dirty 已完成。BasicCheck 与 RIR 已正式合并为一个 `brs()`、一个消融编号，见 17.10；17.8 是合并前的历史记录。消融随技术合并调整，不保留旧编号兼容层；本轮以前的数字命令须按 17.10 迁移。组件局部简化冲突入口及反向 RPR 已接入，见 17.11/17.12；原生重启/附着缺陷见 17.13 的修复。根输入特征采集见 17.14，LP 分项 CPU 计时见 17.15，LP 参考模式/配对测量及 SC-LP 提前停止修复见 17.16；根 Jaccard/K 诊断见 17.17，阶段自动选路尚未启用。默认候选/LP 限额仍保留，它们只是待实验的工程截断，不是最终技术定义或已证明的最优配置。第 18 节持续记录用户关注点与待决策事项，供后续整理回顾。

> **用途**：本文件既是源码审计后的可执行开发计划，也是后续唯一的持续进度记录。每次开始工作前先重新查看本指南；每完成一个简化技术或基础设施模块，立即在本文件记录真实接口、实现范围、测试结果、限制和下一停止点。后续不再创建独立伪代码文档，也不设置“先写伪代码、等待审批”的 P 关。
>
> **审计基线**：`819fd7e`，初审日期 2026-11-24，BICP/Equality/Cardinality 与 EDPLLSim component cache 补充审计日期 2026-11-25。本文的调用点、缓存行为和回跳协议已与真实源码核对；行号仅用于该基线，后续优先按函数名定位。所有“建议新增”的接口仍是下一关设计，不是现有 API。
>
> **用户已经确定的设计**：只实现普通无权精确模型计数 **MC**，不为 PMC/WMC/WPMC 开发新简化逻辑；暂不改根预处理算法；新简化位于冲突学习生效后的下一次无冲突传播与分解之间；所有简化技术统一放入 `core/simplify.h` 与 `core/simplify.cc`，沿用 PBMC/RoundingSat 的公共数据结构，不为每条规则拆文件或重复造容器；AP 与 FLP 合并为 **BICP（Bidirectional Implication and Conflict Probing）**；所有规则强制 Equality-aware；Equality-specific Simplification 作为独立增强方向。开发顺序固定为**变量简化完成 → Cache Bypass → 参考 EDPLLSim 完成 residual component cache → 系数简化 → 约束简化**；系数阶段采用 **CS（单行系数饱和）→ GCD → RoundingSat Cardinality normalization → Multi-row SC**，后期再加入经精确复核的 **SC-LP**；先完成并验证各技术，最后才添加 Adaptive K。这里“先完成 cache”是开发关卡顺序，运行时 cache lookup 仍在分量分解之后。
>
> **v1.1 的重要限制**：新框架只允许普通 MC（当前 `-mode=0`）且关闭 d-DNNF；`-mode=1/2/3` 全部拒绝进入新简化框架。PMC/WMC/WPMC 的既有测试只保留在审计记录中，不属于实施范围。0B/0E 的 Release 与 ASan/UBSan 基线已经通过；`-simp-cache=bypass` 已作为整次运行不 lookup/store 的安全无复用 oracle，Legacy 不是结构改写模式。

> **2026-11-27 历史基线**：Basic/BICP、residual cache、CS/GCD/Cardinality、Pairwise SC、RIR/RPR/RSR/RUP 和 SB-LP/SC-LP/RIR-LP 均已完成各自回归；默认 Release 30/30，GLPK Release 与 ASan+UBSan 各 36/36。GLPK 可由仓库内归档安装到 `.deps`；Equality-specific 保持 NOT IMPLEMENTED。2026-12-01 的当前进度、审查边界与下一模块见第 17 节。

---

## 0. Codex 的执行合同（必须逐条执行）

1. **当前停止点以上方持续状态为准**。正文中的早期 Gate 结论只保留为历史设计背景；继续开发时先核对真实代码和本文件顶部状态，不按已经过期的 P/I 停止点回退。
2. **不修改旧 PBInstance 根预处理算法**。保留硬编码的 `simplifyRenumberedConstraint()`、输入解析和现有 `postProcess()` 行为；发现的根层问题先建基线测试、单独排期，不混入递归简化规则。
3. **统一文件，规则可独立开关**。所有简化规则的声明、结果类型和最小共享状态放在 `core/simplify.h`，实现放在 `core/simplify.cc`；规则以 `Simplifier` 的短方法区分并独立消融，不再建立 `Basic.h`、`SC.h`、`Rir.h` 等规则文件，也不为每个概念建立抽象类、adapter 或重复容器。每个技术的实现定义前和 `run()` 对应调用处均保留短标签（如 `// BICP`、`// SC-LP`），公共辅助函数不标成独立技术。优先复用 `CeSuper/ConstrExp`、trail、Component/Decision、现有 occurrence 和精确整数类型。
4. **一次只做一个可验收版本**。单项变更包含规则、短开关、最小测试、计数差分和必要统计；失败时只修该项。完成后把接口、测试、限制和下一步同步回本指南，不再另写伪代码文档。
5. **仅以消融控制技术**。普通精确 MC 默认启用已实现且后端可用的技术，单横线 `-ablation` 列出关闭项；空列表全开，全部编号全关。没有框架总开关或独立 LP 运行模式。GLPK 是构建依赖，没编译时 LP 不可用；不把未执行报告为执行成功。
6. **当前 K 只有根统计，尚未启用阶段选路**。保持三个阶段固定先后顺序，技术只用 ablation；按用户最新要求不设规则局部预算或候选截断。后续独立阶段才引入 K 选择，不改变数学规则。
7. **所有新增递归改写必须守住普通 MC 语义**。本计划只验收完整布尔赋值的无权精确模型数；`-inprocess` 对 PMC/WMC/WPMC 和 d-DNNF 明确拒绝，不能静默运行未实现组合。以后删除 projected/weighted 代码应作为独立清理任务，不与规则实现混做。
8. **禁用不可靠的浮点推断**。涉及系数、gap、逻辑蕴含的判断使用精确整数/有理运算；LP 结果在无可核验的精确证书前只能做候选，不能据此删行、固定变量或替换系数。
9. **不直接原地修改已 attach 的 `rs::Constr`**。真正的残余结构改写必须通过 detached row 与最小可回溯 overlay，或经过证明的重建方案；同步 solver、ComponentManager、reason、缓存和 undo 后才能影响分解。
10. **源码事实优先**。行号变化时按函数名重新定位；`rs::CRef`、`Constr::id`、ComponentManager allocator reference 和本地 `ClID` 不得混用。
11. **未通过关卡，禁止进入下一关**。每关记录：变更文件、数学正确性说明、测试日志、计数对照、性能统计、已知限制、当前开关/缓存模式以及是否通过；这些内容统一更新到本指南的进度记录中。
12. **禁止一次性重写求解器或公共数据结构**。维护可回退、可 bisect 的改动；公共结构只做经测试证明必要的最小修改。当前生产源码为 `src/`，不覆盖用户其他改动；`archive/upstream-overlays/` 为历史材料，不再修改以冒充生产镜像。
13. **不再设置伪代码关**。实现前仍须在本指南和真实源码中核对数学契约、状态恢复、Reason、Equality、cache/overlay、预算与测试，但核对后直接实现当前单一模块；若实现迫使数学条件或恢复协议发生变化，先更新本指南中的对应设计说明，再继续编码。
14. **Equality-aware 是每项规则的准入条件**。输入 `>=`、`<=`、`=` 必须保持完全相同的模型集合；`<=` 先精确规范为 `>=`，`=` 作为两个方向组成的同一 EqualityGroup 管理。任何方向缺失、配对身份丢失或不能事务恢复时，该规则只能 no-change。
15. **Residual component cache 是 CS/SC 前置基础设施**。变量阶段验收后，先完成 Cache Bypass，再完成 EDPLLSim 风格的 canonical residual key、精确判等、行模板生命周期、淘汰、回跳 ownership 和 EqualityGroup identity；全部通过后才能开始 CS，更不能提前进入 Multi-row SC。后续规则只向已经验收的 residual view 发布新 row version，不得为每项技术另造缓存。

### 0.1 资料阅读顺序（Codex 第一次必须通读）

1. `paper/PBMC_Recursive_Simplification_Codex_Implementation_Guide_v1.1_CN.md`（本文件）；
2. `docs/inprocessing/00_code_audit.md`（Prompt 0 的事实基线）；
3. `PBMC_CURRENT_ARCHITECTURE_CN.md`；
4. `PBMC_CODE.md`；
5. `PBMC_SIMPLIFICATION.md`；
6. `PBMC_FILE_AND_DIRECTORY_GUIDE_CN.md`；
7. `AAAI_EDPLLSim/src/cache.h` 与 `cache.cc`，必须完整阅读其 canonical key、probe-only lookup、模板引用计数、完整字节判等、插入年龄和淘汰实现；
8. `AAAI_EDPLLSim/src/solver.cc:count()` 与 `src/linear_constraint.cc:insertCache/findCache/initializeCacheForInstance()`，核对 lookup/store 顺序、admission、单实例生命周期和统计；
9. `AAAI_EDPLLSim/EDPLLSim_Cache_AdaptiveK_to_PBMC_Guide.md`，用于交叉核对 identity/full-compare/生命周期原则，不能代替真实源码；
10. `paper/PBMC_Pairwise_MultiRow_SC_Codex_Guide_v1.0_CN.md`，用于核对两行 Multi-row SC 的数学定理、候选界、批量提交反例与测试；
11. `AAAI_EDPLLSim/src/linear_constraint.cc`、`.h`、`Makefile`、`build_utils.sh` 和 `tests/rir_lp/rir_lp_test.cc`，用于核对方法集中于同一 `LinearConstraint` 实现、单行系数强化、SB-LP、RIR-LP 与 GLPK 接入；
12. 真实源码：`core/Main.cc`、`Instance.*`、`Counter.*`、`Component*`、`roundingsat/`、构建文件与测试。

v1.0 曾引用四个仓库中不存在的 `(1).md`/v3.0 文件，缺失清单已写入审计报告；不得把它们继续当作事实来源。

### 0.2 交付物结构（本指南与代码共同维护）

按关卡逐步建立 `docs/inprocessing/`，不要一次创建空文档或空源码：

```text
docs/inprocessing/
  00_code_audit.md                 # 真实源码定位与本指南差异
  01_invariants_and_semantics.md   # 关卡 1：计数、reason、状态契约
  02_stage_plan.md                 # 关卡与实际配置
  03_rule_register.md              # 独立规则、开关、测试、审计记录
  04_cache_migration.md            # Bypass 与 residual key 证明
  05_test_matrix.md                # oracle、回跳、压力、性能
  06_experiments.md                # 结果和消融表
  acceptance/                      # 每关一份验收报告
```

已有 `pseudocode/` 与 `acceptance/` 文件作为历史材料保留，但后续不再要求创建新文件；新的实现状态与验收结论直接同步到本指南。

---

## 1. 核心技术决策与明确的不做事项

### 1.1 本轮做什么

- 以 **PBMC 普通无权精确 MC 搜索中的节点简化**为唯一计数目标，集成到实际 `count_main()` 状态机，而不是只在根部运行。
- 三个功能阶段：**I 变量与基础简化**（原生 UP、逻辑 RV、BRS、BICP、LP 增强 SB-LP）；**II 系数简化**（CS、GCD、RoundingSat Cardinality normalization、两行 Multi-row SC、LP 增强 SC-LP）；**III 约束简化**（RPR、Generalized RSR、RUP、LP 增强 RIR-LP，以及保持未实现的独立 Equality-specific 方向）。BRS 已吸收原 BasicCheck 与满足行 RIR，不再在第三阶段重复调用 RIR。这里 **CS** 专指单行 `a_i=min(a_i,gap)` 系数饱和；**SC** 保留给依赖其他约束的 Multi-row SC/SC-LP，避免两个概念重名。
- 只在规则真正需要时增加 dirty-row、revision、undo、预算和统计；首版不预建通用框架层。
- 分层实现：先只读或 assignment-only；然后安全的约束失活；最后实际的系数/结构重写。**单项算法数学正确 ≠ 它已被安全接入求解器。**
- 变量阶段完成后，先实现并验证**整次运行固定的 Cache Bypass**，再参考 EDPLLSim 的真实 `cache.h/.cc` 完成 residual-aware component cache；只有整个 cache 关通过后才开始 CS。当前源码没有安全 cache-off，不得把 `-cs=0/1` 当作已经关闭。
- 本计划不实现投影计数、权重记账或 d-DNNF 简化节点；新框架启动时拒绝 PMC/WMC/WPMC/d-DNNF。既有 projected/weighted 代码是否删除，待普通 MC 路线稳定后单独决定。

### 1.2 当前明确不做

- 本轮**不替换、不扩展根预处理器**（未来另写独立计划）；不调整用户现有根 preprocessing 开关默认行为。
- 第一批**不做**一般变量消元、等价/互补变量代换、Lifting 新增非零项、约束跨作用域无证明重写、对称性剪枝、BCE/纯文字 SAT-only 简化。
- 第一批 Multi-row SC 只做**目标行 + 一条辅助行**的两行精确界，并对每次提交重新验证；不做枚举多条辅助行组合的非 LP 聚合、不做条件式目标文字下界、Lifting、Full Backbone 或完整 ADD 构造。SC-LP 放在后期 LP 专项关卡，允许一次使用当前全部活动辅助行产生候选，但必须由精确 PB checker 复核。
- Equality-aware 兼容性不是可选增强；所有规则在 `>=/<=/=` 上通过模型集合测试后才算完成。独立的 Equality-specific 技术只指利用两个方向联合推出额外简化，不得用它弥补普通规则遗漏某个等式方向的问题。
- 不把 RoundingSat 冲突学习里的 weakening/divide-round 当成可以替换原约束的等价 SC。
- 自适应 K、自动选择 LP/Non-LP、动态预算调参、Cache age/renew 参数调优和可选的新分支启发式全部延后；但 cache 的正确 identity、完整判等、生命周期、基础淘汰和回跳 ownership 不再延后，它们是 CS/SC 前置关。

### 1.3 约束与计数语义

统一逻辑形式：对一个规范 PB 不等式，

$$
C:\sum_i a_i\ell_i\ge \mathrm{gap},\qquad
 a_i\in\mathbb Z_{>0},\quad\ell_i\in\{x_i,\bar x_i\}.
$$

令 $T$ 为当前已经为真的文字贡献，则 `gap=degree-T`；令 $U=\sum_{\text{unassigned}}a_i$，则 `slack=U-gap`（RoundingSat 也可以按“尚未为假”的系数和减 degree 增量维护同一数值）。

- `gap <= 0`：当前约束已满足；
- `gap > U` / `slack < 0`：当前赋值冲突；
- `a_i > slack`：未赋值文字 $\ell_i$ 必须为真（PB 原生 UP）；
- RV 是**把已固定文字在残余视图中消去并调整 gap**，不是再次推断赋值；
- Gap 不是 Slack；缓存中的 key-only gap saturation 不是实际 CS；
- 未展开的 `=` 约束禁止直接使用 `>=` 的 SC。原 PBMC parser 可能把一个等式拆成两个内部不等式，按实际代码确认。

| 名称 | 计数对象 | 本计划是否实现 |
|---|---|---:|
| MC | 原公式全部变量的每个完整满足赋值计 1 次 | **是** |
| PMC | 只看指定投影变量；只要存在扩展，同一投影赋值计 1 次 | 否 |
| WMC | 每个完整满足赋值按文字/变量权重乘积计权后求和 | 否 |
| WPMC | 对可扩展的投影赋值按投影权重计权后求和 | 否 |

“Exact”表示结果不是采样或近似值；MC、PMC、WMC、WPMC 理论上都可以 exact。用户需要的是最普通的 **exact MC**，即完整满足赋值总数。因此后续规则测试只使用独立 MC oracle；PMC/WMC/WPMC 只做启动拒绝测试，审计中的旧结果不安排修复。

### 1.4 Equality-aware 统一契约

0E 前的源码事实是：PBMC 的 `PBconstraint` 只显式记录“普通行或 equality”，普通行默认按 `>=` 输出；RoundingSat 的 OPB parser 遇到 `=` 时先加入一个方向，再 `invert()` 加入第二个方向，当时没有保留可供递归简化使用的 equality sibling/group 身份，PBMC 前端也没有可靠的原生 `<=` 语义。0E 已补齐精确 `<=` canonicalization、`EqGroup/RowInfo` 与 solver/component 双重绑定；后续规则必须消费该接口，不能再自行“拆等式”或重写 comparator parser。

统一入口必须先形成规范行组：

```text
>= : 一个 canonical >= row
<= : 精确乘以 -1/翻转后规范为一个 >= row
=  : EqualityGroup{lower: L>=b, upper: L<=b -> canonical >=}
```

对正系数文字式 $L=\sum_i a_i\ell_i$，上界 $L\le b$ 可精确写成

$$
\sum_i a_i\bar\ell_i\ge \sum_i a_i-b.
$$

一般有符号输入先沿用现有“负系数改互补文字并调整 RHS”的精确规范化，再建立方向。所有规则遵守：

1. 原始 equality 的两个方向共享稳定 `EqualityGroupID`，各有独立不可变 `RowVersion`/solver `CRef`，但 overlay revision、undo marker 和 cache staging 按组事务提交；不能只恢复一边。
2. BICP/UP 的临时 solver、Multi-row/LP 的前提集合、RIR/RPR/RSR/RUP 的删除检查必须同时看见两个活动方向。任意一个方向漏入/漏出都使 proof 无效。
3. 单方向等价规范化仍需记录在所属 group 中；禁止原地改 attached row。声称“删除整个 equality”必须证明两个方向都可删除；若只证明一边冗余，只能把该方向标成有证明依赖的 inactive row，不能把整个 group 标成 removed。
4. cache/residual identity 对 equality 序列化 group marker、两个 canonical 方向的**当前内容**及 active 状态；`RowVersion` 只用于选择当前不可变内容，运行时 version/group ID/revision 本身不是数学 key。两个方向的更新只能整体发布，哈希后仍做完整内容比较。
5. `<=` 已在 0E 通过 checked arithmetic 精确规范为 canonical `>=`；溢出或非法 comparator 明确拒绝，不能静默猜测关系。这项输入语义修复没有授权重写旧根预处理算法。
6. 每项技术在实现和本指南进度记录中都必须覆盖 `>=`、`<=`、`=`，核对方向映射、proof 前提、commit/undo 和模型集合 oracle；缺任一类覆盖不得标记完成。

Equality-specific Simplification 是后续独立方法 `Simplifier::equality()`：它研究只有联合两个方向才能得到的额外界、成组冗余或其他等价化简。首版不包含变量代换/消元；在数学定义、精确证明和测试反例明确前只保留默认关闭入口，不把它混进通用 equality-aware 基础设施。

---

## 2. 第 0 关：源码审计与本指南修订（已完成；未编码新规则）

> **结果**：真实证据、基线命令和失败记录见 `docs/inprocessing/00_code_audit.md`。本关只修改文档；用户审核前停止，不自动进入关卡 1。

### 2.1 已核对的源码路径和调用关系

以下是 `819fd7e` 的已核对结果。后续行号变化时按函数名重新定位：

| 核对对象 | 真实锚点 | 已确认事实 |
|---|---|---|
| 主入口 | `core/Main.cc:204-257` | load、renumber、正系数化、硬编码根简化、RoundingSat parsing、TD/VCIS、countModels |
| 根输入规则 | `core/Instance.cc:1050-1147` | `simplifyRenumberedConstraint()` 本轮不改；其 assignment 会作为 unit 重新输出 |
| 主循环 | `core/Counter.cc:394-560` | 每轮传播与记账；冲突处理；无冲突时 split/cache；随后分支 |
| 旧空入口 | `core/Counter.cc:149-155,521-528`; `Counter.h:105` | 函数体为空但确实有条件调用；调用点在 split/cache 后，位置错误 |
| RoundingSat 传播 | `core/Counter.cc:325-369` | `runPropagationWithoutLearnt()` 明确不消费 `learnedStack` |
| 赋值与 reason | `roundingsat/Solver.hpp`, `Solver.cpp` | `trail`, `qhead`, `Reason`, `decide`, `propagate`, `backjumpTo` 的契约 |
| 约束改写 | `roundingsat/ConstrExp.cpp:402-484,655-678,800-861` | detached `CeSuper` 可复用 saturate/GCD/cardinality；`postProcess()` 不等于递归 RV |
| Cardinality attach | `ConstrExp.cpp:65-95,800-872`; `Solver.cpp:467-514`; `Constr.cpp:165-278` | 等价转换发生在 detached row；attach 时才选择专用 Cardinality/watches，不能原地换型 |
| Equality import | `core/Counter.cc::addRows/addEq/addDir`; `roundingsat/ConstrExp.cpp::invert` | 0E 直接导入两个方向并保存稳定 group/version/logical ID；不再经 OPB 字符串重解析 |
| PBMC comparator | `core/Instance.cc::load`; `core/pbconstraint.h` | 0E 明确解析三种关系，`<=` checked 取反后统一为 `>=`；非法/溢出 fail-fast |
| 已 attach 约束 | `roundingsat/Constr.*`, `Solver.cpp` | watch/slack/reason 依赖 allocator-local `CRef`；禁止直接写 coefficients |
| 分解与缓存 | `ComponentManager.cc:84-363` | init 冻结副本/occurrence/ClID；cache lookup 在 split 内；满足行按 gap 跳过 |
| 缓存键 | `Component.h:814-951` | 全局 VarIDs + 本地 ClIDs + gaps；hash 后比较完整 packed 内容；gap saturation 仅用于 key |
| 计数路径 | `count_main()`, `solveSATFixedOrder()` | 新框架只进入普通 MC 的 `count_main()`；现有投影模式的纯非投影 SAT 子求解不接入新简化 |
| 回溯与回跳 | `Counter.cc:642-770,775-1240` | bjResolve、选择性 learned attach、普通 backtrack、SAT 子求解是不同恢复路径 |
| 新框架模式边界 | `core/Config.cc:15-24,62-91`; `Counter.cc:410-425,540-559` | 新框架只接入 mode 0 普通 MC；mode 1/2/3 与 d-DNNF 必须在启动时拒绝 |
| 测试/构建 | `CMakeLists.txt`, `Makefile`, `build.sh` | C++17；`.cc` 显式列举；无单元测试/CI sanitizer 目标；已独立构建 ASan/UBSan |

必须记录 PBInstance / RoundingSat `rs::Lit`（1-based 正负整数）/ Component（0-based）转换；solver `CRef`、solver logical ID、ComponentManager `CRef`、本地 `ClID` **不能混为一个 ID**。同时核查 `PBconstraint::Int=long`、`stol`、当前 `gaps_` 位宽和涉及 `double` 的精确性风险。

### 2.2 三条已确认的真实流程

1. **无冲突计数**：`bpos` → 原生传播 → 当前 trail 记账 → `syncAssign` → `splitComponent` 内创建分量和 cache lookup → 非投影 SAT 或投影分支 → 分支和/分量积 → cache 写回。
2. **冲突及选择性回跳**：冲突 → `analyzePBMC2` → learned weakening/postProcess → `ResolveWithoutLit`；只有允许选择性回跳时 attach learned，否则当前分支置零并走普通 backtrack。分析失败走 `bjResolve`。
3. **新蕴含的计数含义**：普通 MC 中，被合法推导并写入 solver trail 的固定文字贡献因子 1；它只需在分解前由 `syncAssign()` 正确同步。不得为本计划新增 projected/weighted accounting，也不得把新蕴含作为 decision 重复计数。

### 2.3 Cache Off 可行性结论

审计结论：当前没有 cache-off。禁止把 `-cs=0/1` 或只清空 hash bucket当作安全禁用：

- `-cs` 是最小值为 1 的容量，`ComponentManager.cc` 还硬定义 `CACHE`；
- `splitComponent()` 创建的临时 `CachedComponent/ID` 同时承担 key、活动 component ID 和 father/descendant pollution ownership；
- 多个 store/erase/pollution 调用没有完整的 compile-time guard；简单返回空 ID 会破坏状态机；
- Bypass 必须在 `cmpmgr.init()` 前按整次运行选择，成套 guard root/create/request/link/store/erase/cleanup，不能搜索中途清桶切换；
- Component/Decision 栈和分支求和、分量求积必须继续工作。

合法性矩阵见第 10.2 节。具体 Bypass 尚未编码；它是 committed structural rewrite 的前置关卡。

### 2.4 本关实际验收状态

- `00_code_audit.md`、源码锚点、Release 和 sanitizer 命令：**完成**。
- MC 最小例、`=`、冲突和分解例：**通过**；`<=` 当前缺少可靠前端语义，列为 0E 阻断而不是已通过。PMC/WMC/WPMC 的历史结果只保存在审计报告，不进入后续验收。
- UBSan 基线：**失败，`ConfigCounter` 含未初始化 `bool`；阈值字段类型也错误**。
- 非顺序 backjump：源码协议已审计，但 runtime 统计被注释且当前环境不能 ptrace，**动态覆盖尚未完成**。
- 关卡 1：等待用户审核；普通 MC 路线先补 MC oracle、UBSan 和 backjump 可观测性。Cache Bypass 已有计划、尚未实现；projected/weighted 问题不再列入门槛。

以上是 Prompt 0 当时的历史结论。后续 0B 已修复 Config/allocator sanitizer 基线并增加 oracle/backjump 覆盖，0E 已通过三种 comparator 与 EqualityGroup 验收，Gate 1 也已完成空框架接入；最新停止点以 `acceptance/01_skeleton.md` 为准。

---

## 3. 目标架构：一个简化模块、短方法、复用现有结构

### 3.1 唯一简化源码文件

```text
core/simplify.h     # SimpStatus/SimpResult、Simplifier 声明、必要的最小共享状态
core/simplify.cc    # run/basic/bicp/cs/gcd/card/sc/rir/rpr/rsr/rup/
                    # rir/rpr/rsr/rup/equality/sbLP/scLP/rirLP/undoTo
```

实现风格参考 EDPLLSim 把相关操作集中为 `LinearConstraint` 成员的做法：PBMC 只保留一个轻量 `Simplifier`，由 `PBcounter::simplifyNode()` 调用 `run()`；各技术使用上述短方法名，不建立 `ISimplificationRule`、Scheduler、Context、Bridge/Adapter 虚层。方法可以独立开关和统计，不需要独立文件。UP 继续使用 RoundingSat；RV 是 trail 上的 residual 读取，不再实现第二套 solver。

`core/simplify.cc` 必须加入顶层 `CMakeLists.txt` 的显式列表，稳定后与 `core/simplify.h` 一起同步到 `pbmc-mod/`。`Counter.cc/.h` 只做调用点、声明和必要 friend/accessor 的最小接入；cache mode 仍直接改现有 `ComponentManager/ComponentCache`，构建配置仍改 `CMakeLists.txt`。这些接入文件不是第二套简化实现。

由于 `PBcounter<T_data>` 是模板且当前在 `Counter.cc` 显式实例化，关卡 1 必须选定一种无重复定义的方式：要么让非模板 `Simplifier` 仅持有所需接口引用，要么在 `simplify.cc` 对 `mpz_class`/`mpfr::mpreal` 的简化入口作明确实例化。只实现普通 MC 不等于可以破坏现有模板链接；最终选择需由最小编译测试确认，不能把大量实现移回 `Counter.h`。

### 3.2 最小但明确的结果接口

```cpp
enum class SimpStatus {
    UNCHANGED,
    IMPLIED,
    ROW_CHANGED,
    ROW_REMOVED,
    CONFLICT,
    BUDGET
};

struct SimpResult {
    SimpStatus status = SimpStatus::UNCHANGED;
    // CONFLICT 时才携带可供主流程使用的证明/约束句柄；
    // 其他具体 payload 到对应规则关卡再加入。
};
```

不能只返回 `bool`，因为主状态机必须区分新赋值、结构变化、删行、真实冲突和预算停止。首版仍不需要 `ISimplificationRule`、`CountFactor`、通用 proof variant 或多个 delta 容器；某关确实需要 implication、row delta 或 proof 时，再增加准确 payload。

规则通过直接函数调用组合。任何提交仍必须按“证明/作用域检查 → overlay 或合法 attach → enqueue/propagate → trail 记账 → topology/cache identity”执行；不能为了接口简单而伪造 reason。

### 3.3 主状态机：传播—简化联合不动点（目前无 K）

```text
进入或回跳到一个搜索节点
  ↓
RoundingSat native propagation 到不动点
  ├─ 真实冲突 → 原 PBMC conflict analysis / selective learning / backjump
  │              → 在恢复后的节点重新开始 native propagation
  └─ 无冲突
       ↓
     I. Variable/basic: residual RV → BRS（审计 + scoped 满足行失活）
       ↓
     BICP（双向探测一次，共享 failed-literal 与公共蕴含结果）→ SB-LP（可选）
       ↓
     II. Coefficient: CS → GCD → RoundingSat Cardinality normalization → Multi-row SC
         [late optional: SC-LP]
       ↓
     III. Constraint: RPR → RSR → RUP → RIR-LP（可选）
         [尚未实现: Equality-specific]
       ↓
     IMPLIED / ROW_CHANGED / ROW_REMOVED
       → 合法提交、同步 undo/revision 后回到 native propagation
     UNCHANGED / BUDGET
       → 在必要传播已完成的前提下退出联合循环
       ↓
syncAssign → component decomposition → cache lookup → branch/count
```

上图是**运行时顺序**。开发关卡的先后不同：在 BICP 完成后先把 residual component cache 实现并验收，再开始 CS/SC；这不会把运行时 cache lookup 移到简化或分解之前。

这不是“先简化再处理已知冲突”，也不是“在冲突节点继续简化”。**传播发现真实冲突时必须立即执行原有冲突分析、选择性学习和回跳；回跳后的新状态再传播、简化、分解。**反过来，简化合法提交的新赋值或结构变化必须重新触发原生传播；若随后出现真实冲突，才进入同一套原生冲突流程。因此主顺序是 `Propagation → Simplification → Decomposition → Cache → Branching`，传播与简化在分解前形成交替不动点。

`CONFLICT` 必须区分来源：当前真实节点上有可供 PBMC 使用的合法冲突证明时，才能交给原冲突分析；若已严格证明当前节点无模型但暂时无法构造可解释冲突，只能令**当前分支**贡献 0 并安全顺序回溯，不能伪造 reason 或越过计数分支。BICP/RUP 内部临时假设下的冲突只是该证明过程的证据，不是当前真实节点冲突，不得直接学习、回跳或把真实节点计数置 0。

`brs()` 统一完成原生传播不动点审计、逻辑 residual 状态判断和当前作用域满足行失活；原生 UP 仍是传播和真实冲突的所有者。BRS 提交后立即回到主循环，不再保留 Stage III 的 `rir()` 调用。预算耗尽只停止可选高级规则；已经产生的新赋值仍必须完成必要传播。重复规范化只处理受影响行。

### 3.4 版本 A：NormalizeA 的定义

```text
NormalizeA(row_or_equality_group):
    canonicalize >= / <=; for = enumerate both linked directions
    check 0 >= gap / gap > U / empty row
    CS(row): a_i <- min(a_i, gap)  [gap>0]
    GcdReduction(row): g=gcd(a_i), a_i/=g, gap=ceil(gap/g)
    RoundingSat.simplifyToCardinality(true) on detached row
    check 0 >= gap / gap > U / newly implied literals
    publish both equality directions atomically when committed
```

RoundingSat 已在 `ConstrExp::postProcess()` 中调用等价保持的 `simplifyToCardinality(true)`；`toConstr()` 随后根据 `propCard` 和最大系数选择专用 `Cardinality` 或通用传播对象。因此 PBMC **保留该功能但不另造一项新算法**：`normalizeCardinality()` 只是 NormalizeA 的内部封装，直接复用现有实现。它仍设独立接入验收关，因为 detached 内容会变为全 1 系数，commit 后可能改变 `Constr` 具体类型、watches、Reason 对象和 cache identity；view-only 成功绝不代表 attached 对象已安全替换。

EDPLLSim 的 `coefficientStrengtheningSingle()` 面向一般整数域 `Ax<=b`，逐行利用变量上下界调整系数和 RHS；对规范布尔 PB `sum(a_i*l_i)>=gap`，本项目采用的安全布尔特例就是 `a_i=min(a_i,gap)`。按用户已有文档术语，本指南将它统一称为 **CS（coefficient saturation，系数饱和）**，实现为 `Simplifier::cs()` 并复用 detached `ConstrExp::saturate()`；不再把它叫单行 SC。`sc()` 和 `scLP()` 则明确依赖目标行以外的约束。

**注意**：CS → GCD 对固定的规范不等式一次即可达到二者不动点；当赋值、Multi-row SC、SC-LP 或其他合法规则改变行时，再对变化行调用 NormalizeA。不是在 CS/GCD 之间无上限循环。

### 3.5 每项技术的实现与同步规则

后续不再拆分 Pseudocode/Implementation 两个回合，也不再创建独立伪代码文档。每次只处理一个技术或基础设施模块，并按以下顺序完成：先重新查看本指南和相关真实源码；核对目标、明确不做事项、`>=/<=/=`、调用前后不变量、Reason、EqualityGroup、overlay/cache、预算与反例；随后直接实现最小变更并运行对应 oracle、回跳和 sanitizer 测试；最后把真实接口、测试结果、限制与下一停止点同步到本指南。

若实现发现数学条件、缓存 identity、ownership 或恢复协议与本指南不一致，先在本指南中修正该设计，再继续当前模块，不能在规则内部临时补一套专用 key、Reason 或回滚机制。Cardinality 仍只记录 RoundingSat 既有转换如何接入，不重复发明算法。

### 3.6 固定预算、禁用 K

按真实 CLI 风格，后续候选名称为 `-inprocess`、`-simp-rules=...`、`-simp-budget=...`、`-simp-cache=legacy|bypass|residual` 和 `-simp-dry-run`。名称保持短且只在真正有对应功能时加入。三阶段顺序固定；预算耗尽只跳过可选简化，绝不跳过原生传播、回溯、exact accounting 或证明校验。

---

### 3.7 关卡 0B：既有基线修复（需用户单独批准）

这不是简化算法关卡，但它是可靠差分测试的前置条件。一次只处理一个既有问题：

1. 建立只覆盖普通 MC 的独立 brute-force oracle 和永久小例；
2. 初始化 `ConfigCounter` 所有仍存活的字段，使 UBSan 干净；旧阈值字段在关卡 1 随空入口删除，若决定兼容保留才改成正确类型；
3. 暴露或测试 backjump 统计，覆盖 `bjResolve`、`ResolveWithoutLit` 和普通 backtrack；
4. 增加启动参数测试：启用新框架时 `-mode=1/2/3` 或 d-DNNF 必须明确报错退出，不能静默退回未验收组合。
5. 增加 comparator/equality 基线：证明当前 `=` 在 RoundingSat 中展开为两个方向；为 `<=` 建立应有模型集合测试并记录当前前端不可靠行为。在 Equality contract 实现前，`<=` 必须 fail-fast，不能静默按普通 `>=` 继续。

这些修复不得夹带根简化算法改写。PMC/WMC/WPMC 既有问题不在关卡 0B 修复；后续若删除 projected/weighted 代码，必须另立清理任务并验证没有误删普通 MC 共用路径。

---

### 3.8 关卡 0E：Operator / Equality contract（已完成）

本关不是简化算法，但它是所有规则的输入语义前置条件。

1. **0E 设计核对（历史已完成）**：核对 PBMC 输入 comparator、`<=` 转换、RoundingSat equality 双向展开、EqualityGroupID/RowVersion 映射、事务 undo/cache identity 和故障测试。
2. **0E 实现（历史已完成）**：实现最小 comparator/canonicalization 与 group metadata。没有改动旧根简化规则；只修正/拒绝输入关系并保留两方向身份。
3. `<=` 在实现通过前 fail-fast；实现后以原式完整模型集合为 oracle，不以转换后的自比较代替。
4. `=` 两个方向在 solver、ComponentManager frozen rows、ResidualOverlay 和 cache builder 之间必须可追踪到同一 group；原始 row ID、两个 solver CRef 和两个 Component ClID 仍严格区分。
5. 本关不执行 CS/BICP/RIR 等任何新规则。空 group overlay 下，已有 `>=`/`=` MC 行为与 baseline 一致。

**验收**：`x+y>=1`、`x+y<=1`、`x+y=1` 分别得到 3/3/2；负系数与负文字等价转换；故意漏掉一个 equality 方向必须触发断言/测试失败；普通回溯、非顺序回跳和 cache staging 不产生半个 group。

---

## 4. 关卡 1：建立空简化模块与原生传播接入（已完成）

**规则**：仅建立基础设施，不新增数学变换，不动旧根预处理。

**开发任务**：

1. 保留 `count_main()` 的冲突、回跳、组件和分支状态机。新调用只放在 `runPropagationWithoutLearnt(true)` 返回无冲突以后、`syncAssign()`/`splitComponent()` 以前。
2. 冲突分支仍先执行 `analyzePBMC2 → ResolveWithoutLit/bjResolve → continue`。learned constraint 在下一轮传播生效；不要从冲突分支直接调用节点简化。
3. 删除旧 `PBcounter::simplify()` 的声明、空定义、`core/Counter.cc:521` 的过晚调用和成员 `on_simp`。不要触碰 `core/Solver.cc` 中不同用途的 Glucose `simplify()`。
4. 确认 `-rmvsatcl/-rmvsatclthd` 和 `ConfigCounter::remove_sat_cls/rmvsatcl_threshold` 只服务旧空入口后，在同一小变更中删除；若为 CLI 兼容暂留，必须明确标为 deprecated no-op，不能复用成新语义。
5. 新建且只新建 `core/simplify.h/.cc`，增加短入口 `PBcounter::simplifyNode()`、`Simplifier::run()` 和小 `SimpResult`；空入口不制造赋值、不改结构、不生成 cache key。只允许 mode 0 普通 MC且 d-DNNF 关闭；`-no-inprocess` 与空入口开启时都必须与 MC 基线状态机一致。
6. 不为无权路线新增 `trail_accounted`、权重 ledger 或计数因子。以后任何规则产生的正式蕴含必须通过 RoundingSat 的传播接口进入 trail，返回联合循环继续原生传播，并在分解前由现有 `syncAssign()` 同步。
7. 首版只记录必要统计：调用次数、changed/conflict/budget、耗时和 cache mode；不预建 node logger 或通用 proof 框架。
8. 只消费已通过 0E 的 canonical row/EqualityGroup 接口；空框架要继续断言两个方向没有丢失，不在 `simplify.cc` 内再写第二套 comparator parser。

**本关测试**：所有规则关闭时，新旧 PBMC 的普通 MC 在独立 oracle 上数值相同；原生传播、decision/component/cache stats 无无法解释的差异；PMC/WMC/WPMC/d-DNNF 拒绝测试通过。ASan/UBSan 基础测试不过不进入下一关。

**验收**：独立提交、`acceptance/01_skeleton.md`、真实 diff、编译命令、oracle 对照和已知边界。Cache Bypass 不捆绑在本关；它在第一次 committed structural rewrite 前作为独立关卡完成。

---

## 5. 关卡 2：变量简化——逐个实现

### 5.1 关卡 2A：原 Basic 审计（历史接口已并入 `Simplifier::brs()`）

以下记录原审计关的边界；当前 BRS 在这些检查后还可提交满足行失活，见 7.1、17.10。`basic()` 已删除，测试入口现为 `brs-audit-test`，不是独立技术或独立开关。

- 真实源码确认 RoundingSat `Counting/Watched/Cardinality/Clause` 已按 `a_i>slack` 调用 `propagate(lit,CRef)`，并为非根赋值保存正式 Reason。Basic 不再建立第二套 enqueue；UP 的唯一所有者仍是 RoundingSat。
- Basic 读取当前组件基础 RowVersion 和 live `Level/Pos`，用 `BigVal/BigCoef` 构造瞬时 residual：`gap=d-true_sum`、`U=unknown_sum`、`slack=U-gap`。`gap<=0` 为 satisfied，正常未满足行为 open。
- 在 native propagation 无冲突且 `qhead==trail.size()` 后，`U<gap` 或未知文字 `a_i>slack` 都表示传播不动点违规。Gate 2A 运行时 fail-closed，不把它伪装成 Basic 命中、备用冲突路径或第二套 Reason。
- 支持负文字和 equality 两个 attached 方向；ROOT_TRUE 方向保留 metadata 并跳过。Basic 不正式 inactive/delete，交给 RIR。
- EDPLLSim 的物理 `removeFixedVariables()` 不直接迁移；PBMC 将 fixed 文字代入只读 view，不改 solver row、ComponentManager frozen row、revision 或 legacy cache。
- `ComponentManager::gaps_` 和 `assigns` 在该调用点尚未同步且 gap 只有 `int`，不能复用；Basic 直接读取 live RoundingSat 精确行。
- `reduceDB()` 当前会删除根层已满足的 formula row；`-inprocess` 必须用默认关闭的窄参数保留 `Origin::FORMULA`，保证 0E RowVersion、逐节点验证和未来 Reason 来源跨 cleanup 仍可解析，standalone RoundingSat 保持原行为。

**测试**：原指南中的 `5x+2y+z>=4`、`2x+3y>=3` 和 `3~x+2y>=3` 由 native UP 完成固定，Basic 随后只观察 satisfied；`2x+3y>=6` 在进入 Basic 前冲突；`2x+3y>=0` 为 ROOT_TRUE；`x+y>=1` 验证 OPEN。另测非根 Reason、强制 GC、missed-propagation 故障注入、equality 双方向、组件范围和 cache/stat 差分。

**验收门槛**：规则独开时 oracle 一致、trail/Reason/结构/cache 完全不变、传播遗漏 fail-closed、formula RowVersion 跨 cleanup/GC 仍可解析，然后再做 BICP。

### 5.2 关卡 2B：BICP 双向探测引擎（`Simplifier::bicp()`）

**BICP = Bidirectional Implication and Conflict Probing（双向蕴含与冲突探测）**。它是原 AP 与 FLP 的唯一模块名：对同一候选变量只执行一轮 `x=0/x=1` 双向探测，两个方向的结果同时服务 failed-literal 和公共蕴含推理，不再维护 `Probe/Assume/FailedLit` 三个公共模块。

BICP 的每个方向返回 `COMPLETE/CONFLICT/UNKNOWN`、经传播得到的文字集合、对应临时 proof 信息和实际 work units：

```text
bicp(x):
  left  = probeBranch(~x)
  assert live state exactly restored
  right = probeBranch(x)
  assert live state exactly restored

  if left=CONFLICT and right=CONFLICT:
      produce current-node-unsat candidate; require exact combined proof
  if left=CONFLICT:
      produce implied x candidate
  if right=CONFLICT:
      produce implied ~x candidate
  if left=COMPLETE and right=COMPLETE:
      produce intersection(left.implied, right.implied) candidates
  UNKNOWN contributes no negative conclusion and no common implication
```

- `probeBranch()` 必须建立假设 marker，使用 RoundingSat 原生传播直到不动点或预算停止，然后恢复 `trail`、`trail_lim`、`qhead`、Level/Pos、临时 Reason、watch/slack、learned/probe 临时对象、overlay、dirty/revision、component/cache staging 和 EqualityGroup 状态。不得复用未覆盖这些字段的 checkpoint helper。
- 临时分支的 Reason 只在该 probe 中有效，rollback 后不得写入 live `Reason[v]`。BICP 最终候选必须通过可生成正式 PB Reason 的合并证明或独立 exact recheck，再经 solver 正式 enqueue；不能把假设当作 decision 残留。
- 一个方向确认冲突即可推出相反文字，即使另一个方向 UNKNOWN；公共蕴含必须两个方向都 `COMPLETE`。两方向均冲突只有在合法组合证明后才可进入真实节点冲突路径。
- equality 的两个方向必须同时出现在每个 probe 的传播公式中；`<=` 必须已规范化。一个方向遗漏或 group revision 在两次 probe 之间变化时，整次 BICP 结果失效重做。
- 预算按整次 BICP 和每个方向分别记录，外层不动点循环不得把同一节点预算重置后无限重试。

**示例**：`x+y>=1`, `~x+y+z>=2`, `~y+t>=1`；两侧均推出 `y=1,t=1`，BICP 提取公共蕴含。验证不发生 trail/Reason 泄漏、不会对 y/t 重复计数。

**验收门槛**：正反 probe 状态逐字段恢复、UNKNOWN 安全、equality 两方向均参与、普通 MC 与 oracle 一致。view-only 引擎通过后才允许正式提交推导。

### 5.3 关卡 2C：BICP 推导提交（仍为 `Simplifier::bicp()`）

- 从同一次 BICP 获取两个方向结果；不重新探测。
- 假设 `l` 产生**经确认的冲突** → 当前上下文推 `~l`；两方向都完整且推出同一文字 `p` → 当前上下文推 `p`；两方向都冲突 → 当前上下文无解候选。
- 不允许把“没有发现冲突”当 SAT；未完成的探测为 UNKNOWN，不能参加公共蕴含交集。
- 非根冲突必须遵守 PBMC `limlevel`、选择性回跳和 counting scopes；若无法生成可用于非顺序回跳的冲突证明，只能采用已证实合法的局部顺序回溯策略，不能裸调用标准 CDCL 的 `backjumpTo`。
- BICP 只有一个算法开关；统计可分别记录 `failed_literal` 与 `common_implication` 命中，消融时允许关闭某类输出但仍复用同一双向结果，禁止重复传播。

**最小例**：`x+y>=1`, `x+~y>=1`；令 `x=0` 后推出 `y=1` 与 `~y=1`，所以固定 `x=1`。再测公共蕴含、两方向都冲突、无冲突、UNKNOWN、含 equality 的两个方向、深层 backjump/组件边界。

**验收门槛**：通过全部 BICP rollback、Reason、EqualityGroup、cache legacy（只产生赋值时）和普通 MC 对照后，变量阶段暂时冻结。

### 5.4 本阶段 SB-LP 暂不做

把 `Simplifier::sbLP()` 留到**后期 LP 专项关卡**；现在不要把旧 EDPLLSim 使用的 GLPK double 直接迁移到 PBMC 中用于固定布尔变量。必须先解决 exact certificate 及安全回退。

---

### 5.5 关卡 2D：实现整次运行的 Cache Bypass

本关不实现任何数学简化，只在现有 `ConfigComponentManager`、`ComponentManager` 和 `ComponentCache` 内加入一个短模式字段。不要新建 `CacheBypassAdapter`。

1. 模式必须在 `cmpmgr.init()` 前确定，整次 count run 不变；禁止节点中途清桶或 Legacy↔Bypass 切换。
2. 对 root cache entry、component entry create/request/father link、completed value store、stack ID erase 和 pollution cleanup 成套处理。
3. Bypass 下真正的 hash `lookup/hit/insert` 必须为 0，但 Component/Decision 栈、组件边界、分支求和和分量求积仍按原协议运行。
4. 先在公式完全冻结、没有任何新规则 commit 的情况下与 Legacy 差分；再测普通 backtrack、`bjResolve`、非投影 SAT 子求解和极小 cache limit。
5. 不能用 `-cs=1`、`#undef CACHE`、`return 0/nullptr` 或清 bucket 代替本关。

验收文件为 `acceptance/02D_cache_bypass.md`。未通过前，后续系数/active-row 规则只允许 view-only，不允许 committed rewrite。

---

### 5.6 关卡 2E：完成 EDPLLSim 风格的 residual component cache

这是变量阶段与 CS/SC 之间的**硬关卡**，不是以后再做的性能优化。实现前直接核对 identity、序列化、lookup/store、模板引用、ownership、淘汰、回跳、EqualityGroup 和反例；实现仍沿用 `core/Component.h`、`core/ComponentCache.cc`、`core/ComponentManager.cc`，不新建第二套 cache manager，也不把缓存代码塞进 `simplify.cc`。

已完整核对 `AAAI_EDPLLSim/src/cache.h/.cc`、`solver.cc::count()` 和 `linear_constraint.cc::insertCache/findCache/initializeCacheForInstance()`。本关采用“**迁移经过验证的 cache 内核，重写 PBMC 状态适配层**”：

1. **2E1 — Reference identity**：从真正用于分解的 residual view 生成唯一 canonical `ReferenceKey`；包含有序活动变量、每条活动 PB 行的文字极性/精确系数/gap，以及 EqualityGroup 两个方向的当前内容与 active 状态。RowVersion 负责定位内容但其编号不进数学 key。先在冻结公式上与 Legacy/Bypass 差分，再用测试构造的不同 row content 验证不会 false hit。
2. **2E2 — 紧凑键与行模板池**：迁移 EDPLLSim 的版本化字节格式、ULEB128 思路、带符号大整数无损编码、`hash + full bytes equality`、`probe()` 与 `internAndAcquire()` 分离、`TemplateID + gap` 结构和引用计数。`ReferenceKey` 只保留为测试 oracle，不建立第二套生产 cache。
3. **2E3 — PBMC ownership 接入**：把紧凑键接回当前 `CachedComponent/ComponentCache/ComponentManager` 的 root、component stack ID、father/descendant pollution、store、erase 和 backjump 路径。lookup 必须 probe-only；miss 不得污染模板池。临时 lookup key、活动 ownership entry 与持久 cache entry各自是否持有模板引用必须明确，任何 hit、重复 insert、eviction、pollution cleanup 和实例结束都要成对 release。
4. **2E4 — 生命周期与淘汰**：迁移“插入序列年龄、命中不续期、bucket 内完整判等、批量释放后回收零引用模板”的机制，同时保留 PBMC 现有 MB hard limit。EDPLLSim 的 `N*M<=20`、`50*1024` age、`20*age` 清理阈值和 bucket 数只作为测量起点，不直接复制成 PBMC 正确性常数。
5. **2E5 — Cutover**：在无结构改写时做 `Legacy ↔ Bypass ↔ Residual` 三路普通 MC 对照；再覆盖强制 hash collision、巨大系数、不同历史同 residual、同旧 ClID 不同系数、EqualityGroup 半更新拒绝、深 backjump、极小内存、重复 insert 和跨实例 clear。全部 PASS 后 residual 成为后续结构改写的默认测试模式，Bypass 保留为 correctness oracle。

允许直接迁移或轻改的代码形状是 `SerializedComponentKey`、完整字节判等、行模板池的 probe/intern/release/reclaim、插入序列链和批量淘汰；必须按 PBMC 重写的部分是 EDPLLSim 的稠密整数域 `Ax<=b` normalizer、`ranges`、局部列号、GCD/floor、递归复制式 `LinearConstraint` 状态和 `Int` payload 接口。PBMC 的 `rs::BigVal` 必须无损序列化，不能继续把 residual gap 压成 `int`，也不能用 `double/log` 决定会截断数学身份的位宽。

本关完成的含义是 cache 核心和动态 row-version 接口均已验收；以后 CS/GCD/SC 只通过同一个 residual overlay 发布新版本并触发既有 key builder。若某项规则迫使 cache identity 或 ownership 重新设计，应先更新本指南中的 2E 设计和测试，不能在该规则内部补一套专用 key。

2E1–2E5 的状态以后统一记录在本指南，不再要求分别创建验收文件。ReferenceKey、模板池、ownership、淘汰、三模式 cutover 与动态读取层已经通过；overlay commit 后对已有 cache entry 的 identity 刷新仍是进入 committed CS 前的最后一个 cache 子模块。

#### 2026-11-25 动态 overlay 读取模块（已完成）

- `ComponentManager::init()` 接收只读 `const SimpRows*`；`PBcounter::count_main()` 传入唯一的 `simp_rows_`，没有建立第二套 residual 容器。
- `ComponentManager::effectiveRow()` 以 `ComponentBind.version` 定位 overlay；没有新版本时读取 frozen `pbca_`，有版本时校验 EqualityGroup/RowSide 并读取当前 content/active。
- `referenceKey()` 与 `searchComponent()` 共用该入口。frozen occurrence list 只作保守超集：inactive 行被忽略，已移除的文字不会连接分量，活动残余行仍使用精确系数和 gap。
- Legacy 模式一旦遇到非空 overlay 立即拒绝；Bypass/Residual 才允许消费动态版本。attached solver 约束没有被修改，Reason/CRef 生命周期不变。
- 单测覆盖普通行 key 变化、EqualityGroup 成组变化、inactive bridge 产生两个分量、decision-scope 更新回跳后恢复旧 key，以及 Legacy fail-closed；完整 Release 18/18、ASan+UBSan 18/18 通过。
- 后续约束：活动 component 的 cache key 是“进入该组件时的子问题快照”，不是 store 时的瞬时公式。严格等价的 overlay commit 不刷新父 entry；commit 后新创建的子组件读取新 overlay 建 key。若变化不是严格等价，则不能作为 simplification commit，不能依靠改 key 或清 cache 掩盖。

#### 2026-11-25 cache entry 入口快照与模板 ownership（已完成）

- 源码核对确认：`CachedComponent` 的 key 表示组件进入时的子问题，内部严格等价简化不能刷新父 entry；父 entry 完成后把计数存回入口快照，新建子 entry 才读取最新 overlay。
- `PendingComponentKey` 只能初始化一次；Residual lookup 必须持有 pending 且尚无 compact/ref；store 只能执行一次 `pending → compact`，随后取得模板引用并清除 pending。重复 store、重复 finalize 或状态混用立即 fail-closed。
- lookup 临时 entry 只 `probe()`，不会 acquire 模板；只有成功 store 的 persistent entry 持有引用。erase、污染清理、淘汰和析构继续通过 `releaseTemplates()` 成对释放。
- 新增精确引用总数观测用于单测：入口旧视图 store 后引用数为 1；overlay 新视图 lookup miss 和恢复旧数学视图后的 hit 均不增加引用；重复 store 被拒绝。
- 完整 Release 18/18、ASan+UBSan 18/18 通过。该结论取代此前“overlay 后刷新/失效当前 entry”的设想；刷新入口 key 会把原子问题的 count 错挂到搜索中途状态，因此禁止。

---

## 6. 关卡 3：系数简化——先只读，再实际结构替换

> **重要工程顺序**：从这一关开始明确引入两种模式：
> 1. `view-only / dry-run`：从 residual row 和 trail 构造规范视图，**不修改**已经 attach 的 `Constr`；视图仅供规则自身筛选/统计，不能让 ComponentManager 在未发布 row version 前以为 solver 已改写。
> 2. `committed-rewrite`：真正改变当前 residual 约束的系数、degree、支持集，需要最小可回溯 overlay、对应的传播/证明契约与回溯；必须同时通过已验收的 Residual cache 和 Bypass oracle 差分。
>
> 进入本关的前提是 2D 与 2E1–2E5 全部 PASS。单纯设置 `cache=off` **不能**解决 solver 与 ComponentManager 不一致；每条实际改写仍要证明 solver、overlay、ComponentManager 和 residual identity 同步，才允许计数主循环使用。
>
> `occlists_` 可先作为保守超集：本框架不新增非零项，遍历时过滤 inactive row/removed term 即可。没有性能证据前不复制第二套 occurrence。`postProcess()` 的 level-0 unit removal 也不能代替当前递归层 RV。

### 6.1 关卡 3A：CS（`Simplifier::cs()`）

- 参考 `AAAI_EDPLLSim/src/linear_constraint.cc::coefficientStrengtheningSingle()` 的逐行设计，但不照搬一般整数域 `Ax<=b` 的下标/RHS 更新代码。
- 对规范正系数布尔 PB `>=` 残余行执行 `a_i <- min(a_i,gap)`；gap≤0 交由 BasicCheck。这个操作在本文统一叫 **CS（coefficient saturation）**，不是 Multi-row SC。**不要对未展开的 equality 直接做 CS**。
- 直接复用 detached `CeSuper/ConstrExp::saturate()`，不再维护手写第二套实现；区分实际 CS 与 cache 的 key-only gap saturation。
- CS 只读取目标行自身及当前 trail 形成的 residual gap，不读取辅助行，不新增非零项，也不产生多行 proof dependency。
- 测试 `8x+3y+2z>=5 ↔ 5x+3y+2z>=5`、负文字 `8~x+3y+2z>=5`、已赋值后 residual gap 减少、大整数溢出、`gap>sum` 冲突。
- 首次以 view-only 正确性为验收，然后在下一次**独立变更**中启用 committed residual rewrite（须使用已通过的 residual cache + Bypass oracle + overlay）。
- 3A 的首个 commit 明确限定为 **residual-view commit**：发布当前 scope 下与原行严格等价的 overlay 内容，供分解和 cache identity 使用；RoundingSat 中原 attached 行保持 ACTIVE、继续传播并作为 Reason。它不是 solver constraint replacement，因此不触发 9.3 的 RETIRED_REASON 回收流程。以后若要让新物理约束参与传播，仍须另行实现 9.3 的安全版本生命周期。

**验收**：数学等价验证、与 EDPLLSim 单行强化的布尔特例及 RoundingSat 原 `saturate()` 比对、每次 row version 变化都改变或精确复用 residual identity、Residual↔Bypass 下实际 rewrite 前后普通 MC 一致。

#### 2026-11-26 Gate 3A committed residual view（PASS）

- `Simplifier::cs()` 先读取当前 `SimpRows` 版本；没有 overlay 时才从 attached `rs::Constr` 构造 detached residual row。它只消去当前 trail 已赋值文字并调用 RoundingSat 原生 `saturate()`，没有复制一套手写饱和算法。
- Legacy 保持 view-only：记录 proposal，但 `CS commits=0` 且不允许消费 overlay。Bypass/Residual 使用同一个 `SimpRows::set()`；EqualityGroup 候选使用 `setGroup()` 同时发布两个方向，禁止半更新。一次提交返回 `ROW_CHANGED`，`count_main()` 重新进入原生传播与简化联合循环，达到不动点后才分解和查询 cache。
- attached constraint、watch、allocator、solver logical ID 和 `Reason` 完全不变。专用反例 `6x1+5x2+4x3+x4>=10` 在决策 `~x4` 后由原行推出 `x1` 并成为 live Reason，随后 CS 把 residual `5x2+4x3>=4` 饱和为 `4x2+4x3>=4`；提交前后 Reason/CRef/allocator 内容相同，回跳到 0 后 decision-scope overlay 消失。
- cache entry 继续保存组件入口快照，CS 不刷新父 entry key。当前 entry 的等价子问题计数仍存回入口 key；CS 后创建的新组件才读取新 overlay identity。这与 2026-11-25 已验收的 pending→compact 和模板引用 ownership 契约一致。
- 固定 `>=`、负文字、64 位大系数、`<=`、`=`、两分量、无文字回跳与 20 个固定 seed 随机普通 MC 实例均与独立穷举 oracle 一致；Legacy/Bypass/Residual 三种模式均覆盖。Release 18/18 通过；`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 18/18 通过（执行环境的 ptrace 限制使 LeakSanitizer 无法运行，不是代码泄漏诊断）。
- 真实修改集中在 `core/simplify.h/.cc`；`core/Counter.cc` 只接入 `ROW_CHANGED/ROW_REMOVED → continue` 和 `CS commits` 统计；同步修改测试、本文与 `pbmc-mod/core` 持久副本。未创建规则专属文件或伪代码文档。
- 限制：这仍是 counting/residual-view commit，不是 solver physical replacement；overlay 不参与新的原生传播，原 attached 行继续负责所有传播与冲突解释。Pairwise SC 仍冻结为 view-only；后续系数规范化继续沿用同一边界。

### 6.2 关卡 3B：GCD（`Simplifier::gcd()`）

- `g=gcd(a_i)>0`；新系数 `a_i/g`，新 gap `ceil(gap/g)`；对正负 gap、极大整数、空行、互补文字严格测试。GCD 使用**规范化后当前整数表示**，不要混用一般 `<=` 形式需要的 floor。
- 单行测试 `8x+4y+2z>=5 ↔ 4x+2y+z>=3`，再测正式顺序 `CS → GCD`。
- 区分 `GCD for actual residual rewrite` 与 `GCD solely for key canonicalization`，两条路径不能偷偷互改母版。

**验收**：单项可开关；序列化前后的 exact 数值一致；同一行 repeated call 幂等；commit 路径的 cache/undo/propagation 契约通过。

#### 2026-11-26 Gate 3B committed residual view（PASS）

- `Simplifier::gcd()` 读取统一 `CurrentRow`；该 helper 从 `SimpRows` overlay 或不可变 attached/root 行构造当前 residual，统一完成 trail 赋值消去、gap 调整、满足/冲突检查。CS 已改为复用同一 helper，没有为 GCD 再建立一套 residual builder。
- GCD 直接复用 RoundingSat detached `ConstrExp::divideByGCD()`：对已饱和的当前行计算正系数 gcd，并把 degree 精确上取整。正式顺序为 `CS → GCD`；若单独消融 CS 导致输入尚未饱和，GCD 安全返回 no-change，不暗中代做 CS。
- Legacy 只统计可行 proposal，不发布 overlay；Bypass/Residual 通过现有 `SimpRows::set()` 发布单行版本。EqualityGroup 的两个 detached 方向分别规范化、通过一次 `setGroup()` 原子发布和撤销，即使只有一个方向变化也不会留下半更新。
- attached constraint、watch、allocator、solver logical ID 与 live `Reason` 均保持不变。专用 Reason 用例在原行完成传播后执行 residual GCD，核对 Reason/CRef/allocator 内容未变，并验证回跳移除 decision-scope overlay。因此本关仍是 counting residual-view commit，不是 solver physical replacement。
- cache 继续使用组件入口不可变快照；GCD 不刷新父 entry key。GCD 后新建组件通过既有动态 overlay/RowTemplatePool 读取规范化行，Residual cache 与完全不 lookup/store 的 Bypass 得到相同精确 MC。
- `-ablation` 保留一个入口：Basic=1、BICP=2、CS=3、SC=4，新 GCD=5。`Simplifier::run()` 中对应调用保留 `// GCD` 注释，并在一次 commit 后返回 `ROW_CHANGED`，由主循环重新传播和简化直至不动点。
- `gcd-test` 覆盖普通行、负文字、64 位大系数、等式双方向、CS→GCD、幂等、live Reason、回跳、Legacy view-only、消融与母版不可变；`run_gate_3b.py` 覆盖 `>=`、`<=`、`=`、组件、回跳及 20 个固定 seed 随机 exact MC oracle。Release 20/20、`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 20/20 通过（LeakSanitizer 仍因执行环境 ptrace 限制关闭）。
- 真实代码仍集中于 `core/simplify.h/.cc`，仅在 `Config.*`、`Counter.cc`、CMake 与测试中增加短开关、统计和验收入口，并已同步 `pbmc-mod/core`。未创建 GCD 专属源码文件或伪代码文档。
- 限制：overlay 仍不参与 RoundingSat 原生传播，且本关不创建/替换物理 Cardinality constraint；下一停止点仅为 3C detached cardinality 内容规范化与相同 residual-view/Reason/cache 契约验收。

### 6.3 关卡 3C：RoundingSat Cardinality normalization 接入（`Simplifier::card()`）

**结论：保留功能，不把它单列为 PBMC 新算法。** 源码已经确认：

- `ConstrExp::postProcess()` 在 detached row 上依次 remove/saturate、GCD、`simplifyToCardinality(true)`；输入约束和 learned constraint 本来就在 attach 前走这条路径。
- `simplifyToCardinality(true)` 是等价保持转换：满足条件时把当前行变成全 1 系数和相应 degree；递归 CS/GCD/Multi-row SC 改变 residual row 后可能出现根阶段没有的新机会。
- `ConstrExp::toConstr()` 在 `propCard` 开启且最大系数为 1 时创建专用 `Cardinality`；否则仍可能用通用 watched/counting 对象。因此“数学内容已是 cardinality”和“物理对象使用 Cardinality propagator”要分别记录。

PBMC 只写一个很薄的内部调用：在最新 detached row 上复用 `simplifyToCardinality(true)`，不复制判定公式。它没有独立研究开关；跟随 NormalizeA 自动执行。为了消融和定位，可记录 `cardinality_detected/content_changed/specialized_attached` 统计，并提供仅调试用禁用选项，但论文中不得将它包装成新提出的技术。

工程上仍保留独立 3C 验收，因为 commit 会改变系数内容，并可能改变 allocator 中的具体 `Constr` 类型、watch 布局和后续 Reason。禁止给已 attach 对象原地换 type 或系数；必须创建新版本并遵守第 9 节生命周期。对 equality，两个方向分别在 detached 状态调用，随后按 EqualityGroup 原子发布/撤销；cache identity 同时更新两边。

**测试**：验证 `3x+3y+2z>=5 ↔ x+y+z>=2`、非 cardinality 反例、负文字、`<=` 规范行、equality 两方向、`propCard` 开/关、Reason pin、GC、兄弟分支和 cache identity。比较每个完整赋值，且把 `postProcess()` 输出与 PBMC wrapper 逐字段对照。

#### 2026-11-26 Gate 3C committed residual view（PASS）

- 按项目的短命名约定实现 `Simplifier::card()`，正式顺序为 `CS → GCD → Cardinality → SC`，调用行标注 `// Cardinality`。实现只在统一 `CurrentRow` 产生的 active/open residual 上工作；未饱和行安全 no-change，不暗中代做 CS。
- detached 行仅调用 RoundingSat 原生 `sortInDecreasingCoefOrder()` 与 `simplifyToCardinality(true)`，没有复制其判定公式。成功后额外核对输出确为 saturated cardinality，再通过既有 overlay 发布；`3x+3y+2z>=5` 得到 `x+y+z>=2`。
- RoundingSat `postProcess()` 的 `removeUnitsAndZeroes()` 只消去其 unit 语义，不能代替递归 decision trail 的 RV。Gate 3C 测试先显式构造当前 residual，再将 `postProcess()` 输出与 `card()` overlay 按 literals、coefficients 和 degree 逐字段比较；两者完全一致。
- Legacy 只统计 proposal，不发布 overlay；Bypass/Residual 使用 `SimpRows::set()`。EqualityGroup 两个方向分别检测，并始终通过一次 `setGroup()` 原子发布/撤销；测试覆盖仅 lower 方向变为 cardinality、upper 内容不变的半边变化场景，仍保持同一 transaction。
- attached CRef、watch、allocator 内容、solver logical ID 和 live `Reason` 不变。本关不会调用 `toConstr()`，因此 `propCard` 开/关都不影响 residual 内容，也不会声称创建物理 Cardinality propagator；单测分别关闭/开启 `rs::options.propCard`，并在 live Reason 存在时强制 allocator GC，确认 CRef/Reason 正确搬迁且 overlay 仍按稳定 RowVersion 可读。
- cache entry 仍是组件入口不可变快照；Cardinality commit 不刷新父 entry key，新组件才从动态 overlay/RowTemplatePool 读取全 1 系数行。Residual 与 Bypass 的普通 MC 结果一致，回跳删除 decision-scope overlay，兄弟分支重新从母版构造 residual。
- `-ablation` 仍只有一个入口，新调试编号为 6（`Cardinality`）；它用于单项定位，不把 RoundingSat 已有转换包装为论文新算法。统计为 calls/rows/equality rows/changed rows/commits，刻意不提供 `specialized_attached` 成功数，因为本关禁止物理 attach。
- `cardinality-test` 覆盖正/负文字、64 位大系数、非 cardinality 反例、等式原子事务、GCD→Cardinality 联合循环、`propCard` 开关、live Reason、强制 GC、回跳、Legacy 与消融；`run_gate_3c.py` 覆盖 `>=`、`<=`、`=`、组件、兄弟分支/回跳、三种 cache 模式及 20 个固定 seed 随机 exact MC oracle。Release 22/22、`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 22/22 通过。
- 真实代码仍集中于 `core/simplify.h/.cc`，只在 `Config.*`、`Counter.cc`、CMake 和测试增加短开关、统计与验收入口，并已同步 `pbmc-mod/core`；没有创建规则专属源码或伪代码文档。
- 限制：这仍是 counting residual-view commit，overlay 不参与新的原生传播；下一停止点是把已冻结的 Pairwise Multi-row SC view-only 候选升级为一次一系数、提交前重验证的 residual commit，仍不替换 attached solver row。

### 6.4 关卡 3D：两行 Multi-row SC（`Simplifier::sc()`）

对当前作用域中的规范目标行

$$
C_i:a_j\ell_j+R_{ij}\ge k_i
$$

令 $G$ 为证明所用且不含目标行 $C_i$ 自身的活动前提。若能精确证明

$$
G\models R_{ij}\ge L_{ij},\qquad 0\le L_{ij}<k_i,
$$

则只把该目标系数替换为

$$
a'_j=\min(a_j,k_i-L_{ij}).
$$

此时 $G\land C_i$ 与 $G\land C'_i$ 完全等价：若 $a'_j=a_j$ 则没有改写；真正缩紧时 $a'_j=k_i-L_{ij}$。当 $\ell_j=0$ 时新旧两行相同；当 $\ell_j=1$ 时，$R_{ij}\ge L_{ij}$ 保证 $a'_j+R_{ij}\ge k_i$，而 $C'_i\Rightarrow C_i$ 显然成立。若 $L_{ij}\ge k_i$，则 $G$ 已蕴含整个目标行，只能产生 `ROW_REMOVED` 候选并交给约束阶段的独立删除验证。本关禁止用目标行自己证明 $L_{ij}$。

第一版将 `G` 限为**一条辅助行**，所以是目标行加辅助行的两行 Multi-row SC；这是 `PBMC_Pairwise_MultiRow_SC_Codex_Guide_v1.0_CN.md` 中可直接落地的部分。它不枚举三条以上辅助行组合，也不使用条件 $\ell_j=1$ 下的界。因为采用无条件界且 $L_{ij}<k_i$，新系数至少为 1，本关不会直接删掉一项或增加分量 split；收益来自更强传播、后续 GCD/Cardinality 或整行冗余。

#### 6.4.1 两个精确的非 LP 下界

辅助行写为 $H_L=\sum_t b_t h_t\ge k_h$。所有重复文字、互补文字与常数先按现有精确规范化处理，计算全程使用大整数/精确有理数，不经过 `double`。

1. **公共同极性文字界**。令 $I$ 为 $R_{ij}$ 与 $H_L$ 的相同文字集合，$P$ 为辅助行其余文字，$U_P=\sum_{t\in P}b_t$，$D=\max(0,k_h-U_P)$。若 $I\ne\varnothing$ 且 $D>0$，取

   $$
   \lambda=\min_{u\in I}\frac{a_u}{b_u},\qquad
   L=\left\lceil\lambda D\right\rceil.
   $$

   这是安全界，因为辅助行迫使公共部分贡献至少 $D$，而目标余项在每个公共文字上的系数至少是 $\lambda b_u$。辅助私有文字用最大贡献上界处理，因此支持集不必相同。

2. **通用精确差值界**。对候选 $\lambda=p/q\ge0$（既约整数），将负文字按 $\bar x=1-x$ 展开。由

   $$
   qR_{ij}=pH_L+(qR_{ij}-pH_L)
   $$

   以及 $H_L\ge k_h$，若仿射式 $qR_{ij}-pH_L=c+\sum_v d_vx_v$，则其布尔盒域精确最小值为 $m=c+\sum_v\min(0,d_v)$，从而

   $$
   L=\max\left(0,\left\lceil\frac{pk_h+m}{q}\right\rceil\right)
   $$

   是安全下界。候选比例首版取 `1` 与共享同极性文字的系数比，排序去重后按固定上限截断；`λ=0` 只能给出 0 下界，对已经过 CS 的目标系数不会产生额外缩紧，因此实现不枚举它。不同候选得到的下界取最大值，**不能相加**。相反极性、不同支持集和辅助行含目标变量均由同一仿射展开处理。

公共文字法是便宜过滤器，通用差值界是更一般的精确后备。候选由 frozen occurrence 的保守超集产生，再按当前 active row、scope、revision 和真实 residual 内容过滤；使用 top-Q、pair/nnz/大整数预算时，只允许漏掉可选缩紧，不允许接受未经完整计算的界。

#### 6.4.2 提交、依赖和终止

- 一个 proof 只提出一个 `(target row, target term, helper row, L)`。提交前重新读取最新 target、确认 helper 当前仍 active/open，并从当前 trail 下的 immutable attached helper 母版完整重算；成功后一次只改**一个系数**，立即使该目标行的其余 proposal 失效，递增 revision，并重新执行传播与 `CS→GCD→RoundingSat cardinality normalization`。若目标属于 equality，两个方向的 group staging、identity 和 undo 必须原子更新，即使另一方向内容未变化也要记录同一 group revision。
- 禁止把多个“分别安全”的系数同时提交。反例 `5x+5y+5z>=6; x+y+z>=2` 中，每个系数相对旧行都可单独 `5→1`，但三个一起改成 1 会把模型数从 4 变成 0；逐个提交并重算不会犯此错误。
- 派生行依赖辅助行继续有效。辅助行必须是 frozen 原行，或其完整 proof dependency closure 不含当前目标行；禁止目标↔helper 的循环强化。辅助行若要失活、删除或换 scope，必须先撤销派生版本或在当前保留系统中重新证明；不能删除 helper 后孤立使用旧重写。
- 非 LP 规则自身只返回 `UNCHANGED/PROPOSED/INVALID/BUDGET` 等内部结果；只有完成 proof、overlay、solver/ComponentManager 同步后，主入口才返回 `ROW_CHANGED/ROW_REMOVED`。它不直接产生 Reason 或真实节点 `CONFLICT`。
- 每次真缩紧都使正整数系数势函数严格下降，所以在固定状态和有限预算下终止。回溯恢复旧版本后，revision/scope 必须避免 ABA 复用。

**固定验收例**：

- `8x+3y+2z>=5; y+z>=1`：目标 x 的 `8→3`，完整系统改写前后都是 4 个模型；helper 必须保留。
- `8x+4y+3z+2w>=6; 2y+2z+t>=3`：目标 x 的 `8→3`，支持集不同，前后都是 13 个模型。
- `10x+3y+2z+4w>=7; y+z+w>=2`：精确差值界得到余项下界 5，x 的 `10→2`，前后都是 6 个模型。
- 无辅助行的 `8x+3y+2z>=5` 只能先由 CS 得到 `5x+3y+2z>=5`，不得冒充 Multi-row SC 得到 `8→3`。
- 另测 helper 删除、相反极性、批量提交反例、兄弟分支、强回跳、等式展开、`>2^53`/`>2^63` 和预算耗尽；小实例必须比较**完整模型集合**，不能只比较模型数或 SAT。

本关仍遵循 view-only → committed rewrite 两步验收。实际提交前必须通过 residual cache、Bypass oracle、overlay、Reason 生命周期和分量一致性关卡；首版无条件 Multi-row SC 不宣称直接增加 split。

#### 2026-11-26 Gate 3D committed residual view（PASS）

- 正式短接口为 `Simplifier::sc()`，调用顺序保持 `CS → GCD → Cardinality → SC`，调用行标注 `// SC`。目标读取最新 `CurrentRow` residual overlay；helper 先要求当前行仍 active/open，再从 immutable attached 母版按当前 trail 构造 residual 并局部饱和。这样 helper proof 不依赖其他派生 overlay，不需要另造 dependency graph，也不会形成 target↔helper 循环；helper 本身始终保留。
- 实现使用精确大整数仿射差值下界。候选比例为 `1` 和公共同极性文字的精确系数比，排序去重后最多 4 个；每个 target 最多 8 个 helper、每节点最多 128 对、总工作量最多 200000。支持相反极性和不同支持集；首版没有单独实现公共文字快速路径、共享常数时间差分、三行联合、条件式 SC、SC-LP 或系数删零。
- 一个 proposal 只保存 target/helper 的稳定 `RowVersionID`、目标文字和精确比例。Bypass/Residual 提交前重新获取最新 target 与 frozen helper，并完整重算下界；一次只改一个系数，随后立即返回 `ROW_CHANGED`。主循环重新进入传播和 `CS→GCD→Cardinality→SC`，因此不会把相对旧 target 分别安全的多个系数批量写入。
- Legacy 保持 view-only，只记录 proposal，不发布 overlay；Bypass/Residual 通过既有 `SimpRows::set()` 提交。EqualityGroup 通过一次 `setGroup()` 原子发布两个方向，共享 transaction；回跳按 decision-level undo 恢复。cache entry 仍是组件入口不可变快照，父 entry 不被 commit 改写，新子组件由动态 overlay 构造 residual key。
- attached `Constr/CRef`、allocator 内容、watch、logical ID 和 live `Reason` 全部保持不变。单测先让 attached 行成为非根赋值的 Reason，再执行 SC，确认只出现 overlay；回跳后 overlay 消失而原 Reason/母版生命周期仍合法。本关不创建物理新约束，overlay 也不参与 RoundingSat 的新传播。
- `sc-test` 覆盖公共同极性、负文字、不同支持、精确差值、64 位大系数、无 helper/无有效界、一次一系数批量反例、EqualityGroup 原子事务、live Reason、回跳、Legacy 与消融。可执行批量反例使用经根规范化仍稳定的 `5x+5y+5z+w>=7; x+y+z>=2`：首个系数只能单独 `5→2`，同时把三个系数写成 2 会改变完整模型集合。
- `run_gate_3d.py` 对固定例逐项比较完整模型集合，并覆盖 `>=`、`<=`、`=`、组件/回跳、Legacy/Bypass/Residual、20 个固定 seed 随机 exact MC oracle；SC 开关关闭时 calls=0，启用时检查 proposal、revalidation 和 commit 统计。Release 22/22、`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 22/22 通过。
- 真实代码仍集中在 `core/simplify.h/.cc`；`Counter.cc` 只增加 revalidations/changed rows/commits 统计，CMake 和既有 Gate 3D 测试更新为 committed 命名，并已同步 `pbmc-mod/core`。没有创建规则专属源码或伪代码文档。
- 限制：这是普通无权 exact MC 的 counting residual-view commit，不是 solver physical replacement；因此当前直接收益只体现在后续 residual 分解/cache/规范化，不能声称已增强原生传播。下一停止点是 Gate 4A `Simplifier::rir()`，不得顺带进入 RPR/RSR/RUP 或 LP。

---

## 7. 关卡 4：约束简化——逐个实现

### 7.1 BRS：合并 BasicCheck 与满足行 RIR（`Simplifier::brs()`）

- 两项职责在同一基础函数内完成：先审计整个当前组件的 attached 原行，确认原生 UP 没有遗漏冲突或蕴含；再将当前有效行 `gap<=0` 的结论转成可回溯 inactive mask。审计异常 fail-closed，不伪装成数学规则命中或新的冲突学习路径。
- 无 overlay 时复用刚算出的满足状态；有 overlay 时必须读取真实当前 residual，不能用原行的状态替代。无需 `RowCheck` 中间容器或第二次 RIR 调度。
- 一次最多提交一条 standalone 行或一个 EqualityGroup；等式方向同一事务发布，Reason、attached 行及 solver 分配不变。不能永久删除只在当前分支满足的行；undo 后恢复。
- 只有一个消融开关：`-ablation=1` 关闭 BRS；RIR-LP 保留为独立的跨行冗余证明技术，不属于这次合并。完整当前编号见 17.10。

**验收**：满足行不连接分量，回跳后恢复；不重复计算已有 split、自由变量因子或计数收益。BRS 在阶段 I、BICP 之前运行；后续规则提交后立即返回，下一轮重新执行 BRS。

#### 2026-11-26 Gate 4A scoped active mask（历史 PASS，接口/编号已由 17.10 替代）

- 对规范 Boolean PB residual `sum(a_i*l_i)>=gap`，未赋值文字的独立区间最小贡献为 0，因此 EDPLLSim 的 interval RIR 在这里精确退化为 `gap<=0`：当前 trail 已经单独满足该行。`Simplifier::rir()` 只消费这一状态；`gap>available` 仍属于原生传播/冲突分析，不由 RIR 返回新的 `CONFLICT`。
- 新增短共享读取 `effective()`：它返回未按 trail 消元的最新 overlay/母版内容与 active 状态；原 `current()` 在其上构造当前 residual。RIR 用 `current()` 证明已满足，用 `effective()` 原样 staging 内容，因此提交只改变 active-mask，不夹带系数、gap 或文字改写。
- 正式顺序为 `CS → GCD → Cardinality → SC → RIR`，调用行标注 `// RIR`。每次调用最多提交一条 standalone 行或一个 EqualityGroup；等式两个方向以一次 `setGroup()` 事务发布，其中当前已满足的活动方向置为 inactive，未满足方向及 ROOT_TRUE sibling 保持原状态。
- Legacy 只记录 proposal，不发布 overlay；Bypass/Residual 返回 `ROW_REMOVED`，主循环重新进入传播与简化。active-mask 按 decision level 进入现有 `SimpRows` undo；非根回跳恢复父 scope，兄弟分支不会继承上一分支的满足状态。
- attached `Constr/CRef`、allocator、watch、solver logical ID 和 live `Reason` 全部不变。等式单测让一个方向成为传播 Reason 后再原子失活两个已满足方向，确认 Reason 仍引用原 attached 行；回跳后 overlay 两边同时撤销。
- `ComponentManager::searchComponent()` 和 `referenceKey()` 在 RIR 前已经按相同 trail 检测 `gap<=0` 并跳过满足行，所以 RIR 前后的分量、cache key 与稳定搜索统计相同。本关的工程收益是显式、可撤销的 active 状态，供后续 RPR/RSR/RUP 统一过滤；不把已有动态过滤重复统计成新 decomposition。
- `-ablation` 仍是单一入口，新增调试编号 7（RIR）。统计为 calls/rows/equality rows/proposals/removed rows/commits；所有旧 Gate 的单项测试都显式禁用 ID 7，避免新规则污染历史消融。
- `rir-test` 覆盖正/负文字、真正 open 反例、standalone commit、EqualityGroup 原子事务、live Reason、attached 内容不变、Legacy、Bypass、Residual、ablation、cache key 等价和回跳恢复。`run_gate_4a.py` 覆盖 `>=`、`<=`、`=`、桥接行、组件/回跳、三种 cache 模式及 20 个固定 seed 随机 exact MC oracle；Release 24/24、`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 24/24 通过。
- Sanitizer 首轮发现专项测试把根层已蕴含的 `x1` 再次 `decide(1)`；修正为无根蕴含的 `x1+x2+x3>=2` open 反例后全套通过。该失败属于测试夹具错误，没有关闭断言或改写原生传播。
- 真实算法仍只在 `core/simplify.h/.cc` 增加 `rir()`；`Config.*`、`Counter.cc`、CMake 与测试仅增加同一个消融编号、统计和验收入口，并已同步 `pbmc-mod/core`。没有创建规则专属源码或伪代码文档。
- 限制：本关只删除“当前赋值已经满足”的单行，不证明由其他保留约束蕴含的冗余，也不永久删除 attached solver row。canonical 平行/正比例行删除属于下一 Gate 4B RPR；一般双行蕴含属于 RSR，传播证明属于 RUP。

### 7.2 关卡 4B：RPR（`Simplifier::rpr()`）

- 将 canonical 后的相同 LHS（相同 literal/系数，不仅 support 相同）约束分组，保留最大 RHS 的 `>=` 约束，删除较弱行。正比例缩放要经过精确整数归一化。
- `same LHS`, `different RHS` 简单例：`2x+2y>=2` 与 `x+y>=1` 规范化后重复；`x+y>=2` 蕴含 `x+y>=1`，应保留前者。
- 对互补方向，不得把不一致等式当作普通平行冗余删除；检查约束方向和 canonical literal polarity。
- hash 只筛选 bucket；**完整行内容+degree 精确比较**后才能删除。任何写入 overlay 的删除要通过“当前其余保留公式蕴含目标行”验证。

**验收**：行重排/哈希碰撞/取反文字/多 RHS/等式展开测试；无 false delete；活动行数、residual cache identity 与回跳恢复正确。RPR 的正比例行具有相同 literal support，保留行仍连接相同变量，因此 **RPR 本身不应被要求增加分量数**；删除不同 support 的桥接冗余行并产生新分量属于下一关 RSR 的验收范围。

#### 2026-11-26 Gate 4B RPR（PASS）

- `Simplifier::rpr()` 在原生传播不动点、RIR 之后运行，调用行标注 `// RPR`。它只扫描当前 top component 中 active 且 open 的最新 residual 行；不读取已失活行，也不修改 attached `Constr/CRef`、watch、allocator 或 `Reason`。
- 对每行的正系数向量取精确 GCD `g`，按 signed literal 排序后构造 primitive LHS，并把阈值变为 `ceil(rhs/g)`。因为 primitive LHS 在布尔赋值上取整数值，`gL>=rhs` 与 `L>=ceil(rhs/g)` 完全等价；同 primitive LHS 中阈值较大的行蕴含较小者，阈值相同则固定保留较小 `RowVersionID`，从而禁止两条等价行互相删除。
- bucket hash 只编码排序后的 signed-literal support，故不同系数但相同 support 会故意进入同一 bucket；候选仍须比较完整 primitive `(literal, coefficient)` 向量。提交前重新读取 target/helper 并再次验证 LHS、阈值、版本 tie-break 和 EqualityGroup 身份，hash collision 不能直接成为删除证明。
- 每次调用最多删除一个方向。standalone 通过 `SimpRows::set()` 失活；等式方向通过现有 `setGroup()` 与 sibling 一起原子发布，但 sibling 的 content/active 原样保留。同一 EqualityGroup 的两个方向禁止互为 helper；重复 equality group 可逐次由同方向的另一组证明，两个方向仍各有独立证明且每次事务可回跳。
- Legacy 只统计 proposal，不重验、不写 overlay；Bypass/Residual 才返回 `ROW_REMOVED`。新的 ID 8 继续复用唯一 `-ablation` 入口；统计为 calls/rows/equality rows/pairs/proposals/revalidations/removed rows/commits。所有旧单项 Gate 已显式禁用 ID 8，保持历史消融隔离。
- `rpr-test` 覆盖多 RHS 强弱链、正比例与行重排、负文字、真实 hash 同桶但不同系数反例、decision-scope commit/rollback、attached/Reason/allocator 不变、重复 EqualityGroup 原子事务、Legacy/Bypass/Residual 与 ablation。`run_gate_4b.py` 覆盖 `>=`、`<=`、`=`、分支才可能平行的行、三种 cache 模式和 20 个固定 seed 的重排重复行，并逐例与独立穷举 MC oracle 对照。
- Release 26/26 通过；`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 26/26 通过。`core/{Config,Counter,simplify}.*` 与 `pbmc-mod/core` 对应文件逐字节一致。
- 实现中确认：RoundingSat 在 canonicalization 时可能先饱和系数，使某些“原输入正比例”行不再具有相同 canonical LHS；此时 RPR 正确地 no-change，一般蕴含留给 RSR，不能放宽完整 LHS 判等来制造 false delete。RPR 删除前后保留行 support 相同，因此只减少活动行与 residual key 体积，不会新增 component split。
- Gate 4C 审计补充了依赖保护：RPR helper 现在也必须是本作用域无 overlay 的 attached 母版行；target 仍可读取最新 residual。专项测试人为给强平行 helper 发布 active overlay，确认 RPR 不会让可能依赖其他行的改写结果反向删除其证明前提。

### 7.3 关卡 4C：Generalized RSR（`Simplifier::rsr()`）

- 先实现传统 support subset 规则的精确 PB 充分条件，再实现“一般系数/极性/不同 RHS 的双行差值活动界”扩展；每一层单独验收。
- 对 `C_i:L_i>=k_i`（保留）与 `C_j:L_j>=k_j`（拟删），若能证明

$$
\min_{x\in\{0,1\}^n}(L_j-L_i)\ge k_j-k_i,
$$

则 `C_i` 蕴含 `C_j`，可删 `C_j`；允许有常数项和正负文字，按逐变量有符号系数计算最小值。带正比例的版本另作为增强选项，不与基础版同时改。
- 示例 `3x+2y>=3` 蕴含 `4x+3y+z>=3`；反例 `3x+y>=3` 与 `x+3y>=3` **互不蕴含**，不得删。
- 在某当前公式中按顺序删除时每次证明基于“尚保留的其余约束”；禁止两条互相蕴含的行在同一批次都因对方存在而被删。
- 当前 overlay 尚未携带 Multi-row SC 的显式 proof-dependency stamp。为避免“SC 用 B 改写 A，随后又用 A 删除 B”的循环论证，首版 RSR 只允许**本作用域没有 overlay 的 attached 母版行**作为 helper；target 仍读取最新 residual 内容。CS/GCD/Cardinality 的独立等价 overlay 也会被保守排除为 helper，宁可少删不能 false delete。以后若要放宽，必须先增加可回跳的传递依赖并证明 helper 删除后仍有非循环前提链。
- 不把“RSR 调用成功”自动等同于新增 decomposition；实际测新连通分量的变化。

**验收**：精确 entailment oracle、反向极性、不同 RHS、固定候选对/文字预算、提交前重算、undo、普通 MC、缓存 Bypass。一般不同-support 蕴含不存在类似 RPR 的“同 LHS hash”必要条件，首版不得为了建桶而漏掉合法候选；以后增加索引必须保持完整性并以全对扫描作 oracle。

#### 2026-11-26 Gate 4C Generalized RSR（PASS）

- `Simplifier::rsr()` 在 `RIR → RPR` 之后运行，调用行标注 `// RSR`。对 helper `L_h>=k_h` 和 target `L_t>=k_t`，将正文字 `a*x` 与负文字 `a*(1-x)` 精确转换为“常数 + 变量系数”，计算 `L_t-L_h` 的每变量独立布尔最小值；仅当该值不小于 `k_t-k_h` 时接受 `helper ⇒ target`。所有运算使用 `rs::BigVal`，不做浮点或机器整数乘法判定。
- 首版只允许当前作用域没有 `SimpRows` overlay 的 attached 行作为 helper，target 使用最新 active/open residual。这个保守条件阻断 Multi-row SC/RPR/RSR 之间的循环证明；CS/GCD/Cardinality 的独立等价 overlay 也暂时被排除为 helper，属于少命中而非正确性缺口。
- 每轮枚举无序行对，两个方向分别精确检查；若互相蕴含，固定保留较小 `RowVersionID`。同一 EqualityGroup 的 sibling 禁止互为 helper，每次只删除一个方向，提交前重新读取并重算证明。RPR/RSR 共用短方法 `deactivate()`，standalone 用 `set()`，equality 用 `setGroup()` 原子发布，不复制两套 active-mask 代码。
- 固定预算为每次最多 4096 个行对、200000 个文字工作量；耗尽返回 `BUDGET`，主搜索照常进入分解，绝不把 UNKNOWN 当冲突、无解或“目标不冗余”。Legacy 只记录 proposal；Bypass/Residual 才重验并返回 `ROW_REMOVED`。
- 新增唯一消融编号 9（RSR）；统计为 calls/rows/equality rows/pairs/checks/proposals/revalidations/removed rows/commits/work/budgets。所有旧 Gate 显式禁用 ID 9，保持既有单项消融隔离。
- `rsr-test` 覆盖 support 子集、一般系数、负文字、不同 RHS、系数/极性反例、EqualityGroup 单方向原子失活、live Reason target、attached CRef/allocator 不变、decision rollback、Legacy/Bypass/Residual、ablation、overlay helper 循环阻断，以及同一状态下 bridge 删除前 1 个组件、删除后 2 个组件。
- `run_gate_4c.py` 覆盖 `>=`、`<=` 经前端 canonicalization 后的 signed literal、`=`、bridge、两类 false-delete 反例、三种 cache 模式和 20 个固定 seed 的不同-support 冗余行；每例与独立穷举普通 MC oracle 对照。bridge 的 exact MC 为 12。
- Release 28/28 通过；`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 28/28 通过；`core/{Config,Counter,simplify}.*` 与 `pbmc-mod/core` 对应文件逐字节一致。
- 限制：当前差值全局最小值是精确计算的**充分条件**，但不是完整 PB entailment 判定；证明失败只能 no-change。需要联合传播才能发现的冗余属于下一关 RUP。显式传递 proof-dependency stamp 尚未实现，因此 overlay helper 保持保守禁用。

### 7.4 关卡 4D：RUP（`Simplifier::rup()`）

目标是证明目标约束被**其余保留约束**蕴含。对 `C:sum a_i*l_i>=k`，`U=sum a_i`，它的精确布尔否定为

$$
\neg C:\sum_i a_i\bar\ell_i\ge U-k+1.
$$

- 构造**临时独立的 propagation/proof context**：从活动集合去除目标 `C`，加入 `¬C`，执行 RUP 的 UP 闭包；冲突则允许删除；没有冲突或预算耗尽只表示**RUP 未证明**，不能判定该行非冗余。
- 禁止借助目标行本身、由目标行派生且失去独立证明的 learned constraints 或两条同时删除的行形成循环论证。使用干净的当前保留公式/证明依赖集合。
- 递归局部冗余只在当前 scope 有效，提供 active-mask、undo 和完整 proof；原 solver 中仍可能保留原行作 propagation，必须检查跨组件语义和冲突分析。
- 样例：`x+y>=1`, `x+~y>=1` 蕴含 `x>=1`；删除目标行 `x>=1` 后用 `~x>=1` 进行 RUP，传播导出 `y` 与 `~y` 冲突。
- 后续可探索 PBCounter DeleteConstraint 的 ADD 假路径，但与 RUP 是不同实现，不属于本关。

**验收**：有证明删除、无证明不删、目标行依赖污染、含负文字/等式/当前分支、deep undo/非顺序回跳、普通 MC 全通过。

#### 2026-11-26 Gate 4D RUP（PASS）

- `Simplifier::rup()` 在 `RIR → RPR → RSR` 后运行，调用行标注 `// RUP`。目标使用当前 active/open residual；对 `C:sum a_i*l_i>=k` 精确构造 `neg C:sum a_i*~l_i>=sum(a_i)-k+1`，系数和与 degree 使用 `rs::BigCoef`，不做浮点判断或 `long` 累加。
- 每次检查创建一个函数局部 `ProofSolver : rs::Solver`，不增加新命名空间或长期公共对象。proof context 先复制当前 trail 为根 unit，再装入当前 top component 中除 target 外、没有 `SimpRows` overlay 的 active/open attached 母版行，最后加入 `neg C`；不复制 solver learned constraints，不使用 target 自身，不作 decision、完整 SAT 搜索或冲突学习。只有 RoundingSat 原生 UP 在加入精确否定时冲突才得到 RUP 充分证明。
- proof context 完全独立于主 solver；RoundingSat 的全局 `rs::stats` 在每次 proof 前保存、退出时恢复。专项测试逐项核对主 trail、Reason、constraints 数量、attached CRef/ID 和 allocator 位置不变。即使 target 仍是某个当前赋值的 live Reason，也只发布 residual inactive mask，不销毁或原地修改 attached constraint；回跳继续由既有 `SimpRows::undo()` 恢复。
- 首版固定每次最多检查 32 个 target、累计 200000 个 trail/row literal 工作量；初次 proof 与提交前重新收集/复验都计入预算。目标数、工作量或复验预算耗尽返回 `BUDGET`，按 UNKNOWN 进入正常分解，不返回冲突、不删除行。每次最多提交一个 target；Legacy 只记录 proof proposal，Bypass/Residual 才复验并调用共用 `deactivate()`。
- EqualityGroup 仍按单方向证明、双方向同 transaction 原子发布 active 状态；`rup-test` 覆盖联合传播可证、不可证、负文字、一般系数、等式单方向、overlay helper 阻断、learned-constraint 污染阻断、当前分支、二层非顺序回跳、live Reason、预算 UNKNOWN、Legacy/Bypass/Residual 和消融编号 10。
- `run_gate_4d.py` 覆盖 `>=`、规范化后的 `<=`、`=`、当前分支、不可证反例、三种 cache 模式和 12 个固定 seed 的 signed-literal 联合传播实例；全部与独立穷举普通 MC oracle 对照。所有旧 Gate 显式禁用 ID 10，Gate 2A 的非法编号检查相应移到 11。
- Release 30/30 通过；`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 30/30 通过；`core/{Config,Counter,simplify}.*` 与 `pbmc-mod/core` 对应文件逐字节一致。
- 限制：RUP 冲突是可靠的蕴含充分证书，但 UP 不完备，未冲突只能 no-change。为避免 Multi-row SC/RPR/RSR/RUP 的循环证明，任何 active overlay 行仍不能作为 helper；proof context 只读取当前 top component 的干净母版行和当前 scope trail。当前仍是 counting residual-view 失活，不是物理删除 solver constraint，也不支持 PMC/WMC/WPMC/d-DNNF。

### 7.5 Equality-specific Simplification（`Simplifier::equality()`，独立扩展）

这是一项独立增强，不等于第 1.4 节的强制 Equality-aware 兼容层。通用规则即使关闭本方法，也必须正确处理 equality 的两个方向。

Equality-specific 首次实现前必须在本指南中回答“相比分别处理两个方向，联合处理实际新增了什么可证明简化”。第一版只允许研究：两个方向联合得到的更紧活动界、EqualityGroup 整体冗余证明、两个方向的成组 canonical replacement。暂不做变量代换、Gaussian elimination、消元或改变自由变量计数。

- 删除整个 equality 必须在排除该 group 两个方向后，分别精确证明保留系统蕴含 lower 与 upper；不得用 sibling 互相证明后同时删除。
- 成组改写一次生成两个新不可变 row version，并以一个 undo marker 发布；任一方向 proof/attach/cache staging 失败则整组回滚。
- 若精确定义与小实例不能显示超过“两个普通 `>=` 行分别运行现有规则”的新增效果，则该技术保持未实现，不为凑技术数增加重复 pass。

#### 2026-11-26 Gate 4E 独立增益审计（NOT IMPLEMENTED）

- 当前 `EqualityGroup` 已把 `L>=b` 与精确 canonical upper 作为两个同时活动的普通行交给原生 UP、BICP 和 RUP；证明外部 target 时，RUP 的隔离 context 会同时装入两个方向。所谓“联合传播得到更紧界”没有新增 proof system，只是重复调用现有 RoundingSat UP。
- CS、GCD、Cardinality 和 Multi-row SC 对某一方向产生改写时，已经通过 `setGroup()` 把该方向的新内容与 sibling 当前内容放进同一 transaction；另一个方向随后按同一通用规则处理。额外的“成组 canonical replacement”入口不会得到不同模型集合或更强结果。
- 整个 equality 冗余也不需要新规则：现有 RUP 先在排除 lower 的 context 中证明 lower，再在 lower 已 inactive、排除 upper 的 context 中仅用外部保留公式证明 upper。`count_main()` 对每次 `ROW_REMOVED` 立即回到传播/简化循环，两个方向都处理完之后才进入分解/cache，因此不存在中间单方向状态被缓存的问题。
- 实证实例 `x1+x2=1`，外部两对约束分别联合推出 `x1` 与 `~x2`；RUP-only residual 运行得到独立穷举 MC=16、PBMC exact MC=16、proofs=2、removed rows=2、commits=2。第二个方向的证明发生在第一个方向已 inactive 后，排除了 sibling 循环证明。
- 在现有禁区外能找到的真实新增能力只有用等式做变量代换/消元、Gaussian elimination、或向目标加入等式的有符号倍数以改变 support；前两者被本关明确禁止，后者属于更一般的 Multi-row SC/SC-LP 而不是独立 equality pass。
- 结论：不新增 `Simplifier::equality()`、配置编号、统计或测试源码；保留 Equality-aware 通用基础设施。若以后放开变量代换/消元，必须作为新的独立设计关重新证明自由变量计数、Reason、分量和 cache 语义，不能复用本次 `NOT IMPLEMENTED` 结论作为授权。

### 7.6 SB-LP、SC-LP、RIR-LP 已按独立关完成

**代码阅读与数值安全**：`#ifndef PBMC_USE_GLPK` 是编译期选择：没有启用 GLPK 时该方法 no-change；`#ifndef PBMC_SIMPLIFY_H` 是头文件防重复包含；`#ifndef NDEBUG` 是调试不变量检查，三者都不是 GLPK 返回后的数学验证。真正的 LP 复核是 `exactCheck()`，GLPK 启用后的 Release 同样执行，不受 NDEBUG 关闭。PBMC 先以精确整数处理负文字常数、合并项、RHS 和绝对系数和，保守要求转为 double 的模型/目标量处于连续整数精确范围 `|z|<=2^53`；不满足则跳过该 LP 机会，不改变原始 PB 数值。GLPK 的近整数目标只是候选，必须由隔离 RoundingSat 的反向假设检查通过才提交；SC-LP/RIR-LP 的证明排除目标，不能循环自证。GLPK infeasible、超时、UNKNOWN 或未通过精确检查均不能直接固定变量、删行或令主分支计数为 0。这里修的是数值可信边界，不是用增加 EPS 代替证明。

**维护复核（2026-12-01）**：12 项技术的实现定义前均补齐短标签，统一 `run()` 入口亦有框架标签，调用处原标记保留；公共 helper 不冒充独立技术。该次仅增加注释/阅读说明、不改算法或额度，普通 Release 37/37、GLPK Release 43/43 通过，源码镜像同步。日志 `/tmp/pbmc-labels-{default,lp}-tests.log`。

三个 LP/MIP 增强已在结构简化与 residual cache 之后按 Gate 5-LP-1/2/3 分别完成，代码仍统一放在 `simplify.cc/.h`，共享同一组 GLPK 建模、状态、整数 representability guard 与隔离 exact checker。普通构建继续默认关闭 `PBMC_USE_GLPK`；启用后分别由同一个 `-ablation` 的当前 ID 10/11/12 控制（历史编号已随 BRS 合并迁移）。不能据此预设它们优于 BICP、Multi-row SC、BRS 或 RUP，实际收益留给后续实验与 Adaptive K。

---

## 8. 结构规则需要时再加入的增量状态与预算

### 8.1 三个不同概念

- `changed`：**已经提交**的新赋值、等价行改写、有效删行/失活所产生的数学进展；只读 cache normalization 不是 committed rewrite。
- `dirty`：旧活动界、gap、签名、候选检测可能失效，需要重新检查；dirty 不保证会有新化简。
- `revision`：一次具体状态的身份；约束内容、有效作用域或影响该规则的前提变化后递增/生成新身份；回溯不能复用同一个 revision 解释不同的行（防 ABA）。

### 8.2 为什么多行删除/蕴含规则要跟踪依赖

Multi-row SC、SC-LP、RPR、RSR、RUP、Equality-specific 或 RIR-LP 若用其他保留行证明目标改写/删行，那么辅助行变化或失活后，旧证明可能失效。首版直接复用 ComponentManager 已有 frozen occurrence 作为保守超集，过滤 inactive row/removed term；必要时再增加轻量 dependency stamp，不先复制 `var → rows`。CS/GCD/RoundingSat cardinality normalization 是单行等价规范化，不产生辅助行依赖，但 equality group commit 仍要同步两个方向的版本。

### 8.3 事件调度流程

当前仍未建立统一 dirty 调度器。后续赋值应通过既有 occurrence 唤醒相关行；改写记录 revision/undo 并唤醒相关 target；回跳恢复后重建有效 dirty 状态。不得把本节设计当作已存在的接口。


一个共享 dirty 位图先保证正确性，各阶段在自己的 pass 中读取后由节点循环统一清理；不要让某条规则提前清掉其他规则需要的信息。只有重复蕴含检查成为真实开销后，才记录 `(target, target_rev, helper, helper_rev, scope)` 跳过无变化重试。预算归当前节点，不因外层 repeat 重置。

### 8.4 工作量上限（先用固定参数，后期自适应）

- 每节点 BICP 最大候选变量数、双向 probe 次数和传播访问数；
- Multi-row SC 与 RSR 每行/每节点最大 pair 比较数、nnz 和精确有理运算量；
- RUP 每节点最大目标行数、UP 访问数；
- SB-LP 每节点最大候选变量/MIP 次数，SC-LP 与 RIR-LP 最大目标行/目标系数/MIP 次数；
- 单节点、整实例总体时间或工作上限；
- 执行结束标记 `complete_fixpoint` 或 `budget_limited`，不把预算耗尽误说成理论不动点。

**注意**：候选选择、候选数、探测/MIP 时间本身也属于成本统计。`m^2` 行比较可通过 occurrence、签名和 top-Q 候选降低，但“平均复杂度下降”必须由真实测量支持。

当前已实现预算如下：

- BICP：最多 32 个候选变量、每个方向 probe work 最多 50000、每节点累计最多 200000；因此最多启动 64 次双向 probe，实际可因工作量提前结束。
- SB-LP：最多 16 个候选变量、32 次 MIP 调用、50000 个 residual 输入文字工作量；每个 GLPK simplex 与 intopt 各设 50 ms 上限。隔离 exact checker 最多接收 64 个局部变量、单次 0.05 秒、每节点累计最多 200000 确定性输入工作量；任一上限耗尽只返回 `BUDGET`/no-change。
- SC-LP：最多 8 个目标行、32 个目标项/32 次 MIP、50000 个 residual 输入文字工作量；当前分量最多 64 个未赋值变量。每个 GLPK simplex 与 intopt 各设 50 ms，上界候选的隔离 exact checker 单次 0.05 秒、每节点累计最多 200000 确定性输入工作量。超限、超时、UNKNOWN、不可精确表示或证明失败均不提交；一次成功调用最多提交一个系数或失活一个目标行。
- RIR-LP：最多 8 个目标行/8 次 MIP、50000 个 residual 输入文字工作量，当前分量最多 64 个未赋值变量；每个 GLPK simplex 与 intopt 各设 50 ms。隔离 exact checker 单次 0.05 秒，每次调用累计最多 200000 个输入与确定性 proof work；每次成功调用只失活一个目标方向，下一轮重新收集活动行并重新建模。超限、超时、GLPK infeasible/UNKNOWN、数值不可精确表示、base-UNSAT 或 exact proof 未通过均不提交。
- Pairwise Multi-row SC：最多 8 个 helper、128 个候选 pair、每对最多 4 个 ratio，累计最多 200000 个精确检查工作量；提交前复验也必须留在预算内。
- Generalized RSR：每次最多 4096 个无序行对，两个蕴含方向分别检查，累计最多 200000 个 helper/target 文字工作量；复验另计预算。
- RUP：每次最多检查 32 个 target、累计最多 200000 个输入文字工作量。一次 proof 的确定性费用是当前 trail 长度、target 文字数及全部可用无 overlay 母版 helper 文字数之和；提交前重新收集并复验时再计一次。当前这是输入规模预算，不是墙钟预算，也不能在一次 RoundingSat `runPropagation(true)` 内按 watch 访问硬中断。
- Basic、CS、GCD、Cardinality、RIR 是单次线性或单行操作，当前不设独立预算；RPR 通过同 LHS hash 分桶限制实际比较，但尚无硬预算，若以后放宽为一般候选扫描必须补充 pair/work 上限。

---

## 9. Reversible Overlay、Reason、RoundingSat 与分解一致性

### 9.1 四层事实源

1. `FrozenFormula`：ComponentManager 初始化时复制的不可变原始约束与局部 ClID；
2. `SolverFormula`：RoundingSat 中已 attach 的 `Constr`、watch、slack、Reason、learned；
3. `ResidualOverlay`：当前 decision scope 中已证明等价的行改写、失活、局部公式身份、依赖与 undo；
4. `Counting/Cache`：当前普通 MC 作用域、ComponentKey、缓存 value 与分支/分量作用域。

**硬约束**：四层的语义必须一致。只改 RoundingSat 不改 ComponentManager，可能无法获得分解收益；只改分解图而不保留有效的证明前提，可能产生错误分解；只改 overlay 后还使用旧 key 可能误命中。

### 9.2 具体要求

- 实际 rewrite 必须与当前作用域原公式**等价**，且在本作用域始终保留其依赖前提；如果用添加全局被蕴含的 constraint 代替一部分结构 rewrite，应保证添加的是原公式的真正 consequence。
- **不原地修改或释放仍可能作为 Reason 的 attached `Constr`**。结构改写先生成新版本；旧版本的传播、watch、Reason 和回收按下一节生命周期处理。不能仅因为 overlay 已换成新行就销毁旧对象。
- `CompMgr` 计算分量、动态启发式、cache builder 必须读取**同一 residual view**；构造 cache identity 不允许用新 gap + 旧 coefficients template。
- `Reason[v]` 的目标需使用其对应 allocator 的当前合法引用；GC、backjump 后不能保留失效裸 `CRef`。
- 多行删除的辅助前提必须在仍保留行集合中有效。若某行计划被删除并且其他行证明依赖它，必须禁止该组合或重新证明。
- reason 提交 helper 必须适配 PBMC 的选择性 backjump/`limlevel`；先放在已有 Counter/RoundingSat 接口附近，不为它预建一层 Bridge 类，也不能直接调用 unrestricted 回跳 API。
- BICP 的临时约束、watch、trail、reason 和 EqualityGroup staging 必须完整撤销；其结果不应自动被永久 learn 到全局。
- EqualityGroup 的两个方向可以有不同 row content/version，但一次 committed group 更新只有一个事务结果；solver attach、CompMgr overlay 或 cache staging 任一失败都撤销两边，禁止半发布。

### 9.3 Reason 约束的不可变版本与生命周期

源码已确认：`Reason[v]` 保存 solver allocator 中的 `CRef`；`Solver::reduceDB()` 会跳过当前仍被任一变量 Reason 引用的约束，allocator GC 会重映射 watch 和 `Reason` 中的 `CRef`。新框架必须保留这两项安全性质，不能绕过 solver 的回收与重映射协议。

还要注意，当前 `removeLastAssignment()` 弹出 trail 时没有清空 `Reason[v]`；这个 stale 引用会让 `reduceDB()` 保守地继续保留旧约束，通常是内存/回收延迟而不是 use-after-free。版本管理在未证明 RoundingSat 允许清空该字段前，不得擅改公共回溯语义；判断 `RECLAIMABLE` 时要么接受延迟回收，要么另行证明并测试安全的 reason-pin 释放接口。

对每条可提交改写的行使用简洁但明确的身份：

- `TemplateID`（或母版 ID）标识不可变的 canonical literal/coefficient 内容；
- `RowVersion` 标识源行、精确内容版本、gap、有效 scope 与当前 solver 引用；
- raw `CRef` 只在所属 allocator 和当前 GC 世代中有效，不能充当跨 GC、跨 ComponentManager 的永久 ID；
- 母版 ID 不能单独代表 cache 数学身份；版本必须能恢复实际系数、文字、gap 与依赖前提。

最小生命周期为：

```text
ACTIVE
  └─ 生成并启用新版本后 → RETIRED_REASON
       └─ solver 中已无 Reason/证明/临时依赖 → RECLAIMABLE
```

具体协议：

1. `ACTIVE` 版本可参与当前 solver 传播和 residual 视图；改写时创建新对象/版本，不原地改系数、文字或 degree。
2. 旧版本若仍被 live trail 的 `Reason` 引用，转为 `RETIRED_REASON`：不得销毁，其内容保持不可变。是否移除其 watches 必须由一个能“停止未来传播但保留 Reason 对象”的安全接口完成；在该接口实现并验证前，committed rewrite 不得上线。
3. 回溯/回跳先撤销 overlay 和活动版本，再按已验证接口处理被弹出赋值的 reason pin；没有该接口时保持保守 pin。随后恢复父 scope 的版本，兄弟分支不能看到上一个分支的活动版本。
4. 仅当 solver 实际 `Reason` 引用、冲突证明和临时 probe 均不再依赖旧版本时才标记 `RECLAIMABLE`，并交给 solver 的合法回收路径处理。不得只看 live trail 就手工释放，也不得留下指向已释放 allocator 对象的裸 `CRef`。
5. GC 后检查所有 version→solver 引用和 `Reason[v]` 都指向重映射后的对象；`reduceDB()` 现有“Reason 锁定则跳过删除”的检查必须继续生效。

验收至少覆盖：某行先推出文字并成为 Reason，随后该行被缩紧/替换/失活；在冲突分析、普通回溯、非顺序回跳、GC/reduceDB 和兄弟分支中，原 Reason 均可解释且不会继续错误传播。

### 9.4 分量图处理准则

当某条行变成恒真或已证明被其他行蕴含时，可在当前 overlay 中失活；只有当 `searchComponent()` 的遍历真正忽略这条行时才可能新增分解。测试示例：

$$
8x+3y+2t\ge5,\quad 5x+3y+2t\ge5,\quad
5x+3y+2t+z\ge5,\quad z+w\ge1.
$$

CS 后 RPR 删除重复行，RSR 删跨分量桥接的冗余行，得到 $(x,y,t)$ 和 $(z,w)$ 两个独立分量，总模型数 $5\times3=15$。**必须同时在已验收 residual cache 与 Bypass oracle 下通过这个实例；仅返回相同 count 而没有新增 split 不算实现了“分解导向”的目标。**

### 9.5 学习约束与分量分解

源码行为已经核实：`ComponentManager::init()` 在 `count_main()` 开头复制当时的 solver constraints 并建立 occurrence/ClID；搜索中 `ResolveWithoutLit()` 后续 attach 的 learned constraint 不会再复制进这个冻结分量图。因此当前 PBMC 实际上已经采用“基础公式决定分量，搜索期学习约束用于传播/冲突剪枝”的策略。

该策略保留，但必须满足以下边界：

- 只有已证明是**当前基础公式的全局逻辑后果**的 learned constraint，才可作为 solver-only 行，不进入分量图和 cache identity；这不会改变基础公式的模型集合。
- 基础行的等价替换、局部删行、系数/支持集变化不是普通 learned acceleration 行；它们必须进入 `ResidualOverlay`，并同步影响分量图与 residual cache identity。
- BICP/RUP 临时假设产生的冲突或局部 scope 结论不能无 guard 地 attach 成全局 learned constraint。若依赖当前决策前缀，必须有合法 guard/scope、undo 和 proof。
- 即使 learned row 不参与分量构图，一旦它成为某个 trail 赋值的 Reason，也必须遵守 9.3 的生命周期；“不进分量图”不等于可以提前释放。
- 必须增加跨分量测试：solver-only learned row 可在基础分量之间触发传播或冲突时，组件栈、cache ownership、选择性回跳与普通 MC 仍正确。

因此，不把所有学习约束加入依赖图可以避免人为合并可独立计数的基础分量；但这项优化的前提是全局蕴含证明和严格区分 learned acceleration 与 residual replacement，而不是简单按“learned”标签忽略任何新行。

---

## 10. Cache 详细设计：关卡 2D/2E，必须在 CS/SC 前完成

### 10.1 用户问题的直接答案

**采用用户建议：变量简化完成后立即做 cache，cache 完成后才做 CS/SC。** 关卡 2D/2E 已完成：现可通过 `-simp-cache=bypass` 关闭整次运行的 lookup/store，通过 `-simp-cache=residual` 使用已迁移的内容模板缓存。以下保留历史设计与验收合同。`-cs` 只是最小值为 1 的容量，源码还硬定义 `CACHE`，所以 `-cs=0/1`、清 bucket、取消单个宏都不是答案。

**注意区分开发顺序与运行顺序**：cache 虽然先开发，运行时仍是 `Simplification → Decomposition → Cache lookup`。`view-only` 系数规范化不发布新 row version；`committed-rewrite` 必须发布 residual identity。实际上 RIR 如果只是现有 `gap<=0` 时跳过行，旧键可能仍正确；但 CS/GCD/Cardinality/Multi-row SC/SC-LP 改系数、RPR/RSR 动态 active-mask 删行以及 EqualityGroup 更新，都统一走 residual key，不再为每种规则保留例外生产路径。

### 10.2 按阶段允许的模式矩阵

| 阶段/改变 | Legacy cache | Bypass cache | Residual cache |
|---|---|---|---|
| 空模块、原生传播、逻辑 RV | 允许（先测试） | 关卡 2D 后允许 | 2E 后允许并与前两者差分 |
| BICP 仅产生已证明赋值 | 通常允许（测试后） | 关卡 2D 后允许 | 2E 后允许 |
| CS/GCD/RoundingSat card normalization/Multi-row SC/SC-LP view-only | 允许：仍按冻结原公式建 key | 关卡 2D 后允许 | 允许，但不得发布未 commit 的候选 row |
| CS/GCD/RoundingSat card normalization/Multi-row SC/SC-LP 实际改系数/支持集 | **禁止** | **只作无复用 correctness oracle** | **2E 后的生产模式** |
| RPR/RSR/RUP 动态删行并改分解 | **禁止** | **只作无复用 correctness oracle** | **2E 后允许** |
| EqualityGroup 任一方向改写/失活或整体删除 | **禁止** | **Bypass + 双向原子 overlay 后仅作 oracle** | 两方向成组 identity 后允许 |
| 任意变量代换/消元 | **禁止** | 仍须额外 ledger/证明，本轮不做 | 将来专项 |

启动阶段必须拒绝不安全组合。Bypass 在 `cmpmgr.init()` 前选定并保持整次运行不变；成套处理 root/create/request/link/store/erase/pollution 路径，同时保留 Component/Decision 栈、分量边界、分支求和和分量求积。不能搜索中途在 Legacy 与 Bypass 间切换。

### 10.3 EDPLLSim 缓存方案可以迁移什么

本次不是只读设计说明，而是完整核对了 EDPLLSim 的真实实现：

- `cache.h/.cc::ComponentNormalizer` 生成规范逻辑 component；`ComponentKeyBuilder::buildForLookup()` 只 probe 模板，`buildForInsert()` 才 intern 并 acquire；
- `SerializeRowTemplate()/SerializeComponentKey()` 用版本号、ULEB128、delta-coded `TemplateID` 和带符号大整数编码；64-bit FNV-1a 只定位 bucket，`operator==` 比较完整 bytes；
- `RowTemplatePool::releaseKeyReferences()/reclaimUnreferenced()` 保证 live key 引用期间 ID 不复用；
- `ComponentCache::find()/insert()` 按插入序列老化，命中/更新不续期；删除 entry 时释放模板引用；
- `LinearConstraint::findCache()` 在 template missing 时直接 miss，`insertCache()` 才取得引用；`initializeCacheForInstance()` 明确清理实例生命周期；
- `Solver::count()` 的缓存值是简化后 residual system 的 count，自由变量因子在 cache value 外单独乘。

这些实现提炼为以下不变量：

- **基于当前真实内容的 exact component identity**，不能用原始 row ID 或 `SC=true` 代替系数结构；
- 所有行先做数学上等价的 canonical normalization，再做无歧义序列化；
- hash 只定位 bucket，命中必须完整 key equality；碰撞不能 false hit；
- 若需要共享行模板，按**immutable canonical literal/coefficient 内容** interning；不同 RHS/gap 分开放到 component key；
- 新模板先内容比较，再给唯一 TemplateID；lookup 可以 probe-only，不在 miss 时永久创建模板；
- 模板 ID 在所有引用其内容的 live key 释放前不可复用；eviction/backjump 必须正确管理 refcount 和 ownership；
- cache key 的生成不得为了命中率去改动 solver 中原始系数；Gap saturation 是 key-only，不是实际 CS。

代码迁移边界如下：

| EDPLLSim 部分 | PBMC 决定 |
|---|---|
| `SerializedComponentKey`、hash 只定位、full byte equality | **直接迁移代码形状**，换成 PBMC 命名并保留来源注释 |
| ULEB128、带符号大整数序列化、TemplateID delta encoding | **迁移并适配 `rs::BigVal`**；必须同时覆盖 `LOW_PREC` 与 GMP build |
| `RowTemplatePool` 的 probe/intern/refcount/reclaim | **迁移核心算法**，由 PBMC cache/manager 实例拥有，不使用 EDPLLSim 的 `LinearConstraint` 静态全局 |
| 插入序列、命中不续期、bucket/oldest 链 | **迁移机制**，与 PBMC 现有 MB hard limit 和 pollution ownership 合并 |
| `ComponentNormalizer` 的 `ranges + dense Ax<=b + GCD/floor` | **不能迁移逻辑**；改写为布尔 literal、规范 `>=` residual row 和 EqualityGroup 双方向 builder |
| `N*M` admission、`50*1024` age、`20*age`、bucket 常数 | **不直接复制**；作为 benchmark 初值，最终由 PBMC 压力测试决定 |
| `Solver::count()` 的递归复制/自由变量位置 | **不能照搬流程**；PBMC 保留显式 Decision/Component 栈、分支和/组件积协议 |

当前仓库根目录提供 MIT `LICENSE`，但未在 `AAAI_EDPLLSim/` 子树找到单独 license 文件；实际复制非平凡代码前仍应确认根 license 对该子树适用，并在迁移处保留来源说明与许可文本要求。不能以“直接迁移”为由复制出与现有 `ComponentCache` 并行的第二套 manager。

### 10.4 新组件身份只走一条分阶段路线

先实现直观的调试 `ReferenceKey`：

```text
ReferenceKey = (
    ordered global residual variables,
    sorted standalone active rows [(literal, exact coefficient, exact gap), ...],
    sorted equality groups [(direction A content/state, direction B content/state), ...]
)
```

它从实际 residual view 生成，行内容包含文字极性、精确系数和与该内容配套的 residual gap；equality 的两个方向当前内容及 active 状态成组序列化，不能只写原始 equality ID，也不能把运行历史中的 revision 当作数学身份。hash 之后必须完整比较。先用它作为 oracle 证明 Bypass 与 residual cache 的每次命中都等价，再把每条 immutable row 内容 intern 成 `TemplateID + gap`。`ReferenceKey` 只用于 debug/test；生产只有紧凑模板 key，一次运行不能同时维护两套可命中的 cache。

PBMC row canonicalizer 至少执行：按全局变量与极性排序、合并重复文字、精确处理互补文字产生的常数、移除零项、对 residual assignment 消去已赋值文字、使用只依赖该行的精确 Boolean saturation/GCD 规范化，并按 `(signed literal, coefficient, gap)` 排序行。相同 canonical LHS 的 `>=` 行只保留最大 gap；相同完整行去重。所有操作只构造 key，不修改 attached solver row。若 scope/guard 不同且不能证明在当前 component 上等价，则必须保留区分。builder 返回 `NORMAL/TAUTOLOGY/CONTRADICTION/INVALID`；传播不动点后若仍得到 `CONTRADICTION`，应回到真实节点冲突协议或安全计数 0 路径，不能伪装成普通 cache hit。

当前 cache 是单实例、全局变量 ID，不跨实例持久化，也没有组件内局部变量重命名。本计划第一版保留这些边界，不照搬 EDPLLSim 的局部列号；固定为普通 MC，因此 mode 不重复塞进每个 key。每个新 instance 必须 clear persistent entries 后再清模板池，销毁顺序保证 entry 先释放模板引用；若以后加入局部重命名、变量消元或跨实例复用，再增加格式版本和所需元数据。

旧未改行可以沿用 immutable 内容；派生系数不同的行必须得到不同模板身份。一条源行的 revision、changed、branch timing、K、预算和启发式顺序是运行历史，不属于数学 key。允许等价公式因 canonical 不完整而少命中，绝不允许不同 residual 系统 false hit。

### 10.5 模型计数与缓存值的作用域

本计划只维护 cache payload 中的 `mpz_class` 无权组件 count；分支求和和组件求积继续由 `Decision` 完成。组件外已经结算的自由布尔变量因子不属于子组件 key/value。现有 weighted/d-DNNF payload 不扩展；启用新框架时这些模式已被拒绝，既有 `NodeIndex` 接口只保留兼容哨兵值而不进入 residual identity。

- 互斥分支是**求和**；不共享变量的独立组件是**求积**。
- 固定变量在普通 MC 中贡献因子 1；自由布尔变量贡献因子 2。
- 缓存命中不能重复应用进入组件前已经结算的自由变量因子；缓存写入不能包含不属于该 key 的父作用域因子。

### 10.6 Residual cache 专项关卡顺序（即 2D/2E）

1. **Bypass 基线**：复用关卡 2D，在没有结构改写时验证 Bypass 与 Legacy 的 oracle 答案一致；确认分支加法/组件乘法、深层回跳和状态清理不出错。
2. **ReferenceKey**：构造当前真正用于分解的完整 canonical residual formula，包含全局活动变量、正负文字、精确系数、gap，以及每个 EqualityGroup 的两个方向/active 状态；普通 MC mode 由运行上下文断言，不重复序列化进每个 key。
3. **Residual builder**：从 overlay 读取真实结构，先生成完整 canonical bytes；保证 key 与 solver/compmgr 语义一致。
4. **Packed/template key**：迁移 probe-only lookup、insert-time intern/acquire、版本化 bytes、`TemplateID + gap` 和 full compare；ReferenceKey 保留为测试 oracle。
5. **Residual lookup/store**：hash→full compare；cache value/node ownership、临时 active entry 与 persistent entry 的引用责任对齐。
6. **Backjump/eviction**：模板生命周期、GC、缓存污染、descendants/ownership、实例 clear 和极小 cache limit 压力测试；当前 `deleteEntries()` 无 deletable entry 时不得访问空 `scores`。
7. **与 Bypass 差分**：普通 MC 小实例无任何数值差异；随机实例、深回跳、巨大整数、hash 强制碰撞、不同历史同式、同 ID 不同系数全部通过。
8. **Cutover**：residual cache 全套验收通过后才进入 3A CS；后续生产/论文测评用 residual，Bypass 继续作为无缓存 oracle。

### 10.7 缓存必须具备的反例测试

- **同一 frozen ClID + 同一剩余变量集合 + 同一 residual gap，但系数内容不同**，必须产生不同 residual identity（或经 exact canonical equivalence 证明相同），不能命中错误结果。
- 例如原始 `4x+2y+2z>=4` 在 `z=0` 与 `z=1` 两个分支分别留下 `4x+2y>=4` 与 `4x+2y>=2`，后者可饱和为 `2x+2y>=2`。这个例子首先用于检查**母版内容与所使用的 gap 必须配套**，并不声称两个不同 gap 会在原生旧键上直接碰撞。更强的专项反例由 Codex 构造：**同一被复用源 ClID、同一剩余变量列表和数值 gap，但不同真实派生系数/依赖前提，且对应 residual 模型数不同**；用 ReferenceKey 区分，并证明旧键在这类动态结构状态下不足以唯一确定计数。若无法构造该反例，必须说明何种冻结母版约定可以保持旧键正确，不能仅凭“修改过系数”就断言一定出现 false hit。
- 当前母版相同但 residual scope/guard 不同，不得随意复用；即使同一作用域下可以合法复用 count，也不能把父作用域已经结算的自由变量因子再应用一次。本轮不为 projected identity 增加字段。
- 不同约束哈希强制同一 bucket，完整 key 不同不得 false hit；不同 canonical 形式但布尔语义相同可不命中（性能损失可接受）。
- 同一 canonical row template、不同 exact gap 必须共享模板但产生不同 component key；`>2^63` 和 `LOW_PREC` 上限附近的系数/gap 序列化后逐字节 round-trip。
- lookup 遇到不存在的 row template 必须直接 miss，模板池大小和引用计数不变；insert 才 intern/acquire。重复 insert/update 必须释放本次多取得的引用，不能让 refcount 随命中次数增长。
- hit 后删除临时 lookup/ownership entry、pollution cleanup、age eviction、cache clear 和实例结束都逐项检查 refcount；最后一个 live key 删除后模板才能 reclaim/复用 ID。
- EqualityGroup 两个方向顺序 canonical；只改一个方向的数学内容或 active state 时 key 必须变化。仅 revision 编号变化而内容相同可以得到同一 key；半更新 group 必须在 publish 前拒绝而不是进入 cache。
- MB hard limit 下没有 deletable entry 时必须安全跳过/延后淘汰，不得像当前 `deleteEntries()` 那样对空 `scores` 取中位数。

---

## 11. 关卡 5：SB-LP、SC-LP 与 RIR-LP（全部默认关闭）

> 本关在 residual cache 后进行。EDPLLSim 将这些函数命名为 LP，但源码实际把列设为 `GLP_IV`，先 `glp_simplex()` 再 `glp_intopt()`，所以执行的是整数优化/MIP。PBMC 文档沿用技术名 SB-LP、RIR-LP，但不能把 GLPK 的浮点 `optimal` 当作 exact proof。

### 11.1 可直接参考与不能照搬的部分

已完整核对 `AAAI_EDPLLSim/src/linear_constraint.cc`：

- `LP()` 把一般整数域的 `Ax<=b` 装入 GLPK，行用 `GLP_UP`，变量用 `GLP_DB + GLP_IV`；
- `OptimizeIntegerObjective()` 统一处理 simplex/MIP 的 optimal、infeasible、unknown；
- SB-LP 对每个变量分别求最大值和最小值并缩紧 domain；
- RIR-LP 暂时放开目标行，在其余行下最小化/最大化目标 LHS，再决定冲突、保留或删除；
- SC-LP 不照抄 EDPLLSim 中现成函数，而是复用同一 GLPK 建模/状态/representability guard，在 `F\{target}` 下最小化目标余项，并套用第 6.4 节的等价定理；
- 所有 range、系数、RHS 以及可能的 LHS 绝对值不能精确落入 double 连续整数区间时，直接返回 no-change；
- `tests/rir_lp/rir_lp_test.cc` 已覆盖 infeasible relaxation、常量冲突、冗余行、`2^53` 边界、`3e9`、随机 brute-force 和 K 路径。

PBMC 的变量固定为 Boolean，输入是带正/负文字的 `sum(a_i*l_i)>=degree`。装入 GLPK 前必须先在当前 residual scope 展开 `~x=1-x`，得到带符号的 `x` 系数和正确常数项；可以转成 `<=` 后复用 EDPLLSim 方向，也可以使用 `GLP_LO`，但全项目只能选择一种并用 exact oracle 校验。不得直接把 PB 的 `degree` 当成 EDPLLSim 的 `b`。

### 11.2 SB-LP（`Simplifier::sblp()`）

- 在当前活动 residual 系统下，对候选未赋值 Boolean 变量求 `min x` 和 `max x`。GLPK/MIP 返回 `min=1` 时只产生 `x=1` 候选，返回 `max=0` 时只产生 `x=0` 候选；其他结果不固定。
- 每个候选必须再由 RoundingSat 精确验证相反假设导致冲突，并生成合法 PB Reason；验证失败或预算耗尽返回 UNKNOWN。不能把 GLPK 的 double 目标值直接写入 trail。
- 当前真实系统被 GLPK 判 infeasible 时，也必须由原生 PB 冲突路径复核后才能作为节点冲突。
- 复用 EDPLLSim 的 representability guard 和状态处理，但 Boolean reason、trail、回跳、ComponentManager 与 cache 接入必须按 PBMC 重写。

Gate 5-LP-1 的实际首版设计如下：

- 运行位置固定在 `BICP → SB-LP → CS`；只处理当前 top component 的未赋值变量和活动 residual 行，`=` 已由 `EqualityGroup` 展开成两个同时入模的方向；
- GLPK 行统一使用 `GLP_LO`。对每个负文字按 `a*~x=a-a*x` 展开，把常数移到 RHS；列为 `0/1 + GLP_IV`。方法保持短名 `sblp()`，不新增规则专属文件；
- 默认关闭的构建选项为 `PBMC_USE_GLPK`；显式打开构建后，运行时只沿用一个 `-ablation=11` 控制 SB-LP，不增加第二套运行开关；
- 每次最多处理 16 个候选变量、启动 32 次 MIP、接收 50000 个 residual 输入文字工作量。每个 GLPK 候选再使用隔离 RoundingSat、当前 trail、全部 attached 母版行和相反 literal assumption 做完整 SAT 检查；单次 checker 使用 0.05 秒局部上限，累计 deterministic work 上限 200000；
- checker 仅在相反 assumption 返回 `INCONSISTENT` 时接受候选。`SAT`、`INPROCESSED` 后超时、数值异常、GLPK UNKNOWN、checker UNKNOWN，或返回 `UNSAT` 表明当前 proof context 本身已不一致时，均 no-change；首版不把 GLPK infeasible 或隔离 checker 的 base-UNSAT 冒充主搜索冲突；
- 接受后复用 BICP 的 guarded PB Reason 形式：当前决策文字的反文字加 implied literal，attach 为 RoundingSat learned constraint，再由正式传播设置 trail/Reason。attached 母版与既有 Reason 不原地修改，回跳由现有 solver 生命周期处理。

**验收**：普通 MC brute-force、正负文字、当前赋值后的 residual 常数、`2^53`/`3e9` 边界、GLPK unknown、精确复核成功/失败、Reason 生命周期和回跳。

**Gate 5-LP-1 实现结果（PASS）**：

- `sblp()` 已按上述位置接入统一 `simplify.cc/.h`；构建默认不依赖 GLPK，只有 `-DPBMC_USE_GLPK=ON` 时探测头文件和库，运行时使用统一 `-ablation=11`；`pbmc-mod/core` 已与 `core` 机械同步。
- 当前活动 residual 行按 `GLP_LO` 建模，负文字展开、当前 trail unit、等式双方向和大整数 representability guard 已实现。所有行系数、累积 L1 范围和调整后 RHS 不能在 double 连续整数区间内精确表示时，在调用 MIP 前拒绝候选。
- GLPK 只筛选 `min(x)=1` 或 `max(x)=0` 候选；隔离 RoundingSat checker 使用母版行、当前 trail 和反向 assumption，且仅 `INCONSISTENT` 可提交。`SAT`、base `UNSAT`、超时、UNKNOWN、浮点/预算异常均 no-change；提交复用 BICP 的 guarded learned PB Reason，不原地修改 attached row 或仍被 trail 引用的 Reason。
- 单元测试覆盖正反固定、非根 Reason/回跳、等式双方向、故意伪造的 GLPK 假候选被 exact checker 拒绝、`3e9`、大于 `2^53` 的入模前拒绝、候选预算和消融；集成测试以独立穷举 MC 覆盖 `>=`、负文字、`<=`、`=`、三种 cache 模式及 12 个固定随机种子。默认 Release 30/30，GLPK Release 32/32，ASan+UBSan 32/32。
- 已知边界：现有 ComponentManager 的 gap 存储仍要求 `int`，因此原始 residual gap 超过 `INT_MAX` 的完整实例会在 SB-LP 之后的既有分解路径被拒绝；本关只在 SB-LP 单元层验证大于 `2^53` 的安全 no-change，不把该既有全局整数边界混入 LP 模块修复。当前 ptrace 环境不支持 LeakSanitizer，故消毒器结果只声明 ASan+UBSan。

### 11.3 SC-LP（`Simplifier::sclp()`）

SC-LP 与第 6.4 节使用**同一个等价定理**，区别只在于余项下界的候选器可以联合当前全部活动辅助行，而不是只看一条 helper。对目标行与目标项

$$
C_i:a_j\ell_j+R_{ij}\ge k_i,
$$

令 $G$ 为当前 residual 系统中除目标行 $C_i$ 以外的保留约束。GLPK/MIP 在 $G$ 下最小化 $R_{ij}$，只产生整数下界候选 $L$；目标行必须同时从优化模型和 exact checker 的前提中排除，任何依赖目标行本身的派生行也不得形成循环证明。

候选提交前必须精确验证

$$
G\models R_{ij}\ge L.
$$

若 $R_{ij}=\sum_t a_t\ell_t$ 且 $U_R=\sum_ta_t$，可把反例条件 $R_{ij}\le L-1$ 精确编码为

$$
\sum_ta_t\bar\ell_t\ge U_R-L+1,
$$

然后在不含目标行的隔离 RoundingSat proof context 中检查 `G ∧ (R<=L-1)`。RUP 冲突可以作为充分证书；RUP 未证明时允许调用有明确预算、状态完全恢复的完整 PB UNSAT checker。返回 SAT、UNKNOWN、超预算或无法生成可核验结果都只能 `UNCHANGED`，不能采用 GLPK 的浮点结论。

- 若 exact checker 通过且 `0<=L<k_i`，只提交 `a'_j=min(a_j,k_i-L)`；
- 若 `L>=k_i`，只生成目标行冗余候选，交给与 RIR/RUP 相同的删除、依赖与 undo 协议；
- 若 GLPK 认为 $G$ infeasible，只能生成当前节点冲突候选，仍需原生 PB 精确验证；
- 与非 LP Multi-row SC 相同，一次只提交一个目标系数，然后使同一目标行的其他候选失效，重建/更新优化状态并重新执行 `CS→GCD→RoundingSat cardinality normalization→传播`；
- learned row 只有在已独立证明为基础 residual 系统的全局逻辑后果且生命周期有效时才能辅助 checker；局部 probe/旧派生依赖不得混入 $G$。

固定联合多行例：

```text
8x+y+z+w>=3
y+z>=1
y+w>=1
z+w>=1
```

后三行联合证明 `y+z+w>=2`，所以 SC-LP 可将目标 x 的系数 `8→1`，完整系统前后都是 5 个模型。任意一条 helper 单独只能给更弱的界；这个结果不得写成两行 `sc()` 必然达到。

**验收**：至少覆盖上述联合例、目标行污染、候选 L 偏大后 exact checker 拒绝、相反文字、`>2^53` 拒绝、GLPK UNKNOWN、一次一系数、helper 失活、回跳/兄弟分支、Bypass/residual cache 与完整模型集合比较。

**Gate 5-LP-2 实现结果（PASS）**：

- `sclp()` 已接在 `sc()` 与 `rir()` 之间，仍位于统一 `simplify.cc/.h`；显式 GLPK 构建时使用统一 `-ablation=12`，默认构建编译为 no-change。GLPK 状态、整数目标读取、double 连续整数 representability guard 和隔离 exact checker 与 SB-LP 复用同一组短 helper，没有复制第二套 LP 框架。
- 候选模型只读取当前 top component 的活动、未满足 residual 行，统一展开负文字为 `GLP_LO` 的 Boolean 0/1 MIP，并从模型中排除目标行。候选 `L` 只有在隔离 RoundingSat 中以母版约束重新证明 `G ∧ (R<=L-1)` 为 `INCONSISTENT` 后才能使用；exact checker 同样排除目标母版。来自旧 overlay、循环依赖或偏大的候选会被母版 proof context 拒绝，GLPK infeasible/UNKNOWN 不冒充真实节点冲突。
- 通过证明后，`L>=gap` 只按既有可回溯 active-mask 协议失活目标；否则只把一个系数改为 `gap-L` 并立即返回 `ROW_CHANGED`。等式使用 `setGroup()` 原子发布两个方向的同一事务；Legacy 只验证候选不提交，Bypass/Residual 发布 row-version overlay，attached solver row、watch、allocator 与已有 Reason 均不原地修改。下一次节点循环重新经过 `CS→GCD→Cardinality→传播`。
- 单元测试覆盖联合三 helper、正负文字、等式原子事务、目标行污染、伪造的过强 overlay 被 exact checker 拒绝、整行冗余、非根 rollback、`>2^53`、预算、Legacy 和消融；另有连续两次调用测试确认每次只改一个系数。集成测试用独立穷举比较 `>=/<=/=`、三种 cache、完整模型集合和 12 个固定随机种子。默认关闭 GLPK 的干净 Release 为 30/30，本地 GLPK Release 为 34/34，ASan+UBSan 为 34/34。
- 当前保守边界：GLPK 可使用当前活动 residual overlay 产生候选，但 exact checker 只信任除目标外的 attached 母版和当前 trail，因此不会利用尚无可传递 proof dependency 的 overlay 作为最终证书；这可能漏掉优化，但不会因循环证明错误提交。首版最多处理 64 个当前分量变量、8 个目标、32 个目标项/MIP，并沿用 PBMC 既有 residual overlay，而不替换物理 propagator。

### 11.4 RIR-LP（`Simplifier::rirlp()`）

- 对目标 `C:L>=degree`，在 `F\{C}` 下最小化 `L`；只有 GLPK 提出 `min L>=degree` 且 exact RUP/native checker 再次证明 `F\{C}∧¬C` 冲突时，才能删除 C。
- 若 GLPK 认为 `F\{C}` 不可满足或认为加入 C 后不可满足，只能生成冲突候选，仍交给原生 PB 冲突验证；不能直接返回当前节点 0。
- 目标行必须从优化模型和 exact checker 的前提集合中同时排除。先前已删除行保持排除，避免互相依赖和循环删除；每次成功删除都记录 dependency、revision、undo 和 residual cache identity。
- RUP 已经证明的行无需再调用 GLPK；GLPK unknown、不可精确表示、超预算或 exact checker 未通过都返回 UNCHANGED。

**验收**：移植 EDPLLSim RIR-LP 回归反例并改成 Boolean OPB；增加目标行污染、连续删除依赖、负文字、等式展开、非根 scope、GC/Reason、回跳、Bypass/residual cache 和普通 MC 对照。

**Gate 5-LP-3 实现结果（PASS）**：

- `rirlp()` 已接在 `rup()` 之后，调用行标注 `// RIR-LP`；因此 RUP 已给出充分证明的目标不会再进入 GLPK。算法仍只位于统一 `core/simplify.cc/.h`，显式 GLPK 构建时使用唯一 `-ablation=13`，默认构建编译为 no-change。`MipRow`、signed-literal 展开、`GLP_LO` 0/1 MIP、整数目标读取和隔离 RoundingSat checker 与 SB-LP/SC-LP 共用，没有增加第三套 LP 框架或规则专属源码。
- 每个目标 `C` 都从 MIP 模型中排除；只有 GLPK 得到 `min(lhs(C))>=degree(C)` 才产生候选。exact checker 随后在当前 trail 与**除 C 外的活动 attached 母版行**上检查 `F\{C}∧¬C`，目标母版仍被排除；只有 `INCONSISTENT` 才接受。活动 residual overlay 可以参与候选生成，但不能单独成为最终证明前提，故伪造的过强 overlay、循环依赖和目标污染只会被拒绝或漏掉优化，不会导致误删。
- 已 inactive/删除的方向不进入后续模型或 proof context；一次调用最多失活一个方向并立即返回 `ROW_REMOVED`，下一轮重新收集活动行、重建 MIP、重做 exact proof。GLPK infeasible/UNKNOWN、base-UNSAT、exact SAT/UNKNOWN、预算和数值异常全部保守 no-change，不触发主搜索冲突学习，也不把当前分支直接计为 0。
- 提交只调用共用 `deactivate()`：standalone 写入 scoped active-mask；等式通过 `setGroup()` 把被证方向 inactive 与 sibling 当前内容/active 状态作为同一 transaction 原子发布。Legacy 只形成并精确验证 proposal，不发布 overlay；Bypass/Residual 才提交。attached constraint、watch、allocator 和 live Reason 均不修改；非根提交由现有 `SimpRows::undo()` 随回跳撤销。
- `rirlp-test` 覆盖正/负文字、目标行同时从 MIP/proof 排除、伪造 overlay 的 exact 拒绝、等式单方向事务、一次一行、live Reason、非根 rollback、`F\{C}` 本身 infeasible 的保守 UNKNOWN、`>2^53` 入模前拒绝、预算、Legacy 和消融。`run_gate_5_lp3.py` 用独立穷举覆盖 `>=`、负文字、`<=`、`=`、Legacy/Bypass/Residual、删除前后完整模型集合和 12 个固定 seed。
- 显式 GLPK Release 36/36；`ASAN_OPTIONS=detect_leaks=0` 下 ASan+UBSan 36/36。LeakSanitizer 因当前 ptrace 环境无法启动，不计入声明。`core/{Config,Counter,simplify}.*` 已与 `pbmc-mod/core` 对应文件逐字节同步。
- 当前保守边界：最多 8 个 target/8 次 MIP、64 个当前分量未赋值变量、50000 输入工作量和 200000 exact work；一次仅删一个方向。checker 只信任活动 attached 母版，因此不会利用仅由已提交 overlay 才可证明的冗余；GLPK infeasible 也不会升级为节点冲突。这两点会漏删但保持普通无权 exact MC 安全。RIR-LP 仍是 counting residual-view 失活，不是物理删除 RoundingSat constraint。

### 11.5 GLPK 依赖与构建接入

EDPLLSim 已提供 `utils/glpk-4.65.tar.gz`，`build_utils.sh` 通过 `configure → make → sudo make install → ldconfig` 安装，Makefile 用 `-lglpk` 链接。PBMC 复用仓库内这份归档，但不复用系统级安装步骤。

实际审稿人构建入口如下：

- `make deps-glpk` 调用 `scripts/build_glpk.sh`，先核对归档 SHA-256，再解压、`configure --disable-shared --enable-static` 并安装到 `.deps/glpk-4.65`；不下载、不使用 `sudo`、不调用 `ldconfig`，普通 `make clean` 也不会删除该依赖；
- `make release-lp`/`make debug-lp` 分别生成独立的 `build-lp/bin-lp` 与 `build-debug-lp/bin-debug-lp`，通过 `PBMC_GLPK_ROOT` 要求 CMake 优先查找本地 `include` 和 `lib/lib64`；`make test-lp` 编译后运行完整 CTest；
- `PBMC_USE_GLPK` 默认关闭，普通 `make release` 明确传入 `OFF`。显式打开但找不到头文件/库时配置阶段给出 `make deps-glpk` 提示。已检查 `build-lp/CMakeCache.txt`，实际库路径为 `.deps/glpk-4.65/lib/libglpk.a`；
- `simplify.cc` 始终是唯一简化实现文件：关闭选项时 LP 方法为 disabled/no-change，开启时才编译 GLPK 代码并由 `pbmc` target 传递链接依赖。当前已验证本地静态 GLPK 参与普通 LP 构建；全静态 `PBMC_STATIC_BUILD` 仍须在其独立关卡检查系统传递依赖。

### 11.6 LP 专项报告

SB-LP、SC-LP 与 RIR-LP 分别报告 GLPK 调用数、candidate 数、exact checker 成功数、UNKNOWN/representability 拒绝数、时间和 MC 差分。SC-LP 额外报告目标项数、下界改善、系数缩紧与整行冗余候选。不能因为 GLPK 返回 `optimal` 就宣称满足 exact model counting；最终提交依据必须来自 RoundingSat 可验证的 PB 推导。

---

## 12. 关卡 6：所有单项完成后，才添加 Adaptive K

**先完成并冻结**：BICP、CS、GCD、RoundingSat cardinality normalization 接入、Multi-row SC、RIR、RPR、RSR、RUP 的单项正确性；Equality-specific 若启用则另行通过；若准备启用 LP，则 SB-LP/SC-LP/RIR-LP 通过“GLPK 候选 + RoundingSat exact checker”测试；residual cache 在真实结构改写下通过普通 MC 测试。随后才在 `simplify.h/.cc` 中加入 `adaptiveK()` 和专项消融，不创建 `AdaptiveK.h/.cc`。

**固定阶段顺序不变**：

| 阶段 | 不可关闭的基础 | 原始 Non-LP 增强 | LP 增强（证明合格时） |
|---|---|---|---|
| I 变量/基础 | native UP、RV、BRS | BICP | SB-LP |
| II 系数 | CS→GCD→RoundingSat cardinality normalization | Multi-row SC（首版一条 helper） | SC-LP（全部活动 helper 候选 + exact checker） |
| III 约束 | RPR→Generalized RSR | RUP；独立 Equality-specific（若证明有新增效果） | RIR-LP |

仅高级增强技术根据根节点计算一次的 $K^*$ 和当前阶段剩余变量数 `N` 选择路径；根输入自适应 K 公式来自 EDPLLSim 的历史方案，但**必须独立标定 PBMC**，不能机械复制 Jaccard-to-K 的常数与假设。原生 UP 不因 `N>K` 被 LP 取代；预算仍分别控制高成本规则；所有配置可记录可消融。

可选进一步研究基于当前 `m`, `nnz`, overlap, success_rate` 的预算，但不得与 K 规则同时改动使实验归因不清。

---

## 13. 通用测试框架：每关独立验收，未通过不继续

### 13.1 Brute-force Oracle：唯一权威的小实例参照

为 `n<=15`（可根据运行时间再扩大）的小 OPB 直接枚举原变量完整赋值：

- **MC**：符合全部约束的完整赋值数；

Oracle 使用精确整数计数。PMC/WMC/WPMC、投影集合和权重均不属于本测试框架。

### 13.2 每次提交必做的差分矩阵

| 运行模式 | baseline | 新规则单独开 | cache bypass | legacy/residual cache | 回跳开/关 |
|---|---:|---:|---:|---:|---:|
| MC | Prompt 0 PASS | 必须 | 必须 | 若安全必须 | 必须 |
| deep backjump | 尚未动态覆盖 | 必须 | 必须 | 若安全必须 | 必须 |

另设启动拒绝测试：`-inprocess` 与 `-mode=1/2/3` 或 d-DNNF 组合必须非零退出并给出明确诊断。这是范围保护，不是对这些模式做算法验收。

**阶段门槛优先 exactness**：每格以独立 oracle 为准，不以“新旧输出相同”代替正确性。新规则允许性能下降，但不能静默改变计数；出现不一致时缩减最小 OPB，记录 seed 和开关并阻止合并。

### 13.3 固定小实例集（逐项扩充）

1. **UP / RV**：`5x+2y+z>=4`，检查 x 固定且 residual correctly formed；
2. **Conflict**：`2x+3y>=6`（0 个模型）；
3. **CS**：`8x+3y+2z>=5` → `5x+3y+2z>=5`；
4. **GCD**：`8x+4y+2z>=5` → `4x+2y+z>=3`；
5. **RoundingSat cardinality normalization**：`3x+3y+2z>=5` → `x+y+z>=2`；
6. **Multi-row SC**：`8x+3y+2z>=5; y+z>=1`，目标 x 的 `8→3`，完整系统 MC=4；
7. **Multi-row SC 不同支持集**：`8x+4y+3z+2w>=6; 2y+2z+t>=3`，目标 x 的 `8→3`，MC=13；
8. **Multi-row SC 批量反例**：`5x+5y+5z>=6; x+y+z>=2`，禁止把三个 5 未重算就同时改为 1；
9. **SC-LP 联合多行**：`8x+y+z+w>=3; y+z>=1; y+w>=1; z+w>=1`，目标 x 的 `8→1`，MC=5；
10. **BICP 公共蕴含**：`x+y>=1; ~x+y+z>=2; ~y+t>=1`，两个完整 probe 都推出 y,t；
11. **BICP failed literal**：`x+y>=1; x+~y>=1`，`x=0` 冲突后推出 x=1；
12. **RPR**：`x+y>=2; x+y>=1`，删弱行；
13. **RSR**：`3x+2y>=3; 4x+3y+z>=3`，删后行；
14. **RUP**：`x+y>=1; x+~y>=1; x>=1`，删第三行；
15. **RIR-LP**：`x+y>=1` 加四条 `x+y±z±w>=1`；四条 helper 联合蕴含目标但 UP 不直接冲突，RIR-LP 删除目标且模型集合不变；
16. **Decomposition**：上一节五变量桥接行例，MC=15；
17. **Operators / Equality-aware**：`x+y>=1` 为 3 个模型，`x+y<=1` 为 3 个模型，`x+y=1` 为 2 个模型；equality 两方向必须共存，原式不可当单行直接 CS；
18. **Signed coefficients / opposite literals**： `-3x+2~y>=4` 与正系数化式对照；
19. **Free variable**：`x>=1` 加声明但未使用变量 z，MC 要含 z 的因子 2；
20. **Large ints**：超 32 位系数、`3e9 x <= 3e9-1` 经合法方向转换，验证不发生 double 整数误删；
21. **Duplicate/Complement literal**：同一 PB 约束 `2x+5~x>=4` 必须先合并或明确等价解释，禁止原二项 probing 越界；
22. **Reason version**：旧行推出文字后被新版本替换，冲突分析、GC、回跳和兄弟分支仍能读取正确 Reason；
23. **Backjump / Hash**：强制多层非顺序回跳、两个兄弟分支不同 overlay；常量 hash + exact compare 不得 false hit。

每关还至少生成随机 5～12 变量的 `>=`、`<=`、`=` PB、负文字、负系数和稀疏/稠密实例；固定 seed；普通 MC 全部对 oracle。`=` 还要注入“第二方向漏失”“一边 commit 失败”“只恢复一边”的故障测试。若某测试因旧 baseline bug 失败，要记录 baseline 失败而不是静默修改预处理器。

### 13.4 结构改写必须增加的断言

- 改写前后在**当前决策前缀**下满足赋值集合相同；单行恒等改写可对每个自由变量赋值比对；多行规则必须比较整个当前公式（或者独立校验完整证明）。
- 约束支持集、occurrence、dirty/revision、ComponentManager active mask 和 solver proof 都能解释同一个 residual state。
- 撤销到父层后，overlay、reason/version 引用、lookup/key staging 与节点进入前状态一致。
- 不能对已经失效、被删除或来源改变的辅助前提继续使用旧证明。
- Bypass 模式不会创建可命中或可写入旧格式 key；缓存启用模式命中后要校验 key 的逐字段 exact equality。
- EqualityGroup 的两个方向在 commit、undo、cache publish 和 sibling branch 中共享同一事务边界；任何时刻不得出现半更新 group。

### 13.5 按关卡记录实际用到的统计

```text
per_rule: calls, successes, budget_exhausted, time, work_units,
          plus only that rule's real outputs (implied/removed/changed/proof)
bicp: variables_probed, branch_complete, branch_conflict, branch_unknown,
      failed_literals, common_implications, rollback_checks, reason_rechecks
cardinality: detected, content_changed, specialized_attached
equality: groups_seen, two_sided_checks, atomic_commits, atomic_rollbacks
multi_row_sc: pairs_attempted, bound_positive, proposals, commits,
              coefficients_reduced, proof_rechecks, dependency_invalidations
sc_lp: mip_calls, lower_bound_candidates, exact_checker_passed,
       coefficients_reduced, redundant_candidates, unknown_or_rejected
solver: decisions, conflicts, propagations, nodes, components, splits
cache: lookups, hits, misses, bypassed, inserts, evictions, bytes_peak
correctness: MC oracle failures, rejected_mode_failures, replay_seed
resource: wall_time, cpu_time, peak_RSS, ASan/UBSan status
```

不要在关卡 1 就加入所有计数器。Bypass 中真正 hash `lookups/hits/inserts=0`，`bypassed` 单独计数；模板统计到 residual cache 关卡再加。

### 13.6 单关验收报告模板

```markdown
# Acceptance — Gate XX / ShortName
- Commit / branch / build configuration:
- 真实修改文件（算法关卡只在既有 `core/simplify.h/.cc` 增加对应短方法；另列必要接入文件）：
- 本次实际执行模式（view-only / committed / cache bypass / residual）：
- 数学规则及证明/反例：
- `>=` / `<=` / `=` 三种关系的方向映射与模型集合结果：
- 调用位置和 scope：
- reason、undo、cache/overlay 影响：
- 单项启用/禁用 CLI：
- baseline/test fixture/random seed：
- MC oracle 对照：
- PMC / WMC / WPMC / d-DNNF 启动拒绝：
- backtrack / backjump：
- ASan / UBSan / stress：
- 运行时间、规则成功率、额外工作：
- 已知限制和未完成风险：
- 验收状态：PASS / FAIL / BLOCKED
- 下一模块：记录明确的安全前置条件与继续位置
```

### 13.7 持续进度记录（每个模块完成后更新）

| 模块 | 当前状态 | 真实实现与限制 | 最近验证 |
|---|---|---|---|
| 0B/0E/1 基础设施 | PASS | exact MC 模式限制、三种 comparator、EqualityGroup/RowVersion、传播后分解前入口 | Release 与 sanitizer |
| BRS（原 Basic + RIR） | PASS（合并） | `brs()` 统一原生 UP 审计与 scoped 满足行失活；一开关、一入口；Reason/undo/equality 保持 | 17.10；BRS audit/scope + 三模式 exact MC |
| 简化冲突计数协议 | PASS（RPR 已接入） | `closeBranch()` 仅消费精确组件局部 CONFLICT，顺序回退并复用既有求和/乘积/undo/cache 清理 | 17.11/17.12；根/兄弟分支/嵌套组件/Reason/cache 专项 |
| 原生冲突恢复 | PASS（已知两项缺陷修复） | 分析失败只顺序关闭当前冲突分支；断言层低于 limlevel 时不强行附着；实际恢复状态规范化 | 17.13；默认回跳/SAT+UNSAT/组件/cache/oracle |
| 根输入特征 | 已实现，验收见 17.14 | 原输入解析边界采集 n/m/nnz/度/等式数；只读元数据，不计算 K、不改搜索 | root input unit + 独立特征/MC oracle |
| BICP | PASS（当前范围） | 双向 probe、failed literal、公共蕴含、正式 guarded Reason；有固定预算 | Gate 2B |
| Cache Bypass | PASS | 整次运行不 lookup/store，作为后续结构改写计数 oracle | Gate 2D |
| Residual cache | PASS（动态读取与快照 ownership） | `effectiveRow()` 统一读取 overlay；entry key 为不可变入口快照；pending→compact 一次转换；lookup 不持模板引用，store/erase 成对 acquire/release；legacy 遇 overlay fail-closed | Gate 2E + snapshot test |
| CS | PASS（residual-view commit） | detached current effective row 调用 RoundingSat saturation；Legacy 只统计，Bypass/Residual 发布可回溯 overlay；attached row/Reason 不变 | Gate 3A + Reason/rollback + oracle |
| GCD | PASS（residual-view commit） | 复用统一 current residual row 与 RoundingSat `divideByGCD()`；只处理 saturated row；EqualityGroup 原子发布；attached row/Reason 不变 | Gate 3B + Reason/rollback + exact MC oracle |
| Cardinality normalization | PASS（residual-view commit） | 短 wrapper 复用 `simplifyToCardinality(true)`；只发布等价 residual 内容，不创建物理 Cardinality propagator；EqualityGroup/Reason/GC 安全 | Gate 3C + postProcess parity + exact MC oracle |
| Pairwise Multi-row SC | PASS（residual-view commit） | 最新 residual target + frozen attached 母版 helper；提交前重验证、一次一系数；EqualityGroup 原子 overlay；attached row/Reason 不变 | Gate 3D + full model-set/batch/Reason/rollback oracle |
| RPR | PASS（同向删除 + 反向区间冲突） | oriented primitive literal/系数签名；精确上下界；hash 后完整判等及重验；同向保留强界，反向 L>U 进入安全计数回退；Reason/等式事务保持 | Gate 4B + 17.12；模型集/三模式/主循环冲突；原生缺陷另见 17.12 |
| Generalized RSR | PASS（exact difference-bound commit） | `min(L_target-L_helper)` 精确充分条件；仅无 overlay 母版 helper；逐次重验删除；可删不同 support bridge 并新增 split | Gate 4C + false-delete/Reason/equality/dependency/split/cache/exact MC oracle |
| RUP | PASS（isolated-UP active-mask commit） | 独立 RoundingSat proof context；当前 trail + 无 overlay 母版 helper；排除 target/learned；精确否定冲突后复验；主 solver 状态不变 | Gate 4D + proof/no-proof/dependency/Reason/equality/deep-undo/budget/cache/exact MC oracle |
| Equality-specific | NOT IMPLEMENTED（无独立增益） | 联合传播、逐方向规范化、整组冗余已分别由现有两方向 + setGroup/RUP 覆盖；剩余新增能力均落入被禁止的变量消元或后续 SC-LP | Gate 4E 数学/源码审计 + 双方向外部蕴含小实例 |
| SB-LP | PASS（GLPK candidate + isolated exact checker） | `sblp()`；signed-literal `GLP_LO` 0/1 MIP；`>2^53` no-change；反向 assumption 仅 `INCONSISTENT` 提交；guarded Reason；构建默认关闭、当前消融 ID 10 | Gate 5-LP-1 + 三种 cache + brute-force MC + sanitizer |
| SC-LP | PASS（joint MIP candidate + exact lower-bound checker） | `sclp()`；目标行同时从 MIP/proof 排除；母版 exact proof 防 overlay 循环；一次一系数/一行；EqualityGroup 原子 overlay；构建默认关闭、当前消融 ID 11 | Gate 5-LP-2 + 三种 cache + full model-set/brute-force MC + sanitizer |
| RIR-LP | PASS（MIP candidate + exact redundancy checker） | `rirlp()`；目标行同时从 MIP/proof 排除；活动母版 proof 防 overlay/删除循环；一次一方向；EqualityGroup 原子 active-mask；Reason/attached row 不变；构建默认关闭、当前消融 ID 12 | Gate 5-LP-3 + 三种 cache + full model-set/brute-force MC + sanitizer |
| Residual overlay | PASS（存储/撤销/读取层） | 单行 revision；EqualityGroup 两方向共享 transaction 并原子回跳；ComponentManager 使用 frozen occurrence 超集并过滤 inactive/removed term | overlay unit + ReferenceKey/split test |

**历史继续位置（已由第 17 节调整）**：Gate 6 Adaptive K。继续前重新查看第 8.4、11.6、12、13.5 节和全部已实现规则的预算/统计；K 只能选择已经验收的高成本增强路径，不能关闭 native UP、Basic 或改变任何规则的数学语义。第一步应先审计真实调用频率、预算命中和现有 `SimpStats`，定义固定配置 oracle 与 K 的状态输入/决策输出；本关不得顺带删除 PMC/WMC/WPMC 旧代码或重写 cache/启发式。

---

## 14. 每关 Codex 必须采用的固定工作循环

1. **先查看指南与真实源码**：核对当前停止点、数学语义、源码入口以及与已有 RoundingSat 功能的重叠，不创建伪代码文档。
2. **先确定 oracle 和失败边界**：覆盖 `>=/<=/=` 正反例、完整模型集合、Reason/rollback/cache/equality 失败路径和预算 UNKNOWN，然后直接实现当前单一模块。
3. **只改统一模块**：规则只在 `core/simplify.h/.cc` 增加短方法；骨架/缓存关卡沿用现有文件，不为规则创建新 `.h/.cc` 或空类。
4. **事务式接入递归**：需要 commit 时才增加 reason/overlay/undo；EqualityGroup 两方向原子处理，cache 模式合法。
5. **完整差分验证**：单项开/关、`>=/<=/=`、Cache Bypass/合法 Native、普通 MC、兄弟分支和非顺序回跳。
6. **设计变化先同步指南**：实现若需要改变数学条件、状态返回或恢复协议，先更新本指南对应章节，再继续当前 C++ 模块。
7. **性能与统计检查**：运行固定小规模数据，记录真实规则命中和开销；只关注本项效果，不变更其他规则/启发式。
8. **同步本指南**：列出真实变更文件、失败案例、测试、配置、已知限制和下一停止点；不再创建独立伪代码文档。

**任何为了测试通过而关闭 conflict analysis 或把内部 probe 冲突冒充真实节点冲突的做法，均视为未通过。验收结论只能声明普通 MC；不得宣称 PMC/WMC/WPMC 或 d-DNNF 获得支持。**

### 14.1 推荐的真正实施顺序（逐项）

| 序号 | 完成项 | 缓存策略 | 必须验收后才能进入 |
|---:|---|---|---|
| 0 | 审计真实仓库、修订指南、保存 baseline | Legacy；只审计 Bypass | 用户审核 |
| 0B | MC oracle、Config UBSan、backjump 覆盖、模式拒绝、operator 基线 | Legacy | 0E |
| 0E | Equality contract：`<=` canonicalization、`=` sibling/group identity | Legacy | 1 |
| 1 | 删除旧空入口；`simplifyNode`、`SimpResult`、正确接入点（尚无联合循环） | Legacy | 2A |
| 2A | Basic/UP/RV view | Legacy，若不改结构 | 2B |
| 2B | BICP 双向引擎与完整 rollback | Legacy，view-only | 2C |
| 2C | BICP failed-literal + 公共蕴含正式提交 | Legacy，若只推导赋值 | 2D |
| 2D | 整次运行 Cache Bypass | Legacy↔Bypass | 2E1 |
| 2E1 | canonical ReferenceKey 与动态 row-version 接口 | Legacy↔Bypass；ReferenceKey oracle | 2E2 |
| 2E2 | EDPLLSim 风格 packed key + RowTemplatePool | hash + full compare | 2E3 |
| 2E3 | PBMC component stack / father-descendant / backjump ownership | Bypass↔Residual | 2E4 |
| 2E4 | 模板生命周期、实例 clear、age + MB 淘汰 | Bypass↔Residual | 2E5 |
| 2E5 | Legacy↔Bypass↔Residual cutover 验收 | Residual；Bypass 作 oracle | 3A |
| 3A | CS（单行系数饱和） | Residual↔Bypass | 3B |
| 3B | GCD | Residual↔Bypass | 3C |
| 3C | RoundingSat cardinality normalization 接入验收（非新算法） | Residual↔Bypass | 3D |
| 3D | Multi-row SC（目标行 + 一条 helper，一次一系数） | Residual↔Bypass + overlay | 4A |
| 4A | RIR（正式状态维护） | Residual↔Bypass | 4B |
| 4B | RPR | Residual↔Bypass + overlay | 4C |
| 4C | RSR | Residual↔Bypass + overlay | 4D |
| 4D | RUP | Residual↔Bypass + overlay | 4E |
| 4E | Equality-specific（仅在证明有独立新增效果后） | Residual↔Bypass + equality-group overlay | 5-LP |
| 5-LP-1 | SB-LP，GLPK candidate + exact checker | residual 或 Bypass | 5-LP-2 |
| 5-LP-2 | SC-LP，全活动 helper 候选 + exact lower-bound checker | residual 或 Bypass | 5-LP-3 |
| 5-LP-3 | RIR-LP，GLPK candidate + exact checker | residual 或 Bypass | 6 |
| 6 | Adaptive K、预算消融 | residual | 最终集成 |

> residual cache 现在放在**所有系数/约束结构简化之前**。这样 CS、Multi-row SC 以及后续 RPR/RSR 都从第一天起在正确 identity 下测试；Bypass 始终保留为无缓存计数 oracle。

> 表中每个算法项都直接执行“查看本指南/源码 → 单模块实现 → 测试 → 同步本指南”，不再设置 P/I 两个回合，也不再要求独立伪代码文档。

---

## 15. Codex 单项任务与验收提示词（可直接复制）

### 15.1 Prompt 0：只审计并修订指南

> （已于 2026-11-24 执行并按用户决定补充）完整阅读第 0.1 节真实存在的资料和源码，只输出 `docs/inprocessing/00_code_audit.md` 与本 v1.1。核对调用点、cache、Reason 生命周期、学习约束可见性、普通 MC、回跳、frozen ComponentManager，以及 EDPLLSim CS/SB-LP/RIR-LP/GLPK 与 Pairwise Multi-row SC 指南；运行 Release、最小例与 sanitizer；如实记录 baseline FAIL。禁止修改根预处理和简化算法。完成后停下等待审核。

### 15.2 Prompt 1：查看指南并实现下一单项模块

> 先完整查看本指南顶部状态、对应技术章节和真实源码，只实现当前停止点指定的一个技术或基础设施模块。不得创建伪代码文档，不创建规则专属源码，不顺带实现其他技术。先保存 oracle baseline，再做 `>=/<=/=`、回溯/回跳和合法 cache 模式差分。需要结构改写时，必须通过 2D/2E cache 边界并使用 residual/equality-group overlay，同时以 Bypass 作 oracle。完成后把真实接口、测试、限制和下一停止点同步回本指南。

### 15.4 Prompt 2：验收失败后的修复

> 上一关未通过。仅修复已记录的失败项，保留相同随机 seed 和最小反例，不能改动其他规则/缓存算法/启发式掩盖问题；重新跑全部本关 MC oracle、模式拒绝、ASan/UBSan、回跳及 cache bypass，并把结果更新到本指南。未 PASS 不进入下一关。

### 15.5 Prompt 3：缓存专项

> 现在开始**关卡 2E residual component cache**。先复验 2D Bypass；再按 2E1–2E5 完成 canonical `ReferenceKey` oracle、EDPLLSim 风格 `TemplateID + exact gap` 紧凑键、probe-only lookup、insert acquire、full compare、PBMC father/descendant ownership、模板 refcount、实例 clear 和 age+MB 淘汰。只维护普通 MC count payload。禁止用旧 ClID 代表新系数，禁止在 key normalization 时修改 attached solver 约束。全部验收后把状态同步到本指南。

### 15.6 Prompt 4：最后才做 Adaptive K

> 所有独立规则、SB-LP/SC-LP/RIR-LP exact checker 和 residual cache 均通过验收后，才在 `simplify.h/.cc` 增加 `adaptiveK()`。保留变量→系数→约束和 CS→GCD→RoundingSat cardinality normalization；K 只选择已经验收的 BICP、Multi-row SC、SC-LP 等高成本增强路径，不关闭 UP/RV/Basic。与固定配置逐组消融，只报告普通 MC。

---

## 16. 独立来源与尚未确认之处

### 16.1 实际可用的依据

- `PBMC_CURRENT_ARCHITECTURE_CN.md`：当前入口、主循环、分解/cache 与接入风险；
- `PBMC_CODE.md`：项目结构、计数状态和扩展位置；
- `PBMC_SIMPLIFICATION.md`：简化与冲突学习的数学/工程背景；
- `PBMC_FILE_AND_DIRECTORY_GUIDE_CN.md`：构建、持久副本与目录职责；
- `AAAI_EDPLLSim/EDPLLSim_Cache_AdaptiveK_to_PBMC_Guide.md`：cache identity 和 Adaptive K 的迁移原则；
- `AAAI_EDPLLSim/src/cache.h/.cc`、`solver.cc` 与 `linear_constraint.cc::findCache/insertCache/initializeCacheForInstance`：component cache 的 canonical key、模板池、lookup/insert、生命周期和淘汰真实实现；
- `paper/PBMC_Pairwise_MultiRow_SC_Codex_Guide_v1.0_CN.md`：两行 Multi-row SC 定理、精确下界、一次一系数反例与测试来源；
- `docs/inprocessing/00_code_audit.md`：`819fd7e` 真实源码和运行证据。

v1.0 所列四份缺失文档不再作为依据。

### 16.2 本指南的限定与需要 Codex 实证的事项

1. 新接口、短方法名和命令行名称仍是后续实施建议；简化源码固定为 `core/simplify.h/.cc`，已确认 CMake 需要显式添加 `core/simplify.cc`。
2. 已取得并编译真实源码；Prompt 0 后的 0B/0E 已让普通 MC oracle、backjump 动态覆盖、三种 comparator、EqualityGroup、Release 与 ASan/UBSan 基线通过；PMC/WMC/WPMC 历史结果只保留在审计记录中，不属于实施门槛。
3. BICP、Multi-row SC、RUP、Generalized RSR、Equality-specific、SB-LP、SC-LP、RIR-LP 需配套精确 proof/checker 和同一当前保留公式前提；不能将临时 probe、演示、历史 proposal 或 GLPK `optimal` 当作完整的递归证明。
4. LP 技术的正确性证书与 attached Constr 的替代方案仍需逐关证明；residual cache 的接口与 EDPLLSim 迁移边界已审计，但其实现正确性必须在 2E1–2E5 逐项验收，不能由 Prompt 0 代替。
5. 0E 已建立 `=` 两方向的递归层 group identity 与精确 `<=` 前端语义；这只是所有规则的输入基础，不代表任何后续简化规则已经 Equality-aware 验收。
6. 本指南只保留已确定规则，不把未提供的研究候选清单写成实现承诺。

**最终验收标准**：每项技术完成后均把真实接口、测试、限制与下一停止点同步到本指南；关卡 0B/0E 先让普通 MC oracle、三种 operator、EqualityGroup、模式拒绝与 sanitizer 基线通过；随后每条规则独立 on/off 的 `>=/<=/=` 模型集合与 oracle 一致；BICP 双向共享结果且完整恢复假设 trail/Reason；Multi-row SC/SC-LP 一次只提交一个系数且 helper 依赖有效；非根赋值有合法且生命周期安全的 Reason，EqualityGroup/Residual/ComponentManager/solver 在任意恢复路径一致；只有全局逻辑后果的 learned row 可保持 solver-only；Bypass 安全，residual cache 不 false hit；GLPK 只产生候选，最终变化通过 RoundingSat exact checker；RoundingSat cardinality conversion 只作为既有规范化能力接入；所有算法规则集中在 `simplify.h/.cc`、使用短方法名、沿用共有数据结构、只增加必要接口与统计；Adaptive K 最后加入且不覆盖规则本身。


---

## 17. 2026-12-01 v3.1 补丁对齐审查与后续执行合同（v1.2）

本节按当前工作树核对，HEAD 为 `734ebfc`，另有尚未提交的先前实现。v3.1 是用户提供的设计草稿，内含执行提示、类名、伪代码、历史代码推断；这些不是当前 API，也不自动覆盖用户“统一 simplify.cc/.h、短命名、单一 ablation、不要新增伪代码文档”的要求。本节解决冲突；前文带日期的 PASS 是历史验收记录，不能替代本轮测试。

### 17.1 差异矩阵与实施取舍

| 补丁项 | 当前代码证据 | 审查结论 / 决定 |
|---|---|---|
| D01 BRS 合并 | `Counter.cc::count_main/runPropagationWithoutLearnt/simplifyNode`；`simplify.cc::brs` | 17.10 已物理合并：一个 `brs()`、一个 ablation 1。先审计当前组件原生行，再按真实 residual/overlay 提交满足行失活；Stage III 不再调用 RIR。删除旧 RIR=7，其后编号前移。 |
| D02 逻辑 RV | `Simplifier::current/effective`，`ComponentManager::effectiveRow` | 已有；trail 代入 residual，未物理删除 solver 列。沿用。 |
| D03 在线 RoundingSat | `count_main` 的 UP、`analyzePBMC2/ResolveWithoutLit/bjResolve` | 已有；无冲突传播后才简化，提交赋值/结构变化后 continue；`syncAssign` 在最终分解前执行。无需按草稿提前复制同步调用。 |
| D04 根规范化 | `Counter::addRows`、`roundingsat/ConstrExp.hpp::postProcess`；`cs/gcd/card` | 根/新建学习行与动态 residual 是不同对象；继续复用 RoundingSat，不重新实现公式。 |
| D05 Equality-GCD | `Instance.cc::load`、RowInfo/EqGroup、`setGroup` | 两方向与原子事务已有。拆分前 GCD 整除检查是可选新优化，尚未作为独立模块实现；不为 K 重写根预处理。 |
| D06 dirty normalization | `syncDirty/needs/done` 及 `cs/gcd/card` | 17.9 已实现 occurrence 赋值事件、overlay revision 与各阶段独立 dirty 位；跳过未变行的 residual 构造/规范化。仍遍历行 metadata，不宣称全流程工作队列化；跨行 SC/RUP 的候选搜索未改为 dirty 缓存。 |
| D07 RPR | `rpr` 的 gcd/ceil、按变量 ID 定向的 primitive literal/coefficient 向量、上下界及完整 terms 比较 | 17.12 已扩展反向区间：L>U 精确冲突接 17.11；L<=U 不判 SAT、不合并等式。hash 现在混入系数，减少原同 support 假候选；删除 helper 依赖限制保留。 |
| D08 SC 候选 | 原 `sc` 全行对遍历、逐项乘积检查重叠；本轮改为 `rowOccurrences` + Top-Q | 本轮单独完成的代码模块，见 17.4；精确有理下界、一次一系数、提交前重验证沿用。 |
| D09 事件协议 | `SimpResult/SimpStatus`；每次提交后立即返回 | 小 enum 足以表达当前单项提交。保留；不照搬草稿的多 delta/vector/TerminalStatus。满足行仍用已有 ROW_REMOVED，统计由 BRS 区分；SOLVED/自由因子交原计数栈。 |
| D10 RUP/LP 自证 | `rup/sclp/rirlp` 各自隔离 proof、排除 target；`exactCheck` | 已有测试；不导入任意主 solver learned 行充当目标删除证明。GLPK 是 0/1 MIP 候选器，不能称其浮点 optimal 为证明。 |
| D11 Adaptive K | 尚无 PBMC `adaptiveK()`；EDPLLSim `adaptive_k.cc` 已查阅 | 设计纳入 17.5；先完成增量基础与预算身份，再分根结构采集、K 计算、阶段选择三个可验收模块。 |
| D12 MC | `Config` 和 `simplifyNode` 的 mode/DDNNF 检查 | 已有；保留拒绝门。旧加权/投影代码删除是另一任务。 |
| Cache 颗粒度 | `ComponentCache.cc` 的 `RowTemplatePool/pendingKey/compactKey/requestValueOf`；`Component.h::storeValueOf`；`ComponentManager::referenceKey/effectiveRow` | EDPLLSim 风格内核已迁移并适配 PBMC ownership；不重新实现、不开第二套 cache、不再按“缺 cache”设计。 |

可复现现有回归入口为 `ctest --test-dir build-lp --output-on-failure`（含 `gate_3d_sc_committed_unit`、`gate_2e_residual_cache`、`gate_4b_rpr_unit` 与 LP 三关）；非 GLPK 构建使用 `build`。小规模通过意味着已覆盖用例通过，不等于对全项目或大规模性能的完整证明。

### 17.2 数学及递归协议审阅结论

- CS 的 `min(a,gap)`、不等式 GCD 的 ceil、Cardinality 的两端子集和判据，以及 SC 的有理仿射最小界，与现有实现方向一致。等式只能逐方向处理并成组发布；直接饱和未拆等式会改变模型集合。
- SC、RSR、RUP 的证明不是“support 相似即蕴含”。Jaccard、hash 和超图邻接都只筛候选；仍须保留精确下界/冲突证明。SC 一次一系数是必要条件，不改为批量提交。
- 当前加强后的 active overlay 至少蕴含对应母版；结合各次严格全系统等价提交，可继续在其余有效母版中作保守证明。新检查必须排除 inactive helper、目标母版和未经检验的 learned 推导，不能依赖缓存命中替代证明。
- 初次审查时 `count_main` 尚不接收 CONFLICT。17.11 已接入组件局部精确冲突的安全顺序回退；只有生产规则已经严格证明当前组件在真实 trail 下无解时，才可输出此状态。缺少证明、临时 probe 冲突、UNKNOWN/BUDGET 和依赖其他未求解组件的全公式冲突均不能冒充该证书。原生冲突对象继续走原分析/选择性学习路径，不人为构造 Reason。
- 初次审查发现预算常量主要是**每次规则调用**的上限，提交后外层 continue 会重新初始化局部工作量。该问题已在 17.7 中修复：按组件/决策前缀识别一次节点访问，共享各规则的累计额度。真实回跳和分解开启新访问，必要 UP 不受可选预算停止。
- `current()` 先构造 residual 再由部分规则计费，输入读取和大整数位运算并未全部硬限；50ms checker 是局部时间限制，亦非完整实例上限。这是资源控制边界，不能把现有预算统计宣称为严格 CPU 上界。
- 已知 `ComponentManager::gaps_` 仍为 int；cache 的 exact gap 序列化已经是大整数，但不代表整条分解路径支持任意大 gap。现有超 INT_MAX 限制必须继续公开，未来独立修复。
- Basic/RIR 合并与 CS/GCD/CD dirty 去重已分别完成（17.10、17.9）。RPR signed-affine 扩展仍是后续独立模块；不以大规模重写公共结构解决这些不同问题。

### 17.3 已迁移 cache 的真实合同

当前架构是“一个 PBMC cache + 内容模板池 + 可回溯 residual overlay”。

1. 行模板保存规范的文字/系数；gap 单独精确编码。SC/CS 改变内容后新组件生成对应模板；内容相同可复用母版 ID，同母版不同 gap 使用不同组件键。
2. lookup 只 probe；缺模板直接 miss，不在 miss 时永久分配。store 才 acquire 引用，并把 pending 入口键一次性压缩为 compact key；hash 后完整字节比较。
3. 零引用模板可以暂留并再次唤醒；真正回收/复用 ID 之前必须没有 live cache key 引用。删除、污染清理、age/MB 淘汰、实例结束需释放 ownership。
4. 已进入组件的 key 是**入口子问题快照**。内部全系统等价简化不刷新父 entry；该组件的最终 count 存回入口键。之后创建的子组件按最新 residual view 建键。
5. Legacy 遇 overlay 拒绝；Bypass 保留组件/Decision 栈但不 lookup/store；Residual 支持当前实际结构变化。K、排序、预算和 revision 序号不进入数学键。
6. `searchComponent` 与 key builder 复用有效残余内容；frozen occurrence 只作超集，动态 active/support 过滤不能省略。无需把 EDPLLSim 整数域 ranges、floor 或稠密矩阵复制过来。

### 17.4 SC 与未来 DHP-P：共享 incidence，按需导出

**数学角色**：Pairwise SC 无需运行超图划分。令变量为顶点、每条行的 support 为超边，现有 occurrence 正是其倒排 incidence。候选行图不应通过全量两两求交预先物化。

**本轮实现**：

- 在现有 `ComponentManager` 增加只读短接口 `rowOccurrences(Var)`，使用零基 Component 变量号；返回 frozen ClID 序列，不暴露可写容器，不增加第二套 manager。
- `sc()` 从目标 residual support 遍历 incidence，过滤当前组件、self、inactive/非 open helper；再核对 immutable helper 的当前母版 residual support，避免原始 incidence 的 stale 边进入评分。
- 对目标整行支持集与 helper 支持集的 Jaccard 作整数交叉比较，保留 Top-8；并列按稳定 RowVersion 排序。这里是**整行级**便宜预选，尚非每个目标项余项的逐项 Top-Q，也不保证最大收益；精确证明仍排除当前目标项。
- occurrence 访问、support 核验、比例候选文字比较纳入现有 200000 work；最多 128 pair、每 pair 最多 4 个 ratio。截断允许漏掉机会，不改变证明标准；同一目标提交后立即重建，不缓存跨分支候选，所以无需新增候选 undo 图。
- 增加 `SC occurrence visits / SC candidate helpers`；用“前十条低相关 helper 后仍选中高相关行”“inactive helper 不入选”“20 条互不相交行不产生 pair”等用例验证索引。
- 本轮只是候选搜索模块；附着约束、Reason、缓存身份和原精确证明/提交算法沿用。全局行收集仍存在，不能称整体复杂度已经线性。

**DHP-P 后续方案**：EDPLLSim `heuristic.cc::build_hypergraph` 实际使用**对偶超图**：约束为 cell、变量为 net，xpins/pins 列出每个变量涉及的约束。其扫描稠密矩阵的做法不适合直接迁移；PBMC 从上述 incidence 和同一 `effectiveRow` 导出当前分量稀疏快照，再作局部 cell/net 编号。过滤已赋值变量、inactive/已满足行，等式两个活动方向明确映射；cache 模板 ID 不充当 partitioner 的 row ID。

RoundingSat 的 watch 列表服务传播，通常仅覆盖被 watch 的文字，不能当完整变量—行 incidence。ComponentManager 已有全量基础关联，且与计数组件身份对齐，因此优先复用它。DHP-P 真正接入时再确定 PaToH 依赖、许可、分割参数、预算和 cutset 到分支变量的映射；本轮未引入 partitioner，也不修改现有 VCIS/TD。若未来规则新增变量/非零项，冻结 incidence 不再是超集，必须另行更新接口合同。

### 17.5 PB 数据规模下的 Adaptive K 设计（根诊断见 17.17，选路待实现/待标定）

根一次的参照公式保持：
`P=m0(m0-1)/2`，`Jreg=sum(Jij)/(P+1)`，
`K*=clip(round_half_up(n0*(1-Jreg)),1,n0)`；n0=0 则 K=0，m0<=1 则 K=n0。支持集忽略极性、精确合并同变量净系数、移除净零项；原等式按**原输入一条**计数，不按两方向重复计。

snapshot 应在根推理/行删除之前采集。实际接入点需在 `PBInstance::load` 的解析边界核对（`PBcounter::load` 已在之后调用它），原 source ID 只作归属，不把 postProcess 后冻结行当原输入。保留原声明 n/m 与实际解析的变量/行数分别记录；头部注释是元信息，不能代替解析或决定完整 MC 自由变量归属。

2026-12-01 实际读取 `benchmarks/opb` 的每个 OPB 首行头部，得到：

| 家族 | 文件数 | 声明 n：最小/中位/最大 | 声明 m：最小/中位/最大 |
|---|---:|---:|---:|
| auction | 1000 | 5 / 91 / 252 | 1 / 9 / 20 |
| knapsack | 1000 | 5 / 164 / 300 | 1 / 10 / 20 |
| graph | 1500 | 1 / 82 / 300 | 2 / 1211 / 44552 |

这些只是本地数据头部统计，未核验各文件实际 nnz，也未测性能；未来外部 PB 集可远大于本表。m=44552 时 P=992418076，实现应精确计算而不能用 int 乘积；约为 9.92 亿 pair。即使 n 很小也不能无预算使用全 pair。EDPLLSim 的稠密 bitset + GMP 有理和不能直接作为默认大规模算法。

后续分步验收：

1. **根特征采集（已实现，见 17.14）**：一次记录 declared/parsed n,m、nnz、support size、平均/最大变量度、密度和原 equality 数；记录采集主体时间、固定元数据大小和临时 map 条目数，后两项不冒充总内存/RSS。n/m 相同的不同系数/稀疏结构不能被视作同一成本。
2. **有预算的根 K（统计已实现，见 17.17）**：小实例精确全 pair 作 oracle；大实例使用 incidence 枚举有交集行对（无交集项为零，但 P 仍是全部原行对），只在 work/临时条目/有理数位数预算允许时继续。高频变量仍可能产生平方 pair，必须提前停止；预算不足保持原选路并明确报告 K 不可用，不能偷偷返回不完整和。
3. **采样研究独立标记**：若采用固定 seed 的均匀行对采样，必须报告样本数、均值、方差/置信范围、计算成本及这是 estimated Jreg；不得把只采重叠行对的有偏均值代入全 pair 公式。大 P 时 P/(P+1) 接近 1，也不代表样本置信度。
4. **阶段选择**：同一根 K 搜索期不重算；每阶段读取当前组件**未赋值变量**数（topComponent.nVars 是存储范围，不能直接代替当前数量）。基础 UP/BRS、dirty CS/GCD/CD、基础约束维护保留；可选 BICP/SC/RUP 与 SB-LP/SC-LP/RIR-LP 的路径按 n<=K / n>K 选择。LP 未编译/变量或输入预算超限时明确 fallback，不能等价于“LP 运行成功”。
5. **PB 标定**：同时看 m、nnz、密度、高度变量、系数 bitwidth、平均行长、候选/证明成功率和 LP 调用成本。已有 LP 路径超过 64 个局部变量即预算退出，与本地 n 可到 300 的事实必须一起考虑；K 选择 LP 仍需资源可行性门。先保持上述公式作为可复现实验参照，再单独研究预算映射或新 K，不能无实验宣称 EDPLLSim 参数适用 PB。
6. **消融**：固定现有全开基线、Always NonLP、Always verified LP、固定 K、root adaptive K、显式采样 K 分别记录；所有 count 与独立 oracle 一致，最后比较速度/内存/分解/cache 收益。

不为 K 新增独立源码或复杂 Policy 类：算法继续集中在 `simplify.cc/.h`，原始输入特征在现有 Instance 层采集（17.14）。17.17 已加入 Jaccard/K 根诊断，不启用 K 调度；DHP-P 仍未编码。策略与消融的具体接入参数留待独立阶段冻结。

### 17.6 修订后的执行顺序与本轮验收

优先顺序：**SC incidence/Top-Q（完成） → 节点身份/共享可选预算（完成） → BRS 物理合并及 normalization dirty（完成，17.10/17.9） → 简化冲突安全计数协议（完成，17.11） → signed-affine RPR（完成，17.12） → 原生冲突恢复修复（完成，17.13） → 根特征/K 计算 → 三阶段 K 选择与 PB 标定 → DHP-P 独立接入**。安全预算与正确恢复不能省略；K 不得掩盖原生搜索错误。

本轮默认非 GLPK Release 30/30（4.39 秒）、GLPK Release 36/36（4.78 秒）、GLPK Debug + ASan/UBSan 36/36（51.30 秒）均通过，含新增三个 SC 索引用例。sanitizer 使用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，LeakSanitizer 未纳入声明。`core/{Component.h,Counter.cc,simplify.h,simplify.cc}` 已与 `pbmc-mod/core` 逐字节同步，`git diff --check` 通过；没有创建提交或覆盖既有未提交工作。

复现：`ctest --test-dir build --output-on-failure`、`ctest --test-dir build-lp --output-on-failure`；本轮 sanitizer 构建位于 `/tmp/pbmc-v12-asan`，采用 Debug、`-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer`，启用本地 GLPK。日志为 `/tmp/pbmc-v12-{default-tests,tests,asan-tests}.log`。这些耗时仅是本机小回归耗时，不是性能提升证据。

上述为 SC 模块验收，未执行大规模性能、DHP-P 或 K 实验。节点身份与共享可选预算的后续实现见 17.7；旧 v1.1 与用户 v3.1 草稿保留作来源，之后统一更新本 v1.2。

### 17.7 节点身份与共享可选预算（2026-12-01）

**实现范围**：本关只完善可选规则的资源控制和调度，继续使用 `SimpResult`、既有 `SimpStats` 与 `simplify.cc/.h`。没有新增算法开关、规则文件、cache manager 或数学推导。

- `SimpBudget` 保存当前 `Component*`、正式决策文字前缀，以及节点进入时的统计快照。`left()` 通过现有单调累计计数减去快照取得剩余额度，不维护第二套重复计数器。组件 cache ID 可复用，故不以它单独充当节点身份。
- 同一次组件访问中，正式蕴含后的必要传播、CS/GCD/SC 等价改写及失活引起的 `continue` 继续使用同一预算；overlay revision、trail 长度增长不自动补满额度。不同决策前缀或组件进入新访问；真实回跳、分解结束和新一轮计数显式清除旧预算身份，防止组件地址/决策层号复用。
- `simplifyNode()` 用函数局部作用域标记当前简化执行。BICP 临时 decide/backjump 发生在该作用域中，恢复假设后保留节点预算；作用域退出/异常自动清除执行标记。主搜索真实回跳仍恢复 overlay 并清除访问身份。这里定义的是**一次节点访问额度**，不是跨子树保存父节点额度的全搜索账本；返回父节点重新访问可以获得新额度。
- BICP、SC、RSR、RUP、SB-LP、SC-LP、RIR-LP 分别在自己的额度内跨重复调用累计。规则之间不争用一个没有单位区分的总池；“共享”指同一节点内的各次规则调用共享该规则额度。必要 UP、BRS、CS/GCD/Cardinality 和现有 RPR 不被这些可选额度关闭。
- 调度入口统一处理状态：实际 `IMPLIED/ROW_CHANGED/ROW_REMOVED` 提交后立即返回，保证原联合循环；`BUDGET` 只记录可选工作停止并继续后续规则。若后续提交有数学进展，返回该进展；若全部无进展且任一规则耗尽额度，最终返回 BUDGET。修复了 SC/RSR/RUP 的预算结果可能提前跳过后续 RIR/LP 的旧行为。
- 修复 RSR 复验工作量从 0 重新起算的问题；初始两个方向检查和最终复验现在共用剩余额度，复验不能在额度不足时提交。SB-LP 也把输入文字工作量纳入累计；三种 LP 即使因大输入提前拒绝，已经收集的输入工作仍记账，避免每次 `continue` 免费重扫。

本关累计限额如下，数字仍为之前固定配置，含义从每次调用改为每次节点访问：

| 规则 | 累计候选/调用额度 | 累计 work 额度 |
|---|---|---:|
| BICP | 32 个候选变量（两方向共享候选） | 200000 deterministic probe work；单方向仍为 50000 |
| Pairwise SC | 128 pair，每目标 Top-8、每 pair 最多 4 ratio | 200000，含候选 incidence/文字比较/复验 |
| RSR | 4096 无序 pair，两个蕴含方向分别检查 | 200000，含复验 |
| RUP | 32 个目标 | 200000 输入 proof 工作，含复验 |
| SB-LP | 16 个目标变量、32 次 MIP | 200000 输入 + exact proof work |
| SC-LP | 8 个目标行、32 个目标项、32 次 MIP | 200000 输入 + exact proof work |
| RIR-LP | 8 个目标行、8 次 MIP | 200000 输入 + exact proof work |

**边界**：这些仍是可选操作的启动/计费额度，不是严格墙钟上限。原生 UP 必须完成；单次 probe/exact checker 完成后才知道实际工作，最后一项操作可能超过预估，之后不再启动该规则。LP 单次 simplex/intopt 各 50ms、exact checker 0.05 秒和 50000 输入门槛继续保留；初始 residual 收集、大整数位运算、排序分配等尚未全部纳入硬中断。本关不声称解决整个实例的资源上限、dirty 去重或超 INT_MAX gap 边界。

**测试**：新增 `budget-test` / CTest `revision_node_budget_unit`。覆盖节点内等价改写后累计额度、正式蕴含后保持额度、BICP 临时回滚不重置、真实回跳/组件切换/同层另一分支重新建额、可选预算耗尽不跳过后续基础规范化、RSR 复验剩余额度不足不提交，以及三种 LP 的累计 MIP 达限不再调用。BRS 合并后相应测试改为 BICP 耗尽后 GCD 仍可提交，不再假设后段存在 RIR。靠近额度边界的用例直接注入累计统计值，独立验证资源门；其余完整计数由既有 oracle/三模式/回跳回归验证。

**本关验收（PASS）**：基线 HEAD 为 `734ebfc`。默认非 GLPK Release **31/31**（4.73 秒）、GLPK Release **37/37**（6.34 秒）、GLPK Debug + ASan/UBSan **37/37**（51.15 秒）均通过。sanitizer 仍使用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，未启用 LeakSanitizer。日志为 `/tmp/pbmc-budget-{default-tests,tests,asan-tests}.log`，sanitizer 构建目录沿用 `/tmp/pbmc-v12-asan`。这些是小规模正确性回归耗时，不是大数据性能结论。

`core/{Counter.h,Counter.cc,simplify.h,simplify.cc}` 与 `pbmc-mod/core` 对应文件逐字节一致，`git diff --check` 通过。新单测初次将 RSR 两方向检查误算为单方向的费用，已修正边界预期并在三种构建中重新通过；没有改动数学证明以迎合测试。

预算模块后的 Basic/RIR 共享检查曾见 17.8，随后已统一成 BRS（17.10）；normalization dirty 调度见 17.9，继续不混入 Adaptive K 或反向 RPR。

### 17.8 Basic/RIR 共享行检查（2026-12-01，历史，已由 17.10 替代）

本节记录物理合并之前的中间版本；`RowCheck`、两个入口和编号 1/7 均已删除，不作为当前接口或兼容要求。

**数学边界**：Basic 检查 RoundingSat 的 attached 原行，RIR 使用当前 residual/overlay。只有没有 overlay 的行，二者在相同 trail 下才可直接共享 gap 的已满足/开放结论。不能因为原行满足就忽略强化后的 overlay，也不能因 overlay 满足而篡改原生传播审计。

- `Simplifier::run()` 持有本次调用局部的 `vector<RowCheck>`；每项只保存 scope、已满足状态及是否可复用三个布尔量，按现有 `rows_` 的存储位置索引，不用 CRef、cache ID 或新全局状态表。仅当 Basic 与 RIR 同时启用时分配它。
- Basic 在原有附着行扫描中填入结果；RIR 复用同一个组件范围和无 overlay 行的结论，省去第二次构造 scope 哈希及该行的 residual 文字扫描/临时 PB 表达式。Basic 关闭时 RIR 继续独立收集 scope 并执行原检查；RIR 关闭时 Basic 不分配共享结果。两个消融编号仍为 1/7。
- 有 overlay 的方向明确标记为不可复用；RIR 按原 `current()` 读取真实内容，保留 Legacy fail-closed、active 与 equality identity 校验。等式仍检查两个方向并由一次 `setGroup()` 原子发布满足方向的 active 状态，attached row、Reason、allocator、watch、cache 入口 key 均不改变。
- Basic 的漏传播检查由“保存全部未赋值系数后逐个比较 slack”改为同时累计最大未赋值系数。`exists(a>slack)` 与 `max(a)>slack` 等价；无需那一份临时系数数组，恒真/冲突及漏传播异常语义不变。
- 规则顺序不变：Basic 仍在 BICP 前，RIR 仍在系数阶段之后。中间任何正式赋值、变行或失活提交都会立即返回并进入下一次调用，局部结果随之销毁；BICP 的临时探测必须完整恢复状态，UNKNOWN/BUDGET 不得留下真实赋值或结构变化。没有创建跨调用的状态缓存，因此回跳、兄弟分支、GC 和后续 dirty 调度不需额外撤销本结果。
- `RIR reused checks` 统计复用的检查次数，`RIR row scans` 统计重新读取 residual 的次数；等式事务可能重复读取同一方向，因此二者不是唯一行数。原 Basic/RIR calls、rows、proposal、commit 统计保留原含义。该优化仍遍历行 metadata，不声称整个简化循环已实现 dirty 调度。

**专项验证**：扩展现有 `rir-test`，没有创建新规则源码或独立伪代码文档。覆盖 Basic 开/关、Legacy/Bypass/Residual、等式原子事务、live Reason、回跳、无 overlay 时 `rir_scans=0`、有 overlay 时禁止复用、BICP 正式蕴含后重新检查以及兄弟分支从开放转满足时重新检查。overlay 两个反向活动界用例是明确标记的故障注入，用于校验数据源选择，不把注入本身声称为合法数学简化。原 Basic 的漏传播故障与 GC 回归继续执行。

**验收（PASS）**：默认非 GLPK Release **31/31**（4.89 秒）、GLPK Release **37/37**（5.93 秒）、GLPK Debug + ASan/UBSan **37/37**（51.57 秒）均通过。sanitizer 使用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，LeakSanitizer 未纳入声明。日志为 `/tmp/pbmc-brs-{default-tests,tests,asan-tests}.log`，sanitizer 继续使用 `/tmp/pbmc-v12-asan`。这些时间是小回归验证耗时，不代表大规模数据性能收益。

仅 Basic+RIR 的 `tests/inprocessing/cases/or_ge.opb` 检查得到：Basic rows=5，RIR rows=3、row scans=0、reused checks=3、commits=2，exact MC=3。运行参数为 `-no-td -mode=0 -inprocess -simp-cache=residual -ablation=2:3:4:5:6:8:9:10:11:12:13 -vs=0`；它证明本例省去了 RIR 的额外文字扫描，不声称所有规则或所有节点均零扫描。

`core/{Counter.h,Counter.cc,simplify.h,simplify.cc}` 与 `pbmc-mod/core` 对应文件逐字节一致，`git diff --check` 通过。沿用已有未提交的节点预算改动，没有建立新提交或清理用户工作树。

后续 CS/GCD/Cardinality dirty 模块见 17.9；这里的 Basic/RIR 仍是共享计算、保留两个调度入口，没有把两个函数物理合并。若未来统一为单个 BRS 函数，应另行明确 RIR 移到 Stage I 的执行时点变化，而不是用包装函数冒充减少了工作。

### 17.9 CS/GCD/Cardinality dirty 调度（2026-12-01）

**数据与调度**：在统一 `simplify.h/.cc` 中增加短接口 `syncDirty/needs/done`，Counter 仅持有一个 `SimpDirty`。每条行按既有 ComponentManager ClID 保存 overlay revision 与 CS/GCD/CARD 三个独立 pending 位，复用原 occurrence，不复制第二套变量—行图；不保存 solver CRef，也不缓存完整 residual 内容。

- `syncDirty()` 在 BICP/SB-LP 无正式蕴含、准备进入规范化阶段时执行。比较上次与当前 trail 的共同前缀，对新增和撤销文字分别沿 occurrence 唤醒相关行。冻结 occurrence 是保守超集，允许多唤醒；范围外行的 pending 位保留，不能由当前组件提前清除。
- 比较现有 overlay revision，变行/失活时唤醒该方向的三阶段；等式 `setGroup()` 为两个方向发布 revision，因此两边均正确唤醒。没有改写的 attached 根行已经经过 RoundingSat `postProcess()`，初始为 clean；后续根传播赋值仍通过 trail 事件唤醒相关行。
- 额外观察 `SimpRows::undos()`：发生 overlay 撤销后保守唤醒全部 attached 行。原因是“提交后未再同步就回溯”时，恢复 revision 可能恰好与上次观察相同，仅比较 revision/当前 trail 新尾部可能漏掉被撤销的处理。首版接受回跳时多检查，后续有性能证据再研究逐行 undo 事件。
- 各规则只在 `needs()` 为真时构造 residual 和调用原 RoundingSat 规范化；完成后 `done()` 只清本阶段的位。禁用规则不消费其 pending 位，保持单项消融和以后切换启用状态的正确性。CS 改写引起的新 revision 在下一轮唤醒 GCD/Cardinality，SC/SC-LP 真实改写亦走同一路径。
- 等式任一方向需要处理时，另一方向保留其当前 effective 内容并由原 `setGroup()` 原子发布；未处理的干净方向不会被空内容覆盖。原始 solver 行、watch、Reason、cache 快照和计数控制流不变。GC 不改变数学状态，故不会仅因 CRef 搬迁重新规范化。
- `count_main()` 新搜索实例清除 dirty 状态；普通组件切换不清掉尚未处理的全局 pending 位。BICP 临时分支不调用 dirty 同步，恢复后的 trail 相同就不会误唤醒。

**统计与边界**：新增 `Normalize row wakes/occurrences` 和各规则的 `clean skips`；原 `CS/GCD/Cardinality rows` 现在反映实际读取的活动 dirty 行，而非未变化行的重复扫描。仍需扫描行 metadata、核对 overlay revision、比较/复制 trail，当前不是完整 FIFO dirty 队列；撤销时仍全局保守失效，也未把 SC/helper、RPR/RUP 的搜索结果做增量缓存。不可据此宣称整个 solver 线性化或获得数据集加速。

**验证**：新增 `dirty-test` / CTest `revision_normalize_dirty_unit`，覆盖根规范化不重跑、重复稳定调用零新增规范化扫描、无关自由变量不唤醒、CS/GCD/Cardinality 独立完成位、纯等价 overlay 改写、SC 改写唤醒 Cardinality、等式事务、GC 不重扫、撤销恢复、未同步新 revision 即撤销的时序，以及 Legacy proposal-only 状态不重复扫描；Residual/Bypass 及已有 oracle 三模式回归继续执行。

原 `cs-test::equalityDirections()` 只更新资源预期：无新赋值/overlay 时根两方向 `cs_rows=0, cs_skipped=2`，不再要求无收益扫描两次；Reason、allocator、等式方向与零 commit 检查保留。初轮回归仅该旧扫描计数预期失败，修订后完整回归通过。

**验收（PASS）**：默认非 GLPK Release **32/32**（4.73 秒）、GLPK Release **38/38**（5.03 秒）、GLPK Debug + ASan/UBSan **38/38**（51.83 秒）均通过。sanitizer 沿用 `/tmp/pbmc-v12-asan`，设置 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，未声明 LeakSanitizer 验收。日志为 `/tmp/pbmc-dirty-{default-tests,tests,asan-tests}.log`；`git diff --check` 通过，`core/{Counter.h,Counter.cc,simplify.h,simplify.cc}` 与 `pbmc-mod/core` 对应文件逐字节同步。

仅三项规范化开启的 `or_ge.opb`（`-ablation=1:2:4:7:8:9:10:11:12:13`、residual）得到 exact MC=3；三个规则分别实际检查 2 次、跳过 1 次，Normalize row wakes=2、occurrences=4。此记录仅说明本例的调度行为，不是大规模数据加速结论。

本关完成时尚未物理合并 Basic/RIR；随后按用户决定已在 17.10 统一为 BRS。overlay 仍是同一源约束在当前分支的残余版本，dirty 事件协议不因入口合并而另建一套。

下一模块按 17.6 为反向 RPR 的前置冲突协议审计/安全分支回退，随后才扩展 signed-affine 签名；若延期该可选增强，则单独做根结构/K 采集，不能把裸 CONFLICT 塞入现有主循环。

### 17.10 BRS 正式合并与消融调整（2026-12-01）

**用户决定**：技术框架允许合并、删改，消融跟随真实技术，不反过来限制设计。BasicCheck 与满足行 RIR 正式合并为 BRS，一方法、一入口、一开关；17.8 的共享中间版本不再是当前设计。

- `Simplifier::brs()` 替代 `basic()` 与 `rir()`；删除 `RowCheck` 类型与 run 中的共享结果容器，不以外层包装保留两次扫描。所有规则仍集中在 `simplify.cc/.h`，未新建规则层、namespace 或通用状态框架。
- BRS 在原生 UP 不动点、BICP 前执行。先完整审计当前组件的 attached 原行，再选择一个满足行/等式事务提交，避免第一行满足就返回、漏查组件后面的原生传播异常。冲突/漏蕴含异常仍 fail-closed，不作为 `CONFLICT` 新路径。
- 没有 overlay 的方向直接复用本次原行 gap 检查；有 overlay 的方向按 `current()` 验证并读取最新 residual，不能拿原行“满足/开放”状态替换它。等式必须同时考虑 scope 中的两个方向，`setGroup()` 一次发布；ROOT_TRUE sibling、尚未满足方向及原内容保持不变。
- 提交仅修改当前 scope 的 active-mask，不销毁或原地改写 attached `Constr`。Reason、watch、allocator、原 solver ID 不变，回跳使用原有 undo 恢复。Legacy 只记 proposal；Bypass/Residual 发布 overlay 并返回 `ROW_REMOVED`，由主循环重新传播。组件/key 已动态过滤的满足行不重复算作新增 split 或计数收益。
- 当前运行顺序：**native UP → BRS → BICP → SB-LP → dirty CS/GCD/Cardinality → SC → SC-LP → RPR → RSR → RUP → RIR-LP → 分解 → cache → 分支**。任何正式提交立即返回主循环，故这是联合不动点顺序，不是把已失活状态一次性穿过所有规则。第三阶段没有独立 RIR 调用。
- 统计统一为 `BRS calls/rows/open/satisfied/active rows/row scans/reused checks/equality rows/proposals/removed rows/commits`。rows/open/satisfied 是 attached 原行审计；active/scans/reused 是当前有效视图处理，二者不混作唯一行数。RIR-LP 是独立的跨行冗余证明，名称与算法保留，不因这次合并删除。

#### 当前唯一 ablation 编号表（替代所有历史数字命令）

`-ablation` 后填写要**关闭**的编号，以 `:` 分隔；缺省为空即不关闭任何已编译规则。`-ablation=1` 同时关闭 BRS 的审计与 scoped 满足行失活，但不关闭 RoundingSat native UP。

| ID | 技术 | ID | 技术 |
|---|---|---|---|
| 1 | BRS | 7 | RPR |
| 2 | BICP | 8 | RSR |
| 3 | CS | 9 | RUP |
| 4 | SC | 10 | SB-LP |
| 5 | GCD | 11 | SC-LP |
| 6 | Cardinality normalization | 12 | RIR-LP |

旧 Basic=1 现在代表整个 BRS；旧 RIR=7 已删除，原 8–13 前移为 7–12。旧“关 Basic、开 RIR”或相反的组合已没有独立含义，必须按实验目的重新选择 BRS，不能机械替换；旧列表含 13 现在报错，旧列表不含 13 也可能有新含义，因此均需重配。本表不是稳定对外 ABI，后续技术再次合并时允许同步调整。

仅 BRS：`-inprocess -simp-cache=residual -ablation=2:3:4:5:6:7:8:9:10:11:12`；全关：`-ablation=1:2:3:4:5:6:7:8:9:10:11:12`。配置 help、统计名称和所有执行中的测试命令已迁移，`Config.cc` 对连续编号区间做统一校验并自动去重，不保留十余个重复 switch 分支。

**专项测试**：原 Basic/RIR 单测分别改名为 `brs-audit-test` / `brs-test`，CTest 为 `revision_brs_audit[_unit]` / `revision_brs_scope[_unit]`，测试文件改为 `brs_audit_test.cc` / `brs_test.cc`。覆盖合法原生 Reason/GC、漏传播故障、完整审计先于提交、单开关完全关闭、正负文字、等式双向原子事务、无 overlay 复用、有 overlay 禁止误复用、Legacy/Bypass/Residual、BICP 正式蕴含后的重新检查、兄弟分支与 undo/cache key。dirty 与可选预算协议沿用；原“SC 耗尽后运行 RIR”测试改为“BICP 耗尽后仍运行 GCD”。空 overlay cache 测试明确关闭 BRS，不把现在允许的满足行提交误判为 cache 状态污染；结构改写的 cache 正确性仍由 scope/CS/SC/LP 三模式 oracle 检查。

**本轮验收**：普通 Release **32/32**、本地静态 GLPK Release **38/38**、GLPK Debug + ASan/UBSan **38/38** 均通过。BRS scope 集成另覆盖“全关 / 仅 BRS / 全部规则开启”三组与独立穷举比较，不要求所有高阶简化的搜索拓扑一致；固定满足行例在三种 cache 模式检查。sanitizer 使用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，不宣称 LeakSanitizer 覆盖。构建目录仍为 `build`、`build-lp`、`/tmp/pbmc-v12-asan`；本轮日志 `/tmp/pbmc-brs-{default,lp,asan}-tests.log`。生产源码与 `pbmc-mod/core` 同步，`git diff --check` 通过；测试源文件是重命名、保留并扩展原验证，不是删除覆盖。未做大数据集性能结论，未创建 git 提交。

**本关结束时的下一步（已在 17.11 接续）**：先单独完成简化发现真实节点冲突时的安全计数协议，随后扩展反向 signed-affine RPR，最后独立推进根特征/Adaptive K 与 DHP-P。BRS 关没有同时改写 `count_main` 或 cache 内核。

### 17.11 简化冲突的安全计数协议（2026-12-01）

**范围**：本关只接通 `SimpStatus::CONFLICT` 的计数控制流，不实现反向 RPR，也不新增简化规则、消融编号、proof variant 或冲突学习系统。`SimpResult` 仍只有状态；沿用现有 Decision、Component、backtrack、SimpRows undo 和 cache ownership。

- `count_main()` 在 native UP 无冲突后调用简化。`IMPLIED/ROW_CHANGED/ROW_REMOVED` 仍立即 continue；`UNCHANGED/BUDGET` 仍分解；`CONFLICT` 改为调用短方法 `closeBranch()`，其返回的 EXIT/RESOLVED/GO_TO_NEXT_COMP 复用主循环原有分支。原生 `confl`、`analyzePBMC2`、选择性学习、`ResolveWithoutLit` 与非顺序回跳路径不改动。
- `closeBranch()` 只接受 MC、inprocess 开启、非 DDNNF、已完成真实传播、未处于简化/probe 执行中、当前 Decision 无待处理 split child 的状态；异常先拒绝，不修改计数。状态检查只保护调度前提，不充当数学证明器。
- 生产规则返回 CONFLICT 的前提是：已经用精确规则证明**当前组件**在真实 trail 下无模型，且所有残余/依赖有效。临时假设的单次冲突、浮点 infeasible、预算停止、未验证候选都不是证书。尤其不能用依赖其他未求解组件的全公式无解结论给本组件缓存 0；后续反向 RPR 必须以当前组件内的有效行对作证。证明正确性仍是规则生产者的责任，不因 dispatcher 接受 enum 而自动成立。
- 没有 native conflict 对象时，不伪造 asserting literal、Reason 或跨层回跳。只调用当前 `Decision::increaseModels(0,false)`，清理它本轮产生的 cache descendants，再复用 `backtrack()`：第一分支转到第二分支；第二分支求和后按原组件栈传播乘积，必要时处理下一个组件；根层终止为 0。不得将组件最终值提前写成当前单分支的 0。
- overlay 的撤销仍由 `cancelCurDL/backjumpTo` 完成；父层版本保留，EqualityGroup 两方向原子恢复。attached 原行与仍有效的原生 Reason 不变。必要的 cache descendant 清理沿用 `removeCachePollutions()`，不重写模板池，也不删除独立的已完成 sibling component。
- `simplifyNode()` 仍负责 `simp_stats.conflicts`，`closeBranch()` 计入总 conflicts；不会人为增加 native RoundingSat 冲突/学习统计。可选预算与 dirty 恢复按原协议，不产生新的数学缓存身份。

**保守边界**：现有 BICP 双方向探测冲突时的 guarded implication/native conflict 处理暂不改变；其探测使用主 solver，不能未经组件局部证明就改成 count-only CONFLICT。RUP/LP 的隔离 base-UNSAT、UNKNOWN 和内部假设冲突也继续保持原保守语义。17.11 结束时尚无新增 CONFLICT 输出者；随后 17.12 已接入反向 RPR，并增加真实 `count_main → closeBranch` 的端到端触发与 oracle 测试。

**测试**：新增 `conflict-test` / CTest `revision_simplify_conflict_unit`，使用小实例原输入方向与真实 trail 的独立穷举检查组件局部 UNSAT 后调用同一个生产 `closeBranch()`，不在产品中添加测试开关、回调或虚函数。覆盖：

- native UP 未检测出的根 UNSAT，根层已累积局部因子时仍归零；
- 失败分支在前或在后，保留另一分支的 4 个模型；两分支均无解时求和为 0；
- 已完成独立组件的 3 个模型与当前组件的 4 相乘为 12，已完成 sibling cache entry 保留；
- 二层决策/组件分解：内层冲突恢复父 equality overlay，外层第一分支 12、第二分支 32，最终 44，与独立穷举一致；
- 等式原生传播 Reason 的对象/allocator 不变、两个 overlay 同时撤销；真实 `bjResolve(0)` 后重新访问不继承旧状态；
- 模拟一个严格无解 descendant 已完成并存 cache，再关闭其父冲突分支；检查 descendant 删除、模板引用释放及父入口最终缓存为 4 而不是中间值 0；
- Legacy/Bypass/Residual，probe 运行中、传播未完成、非 MC/禁用 inprocess/DDNNF 和未处理 split children 的拒绝门。

**验收（PASS）**：普通非 GLPK Release **33/33**（2.63 秒）、本地静态 GLPK Release **39/39**（2.91 秒）、GLPK Debug + ASan/UBSan **39/39**（27.66 秒）均通过，含新增 conflict 专项与原三模式 exact MC/回跳/预算/dirty/LP 回归。sanitizer 仍在 `/tmp/pbmc-v12-asan`，使用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`；LeakSanitizer 未启用。日志为 `/tmp/pbmc-conflict-{default,lp,asan}-tests.log`。`core/{Counter.h,Counter.cc,simplify.h}` 与 `pbmc-mod/core` 同步，`git diff --check` 通过；没有新增消融或 git 提交。这些是小回归结果，不是大规模性能或新冲突规则完整性证明。

**本关结束时的下一步（已由 17.12 接续）**：独立实现反向 signed-affine RPR；先重验候选与作用域，再接实际主循环冲突入口，不把上下界相遇误判无解或直接合成等式。

### 17.12 反向 RPR 与真实主循环冲突接入（2026-12-01）

**实现**：继续使用 `Simplifier::rpr()` 与同一个消融编号 **7**；没有新的规则文件、namespace、签名管理器或持久索引。原同向删除与跨行 helper 依赖保护保持，新增规范方向、精确区间检查及两项统计。

#### 精确签名与上下界

对当前 active/open residual `sum(a_i*l_i)>=d`，计算 `g=gcd(a_i)`，按变量 ID 排列 primitive `(literal,a_i/g)`。若最小变量对应负文字，则将全部文字互补，使签名中第一个变量为正，并标记 upper 方向。只对 detached 签名排序，绝不重排 solver 约束/ClID。

令 `F` 为这个统一方向的 primitive 正系数文字和，`A=sum(a_i/g)`：

- 未翻转：`F >= ceil(d/g)`；
- 全互补：`F <= A - ceil(d/g)`。

这与 v3.1 的有符号变量仿射签名等价：统一签名中的负文字贡献固定常数，`F=C+B`，同组上下界同时减去同一个 C 即得到该草稿的 B 区间。沿用现有 PB literal 表示即可，无需另存一套稀疏有符号矩阵。系数和、界值及差比较用 `rs::BigVal`；BigVal 上界避免原 `Int` 在总系数超过 64 位时溢出。

hash 现在混入完整 primitive literal 和系数，减少“同 support、不同系数”的假候选；hash 后仍比较完整 `terms`。本次调用结束即销毁索引，下次按最新 active/trail/overlay 重建，回溯后不继承旧候选。hash 不是证明，也不进入 cache identity。

#### 提交与证明边界

- 同方向保留更强界：lower 取大、upper 取小；相等时保留原有 RowVersion tie-break。仍只允许无 overlay 的 immutable 母版 helper 证明删除；等式同组不能互作删除 helper，一次只失活一个方向、由 setGroup 原子发布。
- 相反方向只有 `lower > upper` 才产生冲突候选。重新读取并确认两个不同 RowVersion 均在当前组件、仍 active/open、完整签名一致、方向相反、精确严格不等式仍成立后，才返回 CONFLICT；主循环调用 17.11 的 `closeBranch()`。
- 冲突不删除任一前提，因此可使用两个当前活动 overlay（不解除原删除规则的 helper 依赖限制），也可检查同一个 EqualityGroup 的两个方向。例如 `2*sum(l_i)=5` 的两方向规范化可给出 `sum(l_i)>=3` 和 `sum(l_i)<=2`，这是合法的组件局部无解证明，而不是逐方向系数改写。
- `lower==upper` 不合并等式；`lower<upper` 也不判 SAT。布尔 subset-sum 可能在非空区间内没有可达值，RPR 仍只能报告 UNCHANGED，不能把相容实数区间当布尔可满足证明。
- 冲突路径只返回状态，不改变 trail、attached 行、Reason、allocator、active-mask、group transaction 或 cache key。Legacy 的结构删除仍 proposal-only，但精确冲突没有结构变更，因此三种 cache 模式均可以安全关闭当前分支；不能再要求含真实冲突的新 Legacy 用例搜索统计与全关完全相同。
- 统计增加 `RPR opposite pairs` / `RPR conflicts`；proposals、revalidations 现在同时包括删除和冲突候选，commits/removed rows 仍只计删行。未增加预算开关；重建与桶内比较仍可能出现较高开销，本关不宣称所有大数据成本线性化。

#### 验证范围

扩展 `rpr-test`：保留原同向链、负文字/正比例、helper overlay 阻断、live Reason、rollback、EqualityGroup 和 ablation。原“同 support 不同系数”的用例现在应分到不同 hash，不再故意制造同桶；仍验证不错误判等。新增：两种行顺序、混合极性、相容区间、两界相遇、单等式奇数/GCD 冲突、双方等价 overlay（含非整除 RHS）、inactive 过滤、非根原生等式 Reason、父/兄弟状态恢复、总系数超过 Int64 的例子，以及 `4x1+4~x2+4x3+7x4+7~x5=9` 的 subset-sum 空洞反例。后者实际无模型，但界相遇不能由本规则直接判冲突。

新增 `run_rpr_opposite.py` / CTest `revision_rpr_opposite`，复用现有独立 OPB 穷举 oracle。固定用例覆盖三种 cache、仅 RPR/全部规则、根冲突直接终止（无决策、无 overlay 改写）、非根冲突仍保留 32 个模型、独立组件乘积 96、显式 score-file 控制的嵌套决策与组件恢复（352）；32 个固定 seed 的可满足一般系数/负系数/正负文字/比例/行重排区间另比较全关、仅 RPR、全开计数。真实主流程的 `RPR conflicts == simplification conflict > 0` 是必要断言，不以手工调用 closeBranch 替代集成触发。

#### 当轮发现的原生搜索缺陷（历史，已由 17.13 修复）

以下为 17.12 当轮的发现与临时测试边界，保留用于追溯；当前状态、默认回跳回归与解除避让见 17.13。

1. `tests/inprocessing/cases/rpr_opposite_root.opb` 是 5 变量的 UNSAT 例子。Release 下 `build-lp/pbmc -no-td -mode=0 -vs=0 -no-inprocess <该文件>` 在 5 秒诊断期限内未结束；同例仅 RPR + residual 立即返回 exact MC=0，RPR conflicts=1。源码 `analyzePBMC2` 失败后 `count_main` 调用 `bjResolve(0)`，却不附着任何排除该搜索的约束，存在重复根重启路径。
2. `tests/inprocessing/cases/rpr_opposite_guarded.opb` 实际有 32 个模型。Debug + sanitizer、`-no-td -mode=0 -vs=0 -no-inprocess` 默认回跳配置触发 `roundingsat/Solver.cpp:477` 的 `!constraint->hasNegativeSlack(getLevel())` 附着断言；同例增加 `-no-bj` 得 32，仅 RPR 保持默认回跳配置也得 32 且实际触发新冲突入口。该失败在关闭 RPR 时仍复现，不是 sanitizer 检测出新 RPR 越界。

本轮没有关闭断言或改写这些原生分析/选择性学习/附着路径。测试不接受超时作为 PASS，也没有让错误基线充当计数 oracle：可满足实例的全关对照显式采用 **`-no-bj`**，仅 RPR/全开仍使用默认回跳；固定 UNSAT 直接以独立穷举为 oracle，验证仅 RPR/全开，而不运行已知会重复重启的全关搜索。随机区间明确仅选可满足样本。此处是公开的覆盖边界，不得据本关的 PASS 声称默认原生 UNSAT/回跳已修复。

**限定范围验收（PASS）**：普通非 GLPK Release **34/34**（3.89 秒）、本地静态 GLPK Release **40/40**（4.37 秒）、GLPK Debug + ASan/UBSan **40/40**（43.78 秒）。上述含本节明确的原生对照配置与样本边界；两个原生缺陷仍 OPEN。sanitizer 沿用 `/tmp/pbmc-v12-asan` 及 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，不包含 LeakSanitizer。日志 `/tmp/pbmc-opposite-{default,lp,asan}-tests.log`；`core/{Counter.cc,simplify.h,simplify.cc}` 与 `pbmc-mod/core` 逐字节一致，`git diff --check` 通过。没有新增消融、修改 cache/原生回跳协议或创建 git 提交，也未宣称大数据性能提升。

**建议下一关**：先独立审计和修复这两个原生冲突处理问题，再做根特征/Adaptive K。核实 `analyzePBMC2` 失败的确切语义、Sim_Level/Pos 与真实恢复层的关系、`limlevel`/已有分支计数保护，以及附着前冲突/断言状态；以以上固定 repro 和独立 oracle 验收，不简单把所有失败都当根 UNSAT 或无证明地给任意组件写 0。本轮仍未实现 K/DHP-P，也未清理旧加权/投影代码。

### 17.13 原生冲突重启与学习约束附着修复（2026-12-01）

**范围**：修复 17.12 的两个默认搜索故障，不新增简化规则、消融编号、CDCL 框架或 cache 协议；RoundingSat 库与断言保持不变。改动集中在 `Counter.cc/.h` 的现有原生冲突控制流，继续使用原 `Decision/backtrack/bjResolve/limlevel`。

#### 根因与修复

1. **分析失败后的无进展重启**：`analyzePBMC2()` 返回 false 表示没有生成可供当前选择性学习路径附着的约束，不能将这个 bool 当作重新搜索同一状态的进展。原代码直接 `bjResolve(0)` 却不记录阻塞约束，UNSAT 例会反复访问。现在依据已经实际发生的 native conflict，仅将当前分支贡献置为 0 并调用原 `backtrack()`；不把整个根公式或其他组件无证明地判 0。EXIT/RESOLVED/GO_TO_NEXT_COMP 仍由主循环原有尾部处理，保留另一分支和组件乘积。
2. **断言层与计数保护层冲突**：学习约束计算出的 `bk_level` 可能小于 `limlevel`。原代码实际跳到 `max(bk_level,limlevel)`，该较高层仍可能使学习约束冲突，无法调用 RoundingSat `attachConstraint()`。`ResolveWithoutLit()` 现在要求 `bk_level>=limlevel` 才考虑原选择性回跳；不满足则复用原有顺序回溯分支，保留已完成的兄弟分支计数。这是保守拒绝一次不安全的学习/回跳机会，不是全局关闭回跳，也不跳过计数保护层。
3. **实际状态规范化**：移除 `count_main()` 中针对模拟 `Sim_Level/sim_Pos` 的学习行 weakening/postProcess；在合法真实回跳完成后，沿用 RoundingSat `processLearnedStack()` 的次序，用实际 `Level/Pos` 做 weakening/postProcess 再附着。附着前若真实状态仍有负 slack，Release 也显式抛出错误，不让关闭断言后的构建静默接受非法约束；tautology 按原生模式跳过附着。
4. **统计**：新增 `analysis fallbacks` / `nanalysis_fallbacks`，专门统计分析失败后的顺序回退。它不再计入实际 backjumps；原有 with-lit/without-lit/SAT fallback 回跳计数与普通 chronological backs 保留。没有改动简化预算或 cache 数学 key。

**计数/恢复合同**：成功且不违反 limlevel 的选择性学习继续工作；原 `backjump_without_lit.opb` 的真实 without-lit 回跳覆盖仍须通过。失败或被保护层阻止的机会仅退回已有的 native 顺序求和路径，不伪造 asserting literal/Reason，不附着冲突中的行。overlay、EqualityGroup、Reason 生命周期、cache pollution 与模板引用仍由原恢复代码维护。本关并不保证消除分析失败，失败时可能需要更多顺序搜索；只修复无进展循环和非法附着，不宣称性能提升。

#### 验证与撤销避让

- 扩展 `conflict-test`：先完成守卫的可满足分支并获得 32，再在另一个分支实际触发原生冲突分析；核实学到全局单位 `~x1`、断言层为 0、计数保护层为 1、当前层为 3。验证 `ResolveWithoutLit()` 不跳到仍冲突的层 1、不附着该约束，而是保留搜索栈并转到当前层另一分支。不是用人为约束代替真实分析结果。
- 新增 `run_native_conflict.py` / CTest `revision_native_conflict`。固定包含两个原 repro、原真实回跳例、独立组件、等式、乘积 96、嵌套 352、有已完成组件/自由因子的 3–7 变量 UNSAT 族及 subset-sum 空洞。逐例比较独立穷举，默认不使用 RPR 来代替原生路径；根 repro 要求实际命中 `analysis fallbacks` 且真实 backjumps=0。
- 每例比较原生默认回跳、原生 no-bj、原生阈值 0.99、三种 cache 的简化全关，以及 residual 全开默认/no-bj。64 个固定 seed 的一般系数/负文字/`>=/<=/=` 随机例不筛除 UNSAT 或平凡例，并分别记录 SAT/UNSAT 数量。调用有独立超时，超时/异常/计数不符均失败。
- `run_rpr_opposite.py` 已撤销 17.12 的全部临时避让：固定 UNSAT 也运行全关基线；全关基线恢复默认回跳，不再自动追加 `-no-bj`；随机区间不再筛掉 UNSAT。仅 RPR、全关、全开以及三种 cache 均与独立 oracle 比较。未新增启动开关或修改默认回跳配置。

**验收（PASS）**：普通非 GLPK Release **35/35**（5.45 秒）、本地静态 GLPK Release **41/41**（6.05 秒）、GLPK Debug + ASan/UBSan **41/41**（68.40 秒）。native 随机集为 **SAT=20 / UNSAT=44**；原两个 repro 在默认原生配置下分别得到 **0 / 32**，不再超时或触发附着断言。真实断言层/保护层的专项单测在三种构建中另行重编译复验；原 without-lit 真回跳覆盖仍通过。sanitizer 使用 `/tmp/pbmc-v12-asan` 与 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，不含 LeakSanitizer。日志 `/tmp/pbmc-native-{default,lp,asan}-tests.log`，详细 native 统计见 `/tmp/pbmc-native-focused-tests.log`。`core/{Counter.cc,Counter.h}` 与 `pbmc-mod/core` 同步，`git diff --check` 通过；没有修改 RoundingSat 库/默认回跳选项、引入新消融或创建 git 提交。上述关闭的是两个已复现缺陷，不代表对任意输入的形式化正确性或大数据性能证明。

**本关结束时的下一步（已由 17.14 接续）**：根输入特征采集；本关修复没有混入 K、DHP-P 或旧计数模式删除。

### 17.14 根输入特征采集（2026-12-01）

**范围**：只完成 17.5 第一步，不计算 Jaccard/K、不改变任何简化路径或预算，不调整精确 MC 的自由变量归属。新增短结构 `RootStats` 归于现有 `Instance.h/.cc`，`PBInstance::root` 持有快照；不是独立简化技术，不增加消融或新的简化源码文件。

#### 采集位置与定义

`PBInstance::load()` 在一条原始行完成语法解析后、删显式零项/转换 <=/编号/根推理/等式展开之前调用 `root.add()`。所以已经成为常量、被前端删去的行也计入原始 m；原等式只计一条。等式两个附着方向、learned row、递归 overlay 都不进入此快照。

- declared vars/rows：头部声明的 n/m，单独保存，不用头部 m 代替实际行数；不因此改变模型计数。
- parsed vars：在原语法项中出现过的不同变量 ID，包含仅显式零项或随后净抵消的变量。
- active vars：至少在一条原行的仿射展开中具有非零净系数的变量数；这是输入支持统计，不是搜索中的未赋值变量数。
- input terms：原始项数，含重复变量与显式零系数项。nonzeros/nnz：各原行精确净支持大小之和；同一变量一行只计一次。
- 对 `a*~x=a-a*x` 按有符号变量系数合并，GMP 精确相加，净零项不计支持；只做临时统计，不重写解析行。系数中间和超 Int64 但最终抵消的情况也不会使统计溢出，这不等价于放宽求解器原有整数范围合同。
- empty supports：净支持为空的源行数，不代表恒真；仍可能是无解常量行。
- max support：最大原行净支持大小。变量度按“该变量出现在几条原行的非零净支持中”计，max degree 为最大值。
- mean degree=`nnz/parsed_vars`，density=`nnz/(parsed_vars*parsed_rows)`；空分母取 0。这里分母明确使用实际语法变量，不是声明变量或 active vars；不能拿这两个统计直接替代 K 的最终 n0 口径。

#### 成本与生命周期

采集只增加一个固定大小的元数据对象；跨行 degree map 只在解析期存在，每行一个临时净系数 map，没有复制 m×n 矩阵或完整支持表。采集工作量随原始项数增长，临时额外空间按不同输入变量与最大行不同变量数增长（另有 GMP/哈希容器分配开销）。

原 `PBInstance::clauses` 保留未根推理的源行，后续构造有预算的 Jaccard 数据可读取该已有数据与 source ID；零项被移除的空行可能不在 clauses 中，未来重建须按 `root.rows` 和 source ID 保留其空支持位置，不能把保留下来的 clauses.size() 当原始 m。原 metadata 数值不随 renumber、根 UP、CS/SC、删除或回跳重算。

MC 输出增加独立 `[Root input]` 块，预处理已经解出的实例也能输出，不要求 ComponentManager 先初始化。`feature seconds` 是逐行采集主体的 wall-clock 累计，不是总解析时间或严格附加开销测量；`feature bytes` 是 `sizeof(RootStats)`，不含临时容器/GMP/allocator/RSS；`feature entries` 是临时 degree map 与该行净系数 map 的同时条目数峰值，不是字节数。当前典型构建固定对象为 96 字节。未把这些指标冒充全实例内存或性能收益。

#### 测试

- `root-input-test` / `revision_root_input_unit`：声明 m 与实际 m 不一致、重复/正负文字抵消、显式零项、等式单计、常量真假行、空分母、Int64 以上的中间系数和抵消、根预处理后快照不变，以及原解析行未被统计过程修改。
- 45000 行、5 变量、225000 项的合成输入验证大 m 下统计精确，临时 map 同时条目峰值仍为 10；不是构造全部行对。一次本机 Release 专项测得采集主体约 0.0135 秒、整个单测约 0.08 秒；这是合成输入单次记录，不是 PB 数据集标定。
- 新增 `run_root_input.py` / `revision_root_input`，用独立 Python OPB 解析与任意精度整数合并生成特征 oracle，逐字段核对输出，并同时比较独立穷举 MC。覆盖 >=/<=/=、原等式与两方向、实际原生/RPR 冲突、头部冗余变量和声明行数误差、零约束/零变量、前端已解、三种 cache 与关闭简化。快照与结果必须在不同运行模式间一致。

**验收（PASS）**：普通非 GLPK Release **37/37**（4.81 秒）、本地静态 GLPK Release **43/43**（5.62 秒）、GLPK Debug + ASan/UBSan **43/43**（57.62 秒）。含 root 原输入单测/独立字段与计数 oracle，以及此前原生冲突、三种 cache、预算/dirty、SC/RPR 与 LP 回归。sanitizer 使用 `/tmp/pbmc-v12-asan`，`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，未启用 LeakSanitizer。日志 `/tmp/pbmc-root-{default,lp,asan}-tests.log`，合成输入指标见 `/tmp/pbmc-root-focused.log`。`core/{Instance.h,Instance.cc,Counter.cc}` 与 `pbmc-mod/core` 同步，`git diff --check` 通过；未创建 git 提交。没有计算 Jaccard/K、调整技术额度或宣称数据集性能收益。

#### 本轮对候选额度的再确认

用户询问后重新对比了 EDPLLSim `linear_constraint.cc::boundStrengtheningLP/redundancyDetectionLP`：前者遍历全部变量，后者遍历全部目标行；未设置 PBMC 现有的 16/8 个目标、64 个局部变量等显式截断。PBMC 的这些值是工程策略，不是迁移自 EDPLLSim 的数学规则或精确计数安全要求，尚未证明其对目标 PB 数据集的总耗时有利。

- BICP 当前按组件顺序处理未赋值候选，一次访问最多累计 32 次候选处理，不是已经筛出最有价值的 32 个不同变量；产生正式蕴含会提前返回，额度不足可少于 32。没有跨调用遍历游标，重入时可能再次处理并计费同一变量，因此不能保证同一节点最终覆盖所有变量；不得把预算执行称为整组件完整探测。
- SC 的 Top-8 是每个目标行最多保留 8 个 helper 候选，每次证明仍是目标+单 helper；128 是一次访问中实际目标/helper 配对的累计次数，不是目标行数。Jaccard 只是筛选，不保证最相关候选一定能缩系数，也可能漏掉第 9 条有用行。
- LP 的“目标数”限制不等于模型只含这些约束：当前模型/精确证明仍按各规则合同收集其余适用行。遍历目标的截断可以漏推导/漏冗余；64 变量门槛会使大组件直接退出，尤其需在正式 K 调度前与“大组件尝试 LP”的设计对齐。
- work 是算法定义的操作记账，不是统一时间：BICP 取 RoundingSat deterministic 统计差；SC/RSR 用候选/系数扫描等；RUP 主要计输入/复验，尚未覆盖整个传播成本。数值相同的 200000 不能跨技术当作同样的 CPU 成本。
- 后续应保留不截断目标遍历的参考配置，与预算配置比较规则收益、总时间和缓存/分解效果；二者都必须保留精确检查、数值安全、Reason/undo 和 UNKNOWN 处理。暂不据此新增一批开关，也不在本轮根特征验收中改限额或实现 K。

**本关结束时的下一步**：先统一不截断参考路径与预算版的实验口径，再接 17.5 的有预算根 Jaccard/K；现有固定额度仍待标定，不能因功能验收通过就当作最终性能方案。用户随后特别关注精确复核的额外成本，因此先由 17.15 补齐测量，不先删除复核或调整额度。

### 17.15 LP 求解与精确复核的分项 CPU 计时（2026-12-02）

**范围**：只补测量，不修改 SB-LP/SC-LP/RIR-LP 的数学规则、数值安全、候选选择、预算或提交条件。共享短计时器 `SimpClock` 替换三处重复的局部计时器，同时在现有 `optimize()`、`exactCheck()` 中累加分项；没有增加命名空间、独立计时框架、简化技术或消融编号。字段沿用 `SimpStats`，生产源码同步到 `pbmc-mod/core`。

对每种 LP，保留原有 `time` 总时间，并输出以下 CPU 秒数：

| 输出后缀（前缀为 SB-LP / SC-LP / RIR-LP） | 统计范围 |
| --- | --- |
| `GLPK time` | `optimize()` 内 simplex、intopt 和状态处理；不含外部矩阵构建 |
| `exact time` | 整次 `exactCheck()`，含隔离求解器构建、输入加载、内部求解、销毁及全局状态恢复 |
| `exact solve time` | `exactCheck()` 内各次 `proof.solve()` 的累计调用时间，是 `exact time` 的子集 |
| `exact overhead time` | `exact time - exact solve time`，包括输入加载时的根传播等，不等于纯构造时间 |
| `other time` | 总时间减去 GLPK 和 exact；包括残余收集、GLPK 建模、外部证明查询准备、复验/提交及清理等 |

因此总时间约为 `GLPK + exact + other`，而 `exact ≈ solve + overhead`；不能把这五项全部相加。差值输出对极小的舍入误差截为 0。原总时间仍保留 6 位小数以兼容既有输出，新增项为 9 位；CPU 时钟分辨率可能使极短项为 0，9 位打印不代表纳秒测量精度。这不是墙钟时间、硬截止期限或“零开销”监控；已有配额门之前的少量检查仍不纳入原技术总计时。异常退出也由析构计时，不因 proof 超时漏计已执行工作。

**测试**：新增 `run_lp_time.py` / CTest `revision_lp_time`，三种 LP 各自单开，在 legacy/bypass/residual 模式验证独立穷举 MC、实际 MIP/精确复核/成功证明路径及嵌套时间关系；另覆盖全部消融关闭和未编译 GLPK 时分项为 0。扩展三个 LP C++ 数值拒绝测试，确认超出 double 安全整数范围时不启动 GLPK 或 exact checker，分项保持 0；总时间允许包含前置的数值检查工作。测试不强求微小耗时大于 0，不把有限小例当作性能标定。

**验收（PASS）**：普通非 GLPK Release **38/38**（8.33 秒）、本地静态 GLPK Release **44/44**（11.15 秒）、GLPK Debug + ASan/UBSan **44/44**（109.50 秒）。包含新增分项计时检查及既有 Reason/等式/overlay/三种 cache/冲突回跳/独立 MC oracle 回归。这些是并行构建与测试环境下的小回归耗时，不能据此比较算法快慢或宣称性能提升。sanitizer 沿用 `/tmp/pbmc-v12-asan`，环境为 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，不包含 LeakSanitizer。日志 `/tmp/pbmc-lp-time-{default,lp,asan}-tests.log`；`core/{simplify.h,simplify.cc,Counter.cc}` 与 `pbmc-mod/core` 逐字节一致，`git diff --check` 通过。算法规则、精确检查与原预算均保持不变，没有创建 git 提交。

**下一步**：用这些计时在代表性 PB 实例上区分 GLPK 求解、精确求解、重复建模/加载的成本，再确定是否值得复用 checker 或改进证明方式；同时落实不截断目标遍历参考配置与预算配置的公平对比。没有证据前，不用单纯增加 EPS 替代精确安全，也不声称 32/8/64 等额度最优。完成实验口径后再接 17.5 的根 Jaccard/K，不直接跳到 DHP-P。

### 17.16 LP 完整目标遍历参考模式与配对测量（2026-12-02）

**范围**：先只比较三种 LP，不调整 BICP、SC、RSR、RUP 的额度或 Adaptive K。新增一个默认关闭的实验参数 `-lp-full`，共享用于 SB-LP/SC-LP/RIR-LP；不是新的简化技术，各技术仍由唯一的 `-ablation` 机制控制。省略该参数或使用 `-no-lp-full` 继续走原预算配置；启用要求 GLPK 构建、`-inprocess`、普通精确 MC、关闭 d-DNNF，不符合时显式报错，不能静默忽略。

#### 参考模式合同

- 不再以 16/8 个目标、32/8 次 MIP、SC-LP 32 个目标项、50000 输入、200000 累计 work 或 64 局部变量截断这三种 LP。沿用 `SimpBudget::left(..., full)` 返回参考额度，不复制另一套规则。其余规则调用仍使用原默认预算。
- 每次 GLPK simplex/intopt 的 50 ms、隔离 checker 的 0.05 秒、原有实例限制和 UNKNOWN 处理均保留；收集/建模/销毁不受这些调用内时限严格包住。参考运行可能很昂贵，批量实验另设进程墙钟超时。
- 数值范围与近整数检查、精确反向查询、排除目标避免自证、有效前提复验、Reason、等式双向事务、overlay/undo/cache 协议不放宽。新增 GLPK 4.65 模型维度预检（行/列各不超过 100000000、nnz 不超过 500000000），不符合时安全跳过 LP，不触发其 `xerror()` 或窄整数转换。这是外部库接口边界，不是可调的目标预算。
- 成功推导或结构提交仍立即返回主循环，重新传播/收集，不批量提交。单次超时/未证明、Legacy proposal-only、缺少合法 helper 等仍可能使参考路径未完成所有机会；不得把 full 宣称为无时限 Full Backbone、完整 SC 证明空间或理论不动点。没有数学提交的 UNKNOWN 不能变成分支计数 0。
- 输出 `LP scan = budget/full`；根预处理已完成计数时可能没有递归统计块，这不代表执行过 LP。现有分项计时及所有计数器保留。

#### 修复发现的 SC-LP 提前停止

原 `sclp()` 把 `rows.size()>max_targets` 记入同一个 `budget`，然后在每行末尾 `if(budget) break`；目标超过 8 条时，即使尚有工作额度也只能扫描第一条。现在用 `truncated` 仅记录尾部有未遍历目标，实际工作/证明停止另由 `budget` 处理，结束时合并报告 BUDGET。参考模式下某个 exact 查询 UNKNOWN 不再直接阻止随后目标的扫描，但仍记录受限结果。未改变数学候选或默认额度；这是纠正额度使用，不是宣布取消预算。

#### 配对脚本与验收口径

新增 `scripts/compare_lp.py`，显式传入实例，不自动挑选/筛除困难样本。每个实例、每次重复均运行“全关基线 + 各指定 LP 的预算/参考配置”；固定 MC、VS=0、关闭 TD、相同 cache，串行运行，奇偶重复反转配置顺序。可用 `--rules all` 比较完整框架下的 LP 配置；其中非 LP 预算仍相同。默认每次进程墙钟期限 5 秒、重复 3 次。

JSON 记录二进制/输入 SHA256、完整命令、每次墙钟耗时、原始输出、原生/简化/cache/LP 分项统计、`ok/timeout/error`、完成计数（精确十进制字符串）及每组完成数/超时数/错误数。只对完成运行统计中位数，字段特意命名为 `median_completed_wall_seconds`；存在超时时不能用该中位数给全部样本排名。仅有超时的组没有计数，也不能填 0、报告通过或推断算法快慢。完成结果相互不符或进程错误时脚本返回失败，同时保留报告。大实例的相互一致只标记 `agreement-only`，不是独立正确性证明。输出报告必须使用新路径，避免覆盖输入、求解器或已有报告。

示例（报告路径须尚不存在）：

```sh
python3 scripts/compare_lp.py --solver build-lp/pbmc --repeat 3 --timeout 5 \
  --output /tmp/pbmc-lp-comparison-new.json \
  benchmarks/opb/knapsack/k-dim-knapsack-bench-131-65-11.opb
```

测试扩展了三种 LP 的原有 C++ 单测：SB-LP 单次 17 目标/34 MIP 并验证同节点再次调用不被旧累计额度截断，另用 66 变量公式实际完成精确 checker 并提交原生蕴含；SC-LP/RIR-LP 的 66 变量、65 条非冗余星形行分别扫描 65 目标/130 MIP 和 65 目标/65 MIP；默认 SC-LP 的 9 行例明确要求扫描前 8 行、16 项、16 MIP。三种 LP 在参考模式仍拒绝不精确 double 输入及未证明的 overlay 候选。新增 `run_lp_full.py` / CTest `revision_lp_full`，覆盖仅启用各 LP、三种 cache、全开随机/等式的独立穷举、全关消融、非法模式与未编译 GLPK 的拒绝。报告语义另检查计数不一致、全超时，以及模拟“超时/非零退出但已打印计数”和“零退出未打印计数”，均不得作为完成结果。

#### 修复后的数据试跑

正式本轮报告为 `/tmp/pbmc-lp-compare-20261202-b.json`，摘要 `/tmp/pbmc-lp-compare-20261202-b.log`。在三个数据目录各选声明 n 最接近 15/65 的一个实例，同距离按声明 m 较小者优先，共 6 例；这是透明的分层小试跑，并非随机抽样或整个 PB 数据集的代表性证明。每组重复 2 次、每次进程墙钟期限 2 秒、residual cache、各 LP 单开，计时期间没有并行构建/回归进程。全关基线也同样计时。首次 `/tmp/pbmc-lp-compare-20261202-a.*` 使用修复前的 SC-LP 调度，只保留作问题追溯，不作最终比较。

- 总计 **84 次运行：56 次完成、28 次超时、0 次错误**。4 个实例所有配置完成且计数一致；另 2 例（auction-950 的 65 变量例、random-er-graph-15 的 65 变量例）连全关基线也都在 2 秒内未完成，不能据此比较快慢或声明验证通过。
- 三个 15 变量实例另用独立 `mc_oracle.py` 穷举，得到 auction-596=**21369**、knapsack-967=**7**、small-world-113=**16870**；各自 14 次完成结果均一致。65 变量 knapsack-131 的完成结果均为 **976**，这里仍只有配置相互一致的证据，不冒充独立穷举验收。

以下为全部重复均完成的配置的**进程墙钟中位数（秒）**，包含启动/根预处理/整次计数，不是单个 LP 调用的时间：

| 实例 | 单开技术 | 预算 | 完整目标遍历 |
| --- | --- | ---: | ---: |
| knapsack-131（65 变量，11 行） | SB-LP | 0.130 | 0.192 |
| knapsack-131 | SC-LP | 0.087 | 0.665 |
| knapsack-131 | RIR-LP | 0.039 | 0.036 |
| small-world-113（15 变量，121 行） | SC-LP | 0.188 | 0.983 |

在 knapsack-131 的第 0 次 SC-LP 完整扫描中，GLPK CPU 时间 **0.461857 秒**、整个 exact checker **0.012599 秒**（其中 solve **0.004695 秒**）；MIP=33453、提交=126，预算版 MIP=7977、提交=0。额外简化在这次实例上没有抵消扫描成本。small-world-113 的对应完整运行 GLPK **0.787405 秒**、exact **0.019676 秒**；全程提交 241 次，而预算版是 242 次，说明搜索轨迹变化后“完整扫描必然让整次运行的提交数更多”也不成立。SB-LP 的 knapsack-131 两配置均没有 exact 查询，扩大遍历后仍更慢。这里的 CPU 分项来自一次运行，与上表的墙钟中位数不能直接相加。

**结论边界**：这些样本尚不支持把精确复核视为主要瓶颈或立即做 checker 重用；可见的主要额外成本在 GLPK/MIP 扫描，且毫秒级差异及两次重复不足以证明 RIR-LP 的微小差异。默认额度继续保留，不把它们宣布为最优；也不能把 2 秒试跑的超时当最终不可解结论。当前不调整 EPS、不删除 exact checker、不按此小样本自动选技术。

#### 本轮验收（PASS）

普通非 GLPK Release **39/39**（8.33 秒）、本地静态 GLPK Release **45/45**（11.54 秒）、GLPK Debug + ASan/UBSan **45/45**（112.20 秒）。末增补的 66 变量 SB-LP 精确推导用例和报告错误语义又在 Release/sanitizer 专项复验通过；原有 Reason/等式/回溯/三 cache 与独立计数覆盖保留。sanitizer 使用 `/tmp/pbmc-v12-asan`，`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，未启用 LeakSanitizer。完整日志 `/tmp/pbmc-lp-full-{default,lp,asan}-tests.log`，66 变量补测日志 `/tmp/pbmc-lp-full-wide-asan-tests.log`。上述回归耗时不是性能基准；性能试跑与回归分开运行。`core/{Config.h,Config.cc,Counter.cc,simplify.h,simplify.cc}` 与 `pbmc-mod/core` 同步，`git diff --check` 通过；没有创建 git 提交。

**下一步**：当前证据不支持优先重写 checker，继续 17.5 的根 Jaccard/K，先做有明确输入口径与预算/完成标记的统计，不直接启用三阶段自动选路。保留后续 checker 重用/可靠便宜证书的独立优化方向，不能只因担心额外复核就移除安全条件。PB 数据上的额度与调度还需要更大样本和足够时限标定；非 LP 的参考扫描尚未实现，本关不是最终默认配置选择。

### 17.17 根 Jaccard/K 的精确、有预算诊断（2026-12-02）

**范围**：只计算统计，不按 K 选择 Non-LP/LP，不增加策略/技术开关或修改现有额度。`-inprocess` 的普通 MC、非 d-DNNF 输入在 `PBcounter::load()` 解析结束后、根预处理之前计算一次；关闭框架时不计算、不打印。`RootK` 是 `simplify.h` 中的短数据结构，`compute()/print()` 实现在 `simplify.cc`，结果由 `PBcounter::root_k` 持有。沿用现有 `SimpClock`，没有新建 Policy 类、namespace 或算法文件。

#### 冻结口径与精确算术

- `n0=root.vars`：实际在原输入语法中出现过的不同变量 ID 数，包含零项或抵消项中的变量；不是头部声明数，也不是净支持中的 active vars。声明变量、实际变量、活动变量继续分别输出。当前只冻结这个参照口径，并未据此验证最终阶段选路效果；不改变完整 MC 的自由变量记账。
- `m0=root.rows`：实际解析的原行数，包括空行、恒真/冲突常量行，原等式只计一行；不用声明 m 或附着后的方向数。
- 对 `PBInstance::clauses` 做一次受预算约束的临时仿射净系数合并，使用 GMP 整数处理 `a*~x=a-a*x` 与重复项，不重写原行。<= 的统一取负不改变支持；显式零项已被前端移除也不改变净支持。
- 前端未存入 clauses 的空行无需实际占位，因为它们的全部 Jaccard 贡献均为 0；但仍通过 `root.rows` 进入总行对分母。已存储但净抵消为空的行也跳过临时索引。零并集约定 J=0，不把它算作两行完全相似。
- `P=m0*(m0-1)/2`、每对交并比、总和与 `Jreg=sum/(P+1)` 全部使用 GMP 整数/有理数。每个比值显式 canonicalize，不拿 double 代替计算或半整数舍入；K 按精确 `floor(n0*(1-Jreg)+1/2)` 再 clip。n0=0 得 0，m0<=1 得 n0。
- RootK 不读 learned、trail 或 overlay，也不进入缓存 key。任何 K 值都不是 SAT/UNSAT 证明；模型数与数学改写规则不受它影响。

#### 稀疏计算与生命周期

临时只保存非空净支持，以及 `variable → 非空行索引` 的 occurrence。按目标行，枚举每个变量所关联的较早行，用本行的临时交集计数 map 合并重复命中的同一个行对，再按交并比累加；每对只加一次。没有交集的行对贡献为 0，不逐对扫描，但仍计入 P。不是 m×n 稠密 bitset、全局 m² pair 表或抽样均值。

此处不能直接复用 ComponentManager/SC 的 frozen occurrence：根原输入快照早于编号、根推理和等式展开，支持口径与搜索期索引不同。临时表只在这次 compute 中存在并释放，不持久复制 SC/DHP-P 的搜索图。root.max_degree<2、零 nnz 或原行数不足两条时可直接精确得 Jreg=0，不因 P 大就强制退回。

#### 预算与输出合同

默认工程预算为 **200000 work、200000 临时逻辑条目、累加有理数的分子/分母各 32768 bit**。当前不新增 CLI 调参；C++ 单测可传小额预算验证边界。这些值仍待 PB 实验，不是数学规则或最优参数。

- work 计输入项处理、净系数 map 遍历、支持/关联处理、较早行的 incidence 访问和每个非零行对的有理数累加；不等于秒数，也不是按 bigint 位运算次数细计。
- 解析快照已经给出原项数和最大变量度；原项数超过 work 或 `choose(max_degree,2)>work` 时，扫描前直接报告预算不足，避免高频变量先产生平方候选再退出。预检自身及已有根解析成本不计入 work，因此这种退出可以 work=0。
- 临时条目统计净系数项、支持项/行、occurrence 的变量项/行关联和本行交集 map 项的同时存活数峰值；在插入前检查，净系数使用后清空再复用额度。不是字节上限，不含 bucket、vector capacity、allocator、GMP 临时空间或整个实例 RSS。
- 有理数位数在每次累加后检查，最后一次操作可能越过阈值后才退出；它不把 GMP 调用变成可硬中断操作。计算成本也包含构建、精确加法和析构，因此这些不是严格墙钟/内存字节上限。
- 状态为 `off/complete/budget`；重复调用同一个已经计算过的 RootK 会显式拒绝。BUDGET 不发布部分和或近似 K，打印 `Root K Jreg = unavailable`、`Root K value = unavailable`；内部零字段也不得被未来策略当成有效 K。无论状态如何，当前选路始终保持原行为，输出 `Root K policy = unchanged`。
- 输出 n0/m0、精确 P、已完成非零行对数、work、条目峰值和 CPU 秒；预算中的行对数只是已处理数量，不是估计均值。Root K CPU 秒复用 `Glucose::cpuTime()`，与 Root input 的 feature wall 秒不是同一口径，时钟分辨率可能使短调用为 0。根预处理已经直接计数结束时也保留这份诊断。

#### 验证与停止点

新增 `root-k-test` / `revision_root_k_unit`：手算 4 变量三行 Jreg=1/4、K=3；相同支持和恰好半整数的 half-up；不交支持、n0=0、声明数/实际数不同、零项/净抵消、空原行和等式单计；中间系数和超 Int64 仍精确；非既约交并比；work/条目/有理数三类中途退出不发布部分 K；高频变量提前拒绝；70000 空行的 P 超 Int32；另以构造元数据验证 m=UINT64_MAX 时的任意精度 P 计算。最后一项是公式算术测试，不冒充实际加载了这么多行。

新增 `run_root_k.py` / `revision_root_k`，用独立 OPB 解析 + Python Fraction 的全行对公式同时核对 n0/m0/P/Jreg/K；固定与随机 >=/<=/=、重复/互补文字、零项及大小声明差异，比较三种 cache、全关/全开与关闭框架的独立穷举 MC。预算例用 700 条重复行验证输出 unavailable 且计数仍为 3，不用大规模穷举代替预算退出。既有 Reason、overlay、回跳、LP 和缓存回归保持。

`root-k-test <一个或多个 OPB 路径>` 可只加载原输入并输出真实统计/RootK，不运行搜索；此入口仅属于测试程序，不是新增计数模式，其结果不能宣称 MC 已验证。用于检查大 m 时的状态、成本与预算退回。

#### 真实数据的统计检查

在完整回归及补测结束后，单独执行 `build-lp/root-k-test` 检查上轮 6 例，并额外加入本地 graph 中原行数最大的 `ba-random-graph-30.mtx.opb`；没有并行构建/回归。日志 `/tmp/pbmc-root-k-inputs.log`。此处不运行模型计数、不声称数据集整体代表性。

| 实例缩写 | 实际语法 n0 | 实际 m0 | 状态 / K | work |
| --- | ---: | ---: | --- | ---: |
| auction-596 | 15 | 1 | complete / 15 | 0 |
| auction-950 | 65 | 3 | complete / 51 | 460 |
| knapsack-967 | 15 | 5 | complete / 6 | 339 |
| knapsack-131 | 65 | 11 | complete / 48 | 2128 |
| small-world-113 | 15 | 121 | complete / 10 | 39778 |
| random-er-graph-15 | 65 | 577 | budget / unavailable | 200000 |
| ba-random-graph-30 | 298 | 44552 | budget / unavailable | 0 |

5 个完成快照又用独立 Python Fraction 全行对公式核对 n0/m0/P/Jreg/K，全部一致；这只验证特征公式，不是 65 变量实例的独立 MC 验证。small-world-113 一次本机 Root K CPU 约 0.001579 秒、峰值逻辑条目 2128；577 行例约 0.009681 秒、条目 10328，在 work=200000 中途退出且不暴露部分和。单次短调用可能打印 0，不把该值当作零开销证明。

最大行数例的总行对 **992418076**，实际原始项 **5103184**、最大度 **22111**；两项预检都超过当前 work 额度，因此不创建新的支持/关联表即退出，work/entries 均为 0。其 Root K CPU 一次约 0.000003 秒，仅是这次预检成本；绝不包含原输入解析和已有 RootStats 采集，更不是整实例总时间。头部声明变量与实际语法变量可不同，本例实际出现 298 个变量，不能用声明数偷偷替换 n0。该结果同时说明：不能要求每个 PB 实例都完成原公式 K，阶段策略必须接受明确的预算退回。

#### 本轮验收（PASS）

普通非 GLPK Release **41/41**（10.01 秒）、本地静态 GLPK Release **47/47**（12.21 秒）、GLPK Debug + ASan/UBSan **47/47**（122.17 秒）。测试程序末新增的 OPB 只读诊断入口在三种构建均重新编译，普通与 sanitizer 的根统计专项另复验通过；没有修改生产算法来迎合数据结果。sanitizer 沿用 `/tmp/pbmc-v12-asan`，环境 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，不包含 LeakSanitizer。日志 `/tmp/pbmc-root-k-{default,lp,asan}-tests.log`，补测 `/tmp/pbmc-root-k-{default,asan}-focused.log`。回归耗时不是性能提升证据。`core/{Counter.h,Counter.cc,simplify.h,simplify.cc}` 与 `pbmc-mod/core` 逐字节同步，`git diff --check` 通过；未创建 git 提交。

**下一步**：先审阅本关的 K 完成比例及 PB 数据成本，再独立接入阶段选择：读取当前组件未赋值 n、复用同一个根 K、基础 UP/BRS/必要规范化无条件保留；K 不可用或 LP 不可行时明确退回现有路径。采样估计、新公式或预算调参须独立标记，不把本轮诊断当作已经启用 Adaptive K。

### 17.18 单一 ablation 接口及预算逐项审计（2026-12-11）

#### 接口收敛

按用户明确要求删除 `ConfigCounter::inprocess/lp_full` 与对应 CLI/模式分支，不留弃用别名。`ConfigCounter::simplify()` 只是根据“普通 MC、非 d-DNNF、是否至少有一个编号未消融”计算是否需要调度，不是另一个可配置总开关；没有新增启用状态字段。全部 12 项关闭时，主循环不调用简化、不计算 RootK，详细统计保留技术调用 0。重复消融编号去重，未知编号拒绝。

框架已有 12 项编号保持：BRS=1、BICP=2、CS=3、SC=4、GCD=5、Cardinality=6、RPR=7、RSR=8、RUP=9、SB-LP=10、SC-LP=11、RIR-LP=12。无 `-ablation` 或空值表示全开；例如 `-ablation=10:11:12` 仅关闭三种 LP。普通构建未编译 GLPK 时，LP 方法明确无操作，详细后端统计报告 unavailable/disabled；不为旧 weighted/projected/d-DNNF 路径增加简化实现，显式给这些模式传消融编号会报错，其原生默认流程保留。

默认缓存改为自动选择：有技术开启的精确 MC 使用 residual，使 CS/SC/删行可真正发布而非 proposal-only；全部消融或原生不支持模式默认 legacy。原 `-simp-cache=legacy/bypass/residual` 仅作缓存实验对照，显式 residual/bypass 可用于全部消融的计数对照，但不允许用到未实现的 weighted/projected/d-DNNF 组合。Legacy 仍不接受结构提交，不因接口简化而放松 cache identity/Reason/Undo 合同。

生产代码、README、启发式/LP 对照脚本与测试均迁移到当前接口。`scripts/compare_lp.py` 现在比较“全关基线/指定单项 LP/全开”，只用 ablation 构造命令，不再比较 budget/full；原双模式测试替换为 `run_ablation.py` / `revision_ablation`，保留精确计数、消融、后端关闭、错误/超时不得当完成结果的覆盖。原参考模式宽实例测试改为验证当前预算会安全停止；未证明候选和 double 不可精确表示仍必须拒绝。历史测量报告和归档不删除。

#### 预算不是数学条件，也不是消融开关

本轮**不调整**原预算数值，正式代码保留一套有预算实现。技术被消融后不运行；技术已启用但资源不足可能少做推导。BUDGET/UNKNOWN 本身既不是冲突，也不是 SAT/UNSAT 证明：不提交未证明修改、不令分支计数为 0，返回主循环继续必要传播/其他规则/分解与搜索。原生 UP 必须执行完毕或正常处理真实冲突，不能因可选规则预算耗尽而跳过它。

各技术的 `200000` **分别计费，不是所有技术共享一个 200000**；同一个组件与决策前缀的一次访问中，蕴含、行版本变化与外层重复不会重置额度，临时 probe 回滚也不重置。实际组件切换/分解、真实回跳或决策前缀变化才按现有 `SimpBudget::begin/clear` 建立新访问。整个搜索有很多访问，因此没有由这些数字推出的全实例总成本上限。

| 技术 | 正式实现的额度/筛选 | 计费对象和限制范围 |
| --- | --- | --- |
| BRS、CS、GCD、Cardinality | 无独立候选/work/时间预算 | BRS 做必要审计；后三者借 dirty 跳过已检查状态。多次扫描仍可能昂贵；dirty 是调度去重，不是时间上限 |
| RPR | 无独立硬预算 | 同 LHS 精确规范化/hash 分桶减少比较，不等于运行成本被硬限制 |
| BICP | 每次访问 32 次候选处理；每方向 50000 work；累计 200000 work | 候选次数和 RoundingSat deterministic work；一候选通常两个方向，实际可提前退出 |
| SC | 每目标 Top-8 helper；累计 128 次 target/helper 配对；每个配对的每个待改系数最多 4 个 ratio；200000 work | 行/系数构建、incidence/helper 扫描、ratio 候选及精确界检查与提交前复验 |
| RSR | 4096 个无序行对；200000 work | 每对可检查两个蕴含方向；按 helper/target 文字扫描收费，复验重复收费 |
| RUP | 32 个目标行；200000 输入 work | trail 长度 + 目标文字数 + 可用 helper 母版文字数；复验重新收集/再次收费 |
| SB-LP | 16 个候选变量；32 次 MIP；初次输入 50000 work；累计 200000 work；精确复核映射至多 64 变量 | 一个变量可能 MIN/MAX 两次优化；输入记账包含变量、trail、母版和 residual；累计还包括 exact checker 的 deterministic work |
| SC-LP | 8 个目标行；累计 32 个目标项/32 次 MIP；初次输入 50000；累计 200000 work；至多 64 个当前未赋值变量 | 要求整条目标行的项数能装入剩余 32 项额度，否则停止此次目标遍历；不是给每条行各 32 项 |
| RIR-LP | 8 个目标行/8 次 MIP；初次输入 50000；累计 200000 work；至多 64 个当前未赋值变量 | 每个目标一次最小化，候选通过 checker 和当前前提复验后才失活 |
| RootK 诊断 | 200000 work；200000 临时逻辑条目；累加有理数分子/分母各 32768 bit | 根只计算一次，不是每组件重算；包括原项数/最大变量度预检。耗尽不输出部分 K，不影响当前固定选路 |

**BICP 的 work**：当前 RoundingSat `getDetTime()` 为 `1 + NADDEDLITERALS + NWATCHLOOKUPS + NWATCHLOOKUPSBJ + NWATCHCHECKS + NPROPCHECKS + NPROP + NTRAILPOPS + NDECIDE + NLPPIVOTSROOT + NLPPIVOTSINTERNAL`。BICP 用单次 probe 前后的差值（至少记 1）。它是若干操作计数之和，不是秒；全局 Reason/trail/活动度快照、恢复和 allocator 等 CPU 成本未全部体现在该数字里。实际传播完成后才检查本方向 50000/节点余额，超限将探测结果视作 UNKNOWN，所以单次探测可以先超过阈值，并非传播到第 50000 次就硬中断。32 是候选处理次数，不保证 32 个不同变量；蕴含后重入无跨调用游标，可能重试/计费先前候选，不能称为整个组件完整探测。

**SC 的候选截断**：Top-8 是 helper 排序后实际尝试的上限，构造候选可能仍需访问大量 occurrence，扫描成本另记 work。128 不是行数，也不是一定 128 个不同无序 pair；方向/重入都可再次计费。4 个 ratio 是每个待改系数的候选上限，不能把它说成所有 SC 推导只有 4 次运算。排序保留的 helper/ratio 不是完整证明空间，可能漏掉有效强化，但不准提交不成立的强化。

**RUP 的限制**：200000 主要是输入规模记账，未把全部 watch/传播访问按该预算硬中断，也没有本模块独立的 50 ms 时限。isolated proof 的构建与一次 `runPropagation(true)` 仍可能花时间；不能把输入 work 当成完整传播成本或严格耗时上界。

**LP 的三层限制必须分开**：

1. 上表是目标/MIP 数、输入/累计 work 和变量筛选。SB-LP 的 64 检查位于候选的 exact 映射处，映射含相关母版中的变量，可能比当前未赋值变量多；可以已经花了 GLPK 优化费用才发现 checker 映射超限。SC-LP/RIR-LP 则先检查当前组件的未赋值变量数，超过 64 直接跳过；其 checker 仍沿用全局编号/guard/trail，64 不代表隔离求解器的整个分配规模或内存硬上限。
2. 每次 GLPK `simplex` 和 `intopt` **各**设 50 ms，两个阶段不是合计 50 ms；SB-LP 一个变量最多调用两次这种优化。它不是整个 LP 技术、整个节点或整个实例只允许 50 ms。模型收集、稀疏矩阵转换、构建/销毁等在这些调用之外，限额也不是严格墙钟承诺。
3. 每次 exact checker 设置 0.05 秒的 RoundingSat **用户 CPU 时间**截止。加载/处理输入可能先用掉时间但尚未到检查点，销毁与状态恢复也会额外耗时，故整个 checker 并不保证不超过 0.05 秒。没有通过精确复核的浮点 infeasible/近整数候选不能直接生效。

**不是可随意取消的工程预算**：double 输入/目标的 `2^53` 精确整数范围、有限性检查、`round` 后偏差 `<=1e-7`、GLPK 4.65 行/列各 100000000 和 nnz 500000000 的 API 维度边界、索引/整数不溢出、证明/Reason/等式/Undo/cache 有效性，均属于数值或实现安全条件，不是“为了省时间只搜一部分”。超出 LP 数值范围应跳过 LP、保留原始精确 PB，不截断系数，不用增大 EPS 冒充证明。

**实例/缓存资源另算**：原有 `-cpu-lim`、`-mem-lim` 是进程级 CPU/虚拟内存保护，`-cs` 默认 4000 MB 是缓存的非严格大小限制，均不等于某个规则的访问额度。可选规则没有统一的严格整实例耗时保证。计数未完成、超时或内存不足仍不得报告为数学计数 0。

**参数结论仍未定稿**：候选 32/8/128、LP 的 16/8/64 等均为当前工程截断，不是移植自 EDPLLSim 的完整遍历数学定义，也未经全 PB 数据集证实最优。本轮只是按用户要求统一控制接口，不把这些额度永久化；后续修改应分别比较收益/总耗时/分解/cache 效果，而不是因某个数字看起来小就无验证扩大或删除。

#### 验收与归档边界

**验收**：普通 Release **46/46 通过**（18.35 秒），GLPK Release **52/52 通过**（16.07 秒）；GLPK + PaToH Debug 的 **ASan/UBSan 为 51 项通过、1 项明确跳过、0 项失败**（231.31 秒），不把跳过计作 52 项全通过。Release 中 `revision_rup_memory` 均实际执行并通过。回归耗时包含本机并发构建/测试环境影响，不是算法性能比较。日志 `/tmp/pbmc-ablation-{default,lp,asan}-tests.log`；sanitizer 目录 `/tmp/pbmc-v12-asan`，使用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，未声明 LeakSanitizer 覆盖。

新 LP 消融脚本另用 `examples/opb/weighted-terms.opb` 完成“全关 / 仅 SB-LP / 仅 SC-LP / 仅 RIR-LP”四组，全部完成并得到 MC=5；报告 `/tmp/pbmc-ablation-compare-20261211.json`，命令中没有已移除的模式开关。这是接口烟测，不是性能结论。`bin/pbmc` 与 `bin-lp/pbmc` 已用本次验证后的构建更新，命令行实测关闭三种 LP、全部关闭均得到 5；`git diff --check` 通过，未创建 git 提交。

生产修改仅在 `src/`、当前构建/测试/实验脚本与主文档；保留用户现有启发式、输出协议、冲突前提与其他未提交改动。`archive/` 历史覆盖包不参与编译，未写回归档。旧双模式测试被统一消融测试替换，测试历史和既有测量报告仍可追溯。K 阶段选择仍未实现，本轮没有顺带新增算法或调参。

ASan 回归发现现有 RUP 地址空间测试将 RLIMIT_AS 限为 256 MiB，与 ASan 预留的大块影子虚拟空间冲突，出现 `Failed to mmap`，不是算法断言或检测到越界。该测试在两种 Release 原样执行；现在仅在实际编译了 AddressSanitizer 的测试程序中明确返回 77，由 CTest 标为 SKIPPED，不能算通过。其余 RUP 功能/计数/恢复仍在 ASan/UBSan 验证，未关闭数学断言，未修改生产 RUP 算法以避让测试。

### 17.19 删除全部简化预算、完整扫描与复杂度（2026-12-11）

**最新要求**：用户选择先不设置简化技术预算，后续需要时再增加。本节取代 17.18 的预算配置与更早的预算设计，不保留巨大的伪上限、full/limited 双实现或隐藏开关；`-ablation` 仍是技术启停的唯一接口。

#### 已删除的控制

- BICP 的 32 个候选、每方向 50000 和累计 200000 work 全部删除；逐个未赋值候选做双向探测，结果不再因本模块额度超限改成 UNKNOWN。
- SC 的 Top-8、128 次配对、每系数 4 个 ratio 与 200000 work 删除；保留 Jaccard 排序但不裁掉尾部，检查全部适用重叠 helper 和该数学规则生成的全部不同 ratio。这仍是已经实现的两行 SC，不等于新增任意多条 helper 联合枚举或枚举全部实数比例。
- RSR 的 4096 对、RUP 的 32 个目标及两者 work 额度删除，提交前精确复验仍执行。
- 三种 LP 的 16/8 目标、32 项、32/8 优化次数、50000/200000 work、64 变量限制、GLPK simplex/intopt 各 50 ms，以及 exact checker 的 0.05 秒局部截止均删除。不再覆盖 GLPK 默认时限参数；库自身默认/API 的边界不是本模块新设预算。
- RootK 的 work/条目/有理数位数额度及高频变量预算预检删除；原稀疏算法精确算完，不采样，不用部分和产生 K，不再有 BUDGET 状态。零行对、零支持或所有变量度<=1 时的直接 Jreg=0 是精确数学捷径，继续保留。
- 删除 `SimpBudget`、额度快照、剩余额度计算、`SimpStatus::BUDGET`、budget/optional-skip 统计。原访问身份改成只计量 nodes 的 `SimpNode`，不存储或限制 work；扫描量、优化次数、CPU/分项时间等只读统计保留，不参与停止判断。

**保留的不是简化预算**：精确 MC 范围、实际组件/活跃行/证明前提适用性、等式双向事务、Reason、Undo、缓存身份、dirty 去重、整数/索引/GLPK API 边界、`2^53` double 安全门与 `1e-7` 近整数检查、精确 PB 复核均保留。没有合法证明的候选依然不能生效。分支启发式模块自己的资源设置、缓存大小与用户指定的进程 CPU/内存限制不在本次删除范围。

**完整扫描的含义**：没有有效变化时不再按数量/work/局部时限中断候选遍历；一旦产生新赋值或结构变化，仍立即返回主循环传播，再按最新状态继续，而不是在旧 residual 上凑满扫描次数后批量提交。Legacy 仍不发布 overlay；无后端、数值不支持、证明前提不合法等也不应被误称为“预算未删干净”。

**全局停止**：沿用现有全局异步中断/用户截止，在长扫描的检查点响应；GLPK 整数优化回调只检查这些全局条件并请求停止，不重新设置每技术限额。GLPK 阶段之间也检查全局停止。exact checker 不再设置临时 deadline，也不把全局中断吞成一次候选 UNKNOWN；其统计/临时求解器仍由原 RAII 恢复。某些原子操作、模型分配和 simplex 内部没有即时回调检查点，不承诺严格即时停止。停止或资源不足不发布部分 K，也不构成计数 0。

#### 当前实现的复杂度口径

以下区分“单次、没有提前取得有效进展的完整调用”和“整个节点反复传播/简化”以及“整个 MC 搜索”。设当前组件未赋值变量数 n、适用活动行数 m、文字总数 N、最大行长 L；等式在这里按实际方向行计数。RootK 单独用原输入 n0/m0/净支持，等式只计一行。

表中只先讨论主要内核的结构操作数量；大整数运算不是 O(1)。完整函数还需计入全局母版/行表过滤（许多方法扫描 `counter.rows_`）、残余构造、排序、solver 分配和状态快照。`findRow/findGroup` 当前是线性查找，等式与复验会增加相应开销；不把下表伪装成整个函数的紧确上界。

| 技术 | 单次主要内核成本 | 实现说明 |
| --- | --- | --- |
| BRS | O(N) 扫描 | `current/contentOf` 的残余与排序使实际常见成本含 O(N log(L+1))；单次满足行提交后会重入 |
| CS | O(N) 系数/界处理 | 同样另有残余、排序、等式查找等成本；dirty 只跳过干净行 |
| GCD | O(N·G(b))，G(b) 为 b-bit GCD 成本 | 还包括残余、排序与整数除法；不能把任意大整数 GCD 当固定一步 |
| Cardinality | O(N log(L+1)) | 当前先按系数排序，之后线性扫描判定等价基数形式 |
| BICP | O(n·Tprobe) | 每变量两个方向；Tprobe 包含原生传播与整套 trail/Reason/活动度快照和恢复，不保证仅与当前行 N 线性相关 |
| RPR | 常见规范化/排序约 O(N log(L+1))，另有 GCD | hash 分桶与完整签名判等；坏桶/大量不可删同签名行时比较可达 O(m²L)，并非最坏线性 |
| RSR | O(m²L log(L+1)) | 全行对、两个方向，以有序变量 map 计算系数差与精确最小界 |
| RUP | O(m·Tup-proof) | 每目标重建隔离公式、加入否定并传播；Tup-proof 含全局变量编号分配、输入加载和传播，复验另外执行 |
| 两行 SC | 保守结构上界 O(m²[L³ log(L+1)+log(m+1)]) | 每目标所有重叠 helper 排序；每个排除项生成/去重/排序 ratio，每个 ratio 用有序 map 算精确界，推导见下文 |
| SB-LP | 最多 2n 次 MIP、n 次 exact PB 查询 | 一个变量 MIN/MAX；已有模型可复用，不把这个次数当整个节点上限 |
| SC-LP | 最多 N 次 MIP、N 次 exact PB 查询 | 每目标重建模型约 O(m(N+n))；逐项清零/组装目标另含 O(N[n+L log(L+1)]) |
| RIR-LP | 最多 m 次 MIP、m 次 exact PB 查询 | 每目标排除自身建模，并做候选/提交前复验；建模约 O(m(N+n)) |

SC 更一般地，若每个排除项有 R 个不同 ratio，则一对行的代价含 `L*(L² + R² + R*(L log(L+1)) + R log(R+1))`：嵌套匹配、当前线性 ratio 去重、精确 map 界及排序。规范行每变量只出现一个文字时 R<=L+1，因此得到表中的保守上界；实际可以因稀疏重叠、早发现改写而明显更低。系数有理比比较/乘除/GCD 的 bit 成本还需另计。不是一句“扫 m² 对，所以只有 O(m²)”就能概括。

三种所谓 LP 当前设置了 0/1 整数列并调用 `glp_intopt`，不是只解连续松弛。记一次建模/优化为 TMIP，一次构建/求解/销毁隔离精确 PB checker 为 TPB，则粗略上界分别按 `n(TMIP+TPB)`、`N(TMIP+TPB)`、`m(TMIP+TPB)` 分析（含构造成本的宽松表示）。0/1 整数优化和 PB/SAT 搜索最坏都可能指数级，不能因技术名字有 LP 就宣称多项式时间。连续 LP 的理论算法与这里 GLPK simplex+分支定界+精确复核并不是同一成本模型。

#### RootK 的复杂度与大输入风险

设原语法项数为 T，非零净支持总大小为 N0，变量 v 出现在 dv 条原行，`Q=sum_v choose(dv,2)`，有交集的不同原行对数为 Pcap。当前算法的期望结构操作量约为 `O(T+N0+Q+Pcap·CQ)`，CQ 表示一次精确有理数累加成本；最后还需 P 和 K 的 GMP 运算。dense 情况下 Q 可到 O(n0·m0²)，同一行对共享多个变量会被多次计交集，不能只看 Pcap。

额外结构空间约 `O(N0+n0+m0)`，加每行交集 map 和 GMP 数字/临时空间；没有常驻 m0² 行对表。哈希访问按期望时间分析，精确有理数位数和 allocator/RSS 另计，时间平方不等于必须分配平方内存。

本地 44552 行例的 P=992418076，近 10 亿个原行对；incidence 重复访问还可能更多。删除预算后允许它完整计算，但可能很慢。这个大例本关不作为短时间测试执行，不报“已完整验收”；不因担心成本偷偷采样或返回部分 K。后续可单独研究等支持聚合、数据结构/结果复用等保持完整语义的优化。

#### 重入和整个搜索

上述不是一次节点访问的总复杂度。当前框架每次提交一个蕴含/改写/删行就回到传播再重入，若同一状态序列需 r 轮，应对实际每轮成本求和，不能只报单轮扫描。系数可能多次下降，r 不能只由 n/m 给出一个通用常数；无回跳时数学进展有单调性，但系数数值大、全局元数据扫描和重复 proof 都可能昂贵。整个精确 MC 搜索最坏仍可能指数级，分解和 cache 提供实际收益而非最坏多项式保证。

#### 验收与当前停止点

新增 `scan-test` / `revision_full_scan_unit` 替换额度测试：SC 星形例完整检查 4160 个有向目标/helper 配对，既越过原 Top-8/128 限制，也验证将 work 统计设为 200000 不影响执行；RSR 实际检查 4950 对/9900 个方向；6 变量 SC 例实际检查同一配对首个待改系数的 6 个 ratio。访问身份只验证计数，不再设置额度。

原各规则测试改为 BICP 40 候选/80 probes、RUP 33 个目标、SB-LP 17 个目标/34 次优化且同节点可重复完整扫描、SC-LP 65 个目标/130 次优化、RIR-LP 65 次优化；66 变量 backbone 实际通过精确 checker。RootK 1000 条重复行的 499500 个非零行对完整计算，work 超过原 200000 后仍产生精确 Jreg/K；独立 Python Fraction 验证和全局中断不发布部分 K 的覆盖保留。数值拒绝、伪造 overlay 拒绝、Reason、回滚、等式与三 cache 独立 MC oracle 继续执行。

**真实输入公式复核**：原先中途触发 200000 work 的 `random-er-graph-15.mtx.opb`（65 个实际变量、577 条原行）现在完整计算：P=166176，非零行对=98230，work=312129，Jreg=`15348514286432077/193520558138707800`，K=60。再次以独立 Python Fraction 全行对公式核对 n0/m0/P/Jreg/K，全部一致。日志 `/tmp/pbmc-fullscan-root-input.log`。这是特征公式验证，不是该 65 变量实例的 MC 验证；本关没有运行最大的 44552 行 K 完整计算，也没有据并行构建环境下的单次 CPU 数值宣称性能提升。

**验收**：最终普通 Release **46/46**（15.49 秒）、GLPK Release **52/52**（14.80 秒）通过；GLPK + PaToH Debug 的 ASan/UBSan 完整回归 **51 项通过、1 项明确跳过、0 失败**（206.23 秒），跳过仍是已说明的 256 MiB RLIMIT_AS/ASan 影子空间不兼容项，该内存回归在两种 Release 实际通过。末尾只调整局部变量名/注释后，三种构建均重新编译，sanitizer 完整扫描/根 K/BICP/RUP/三 LP 专项 **8/8** 再通过（10.21 秒）。日志 `/tmp/pbmc-fullscan-{default,lp}-final-tests.log`、`/tmp/pbmc-fullscan-asan-tests.log`、`/tmp/pbmc-fullscan-asan-final-tests.log`。ASan 环境沿用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，不声明 LeakSanitizer 覆盖。

`bin/pbmc`、`bin-lp/pbmc` 同步本轮构建；`git diff --check` 通过。没有为补回覆盖设置隐藏限额，未更改原有分支启发式实现、用户其他工作或历史归档，未创建 git 提交。K 仍未用于阶段自动选路；下一阶段若研究性能，先区分完整候选遍历、结构/证明复用与真正的算法变更，不自行恢复用户已经要求删除的预算。

### 17.20 PBMC RIR-LP 迁移检查：固定变量边界与 GLP_EBOUND（2026-12-14）

#### 来源问题与结论边界

用户提供的迁移说明指出：GLPK 对双边界 `GLP_DB` 要求 `lower < upper`。固定列 `[0,0]`、`[1,1]` 必须用 `GLP_FX`；先按原逻辑处理 `lower > upper` 的空域，再选择边界类型。若保留固定列，需要同时覆盖**初始建模**与**传播/收紧后的边界更新**，不能只修一处。这与大整数精度无关，普通 0/1 变量也能触发。

本地 GLPK 4.65 源码 `src/draft/glpapi06.c:glp_simplex`、`glpapi09.c:glp_intopt` 均检查 `GLP_DB && lb >= ub` 并返回 `GLP_EBOUND`。整数优化还会拒绝不合法的非整数边界，因此 `GLP_EBOUND` 是模型/API 错误，不是数学不可满足证明，也不是可以加 EPS 消除的舍入噪声。

**来源实验数据的身份**：用户报告来源实现的 Random 单轮直接求解数从 174 恢复到 205，31 个新增直接求解实例的计数均与原版一致；已确认影响是漏简化/少报直接求解，而非这 31 个实例输出错误计数。本轮没有复跑该来源数据集，这些数字不是 PBMC 的实验结果或性能承诺。仓库内 EDPLLSim 参考源码仍能找到两处直接使用 `GLP_DB` 设置 `ranges` 的调用，本轮只审计，不修改参考项目。

#### 真实 PBMC 路径

- 三种 LP 共用 `src/core/simplify.cc:mipModel()`。全生产源码只有这一处 `glp_set_col_bnds()`，输入恒为 `GLP_DB, 0.0, 1.0`，随后设置整数列；没有传播后原地收紧列边界的第二处 API 调用。
- `sblp()/sclp()/rirlp()` 建立列映射时均过滤 `counter.Pos[var] != rs::INF` 的已赋值变量。`current()` 对真文字从 gap/RHS 减去系数、删除假文字，只把未赋值项放入 residual；再由 `mipRow()` 做负文字到有符号变量列的转换。两个步骤不同，不能漏掉 RHS 的精确代入。
- 新蕴含或 overlay 提交后立即回到正式传播，再从新 trail/residual 建模；SB-LP 可在当前不变赋值下复用模型做多个目标，SC-LP/RIR-LP 每目标排除自身建模。它们都不把新赋值写成旧模型上的固定列。
- 所有变量固定时不构造 LP；SAT/UNSAT 由原根处理/原生传播/计数流程决定，不能把“LP 未调用”解释成“LP 已直接求解”。原生传播的真实冲突先处理，不进入正常简化节点。

因此，当前 PBMC **不触发来源实现的固定列 GLP_DB 问题**，也不需要新增通用边界管理层。不能把现有 `[0,1]` 改为 `GLP_FX`，那会错误地固定原本未赋值的变量。未来如果改成保留固定列或增量更新模型，必须重新执行这里的两位置检查，对相等边界使用 `GLP_FX`，且不得改变原整数性或求解模式。

#### 本轮修补

审计发现共享 `optimize()` 原来会把 `GLP_EBOUND` 落入普通 unknown。现在在 `glp_simplex()` 和 `glp_intopt()` 返回后、读取可行性状态之前，分别显式检查该错误并抛出带调用阶段的 `std::logic_error`。主程序已有一致性错误出口，会输出诊断并以非零状态退出；不吞掉错误继续声称完成计数，不据此删行、固定变量、生成 UNSAT 或返回分支计数 0，也不依赖可能陈旧的求解状态。

修改仅为上述防御检查及一条输入列注释；没有新增 LP 运行开关/额度，没有更换 double 精度门、整数优化、exact checker、Reason/Undo、等式事务或 cache 身份，也没有往生产框架中添加 namespace/边界抽象。

#### 验证必须观察实际 LP 效果

扩充现有 `rirlp-test` 与 `run_gate_5_lp3.py`，不另写伪代码：

1. **初始已有固定变量**：分别令 `x5=0/1`，它在所有目标/helper 中都有非零系数。单测可跳过根简化，只让原生传播固定它，检查后续 LP 只有 4 个未赋值列，并确实完成 MIP、精确复核及目标行删除；端到端走正常根处理，与独立穷举比较。
2. **运行中固定并继续优化**：沿用并强化 `liveReason()`：决策 `x7=0` 后原生传播产生 `x1=1`，检查 LP 列数等于剩余未赋值数，RIR-LP 实际删行；原 Reason 对象、引用与回溯恢复不变。既有 `rollback()` 继续覆盖正向决策后提交及回滚。
3. **全变量固定 SAT/UNSAT**：原生初始化单测确认 SAT 时无 LP 优化、UNSAT 在原生路径被拒绝且未调用 LP；端到端在 legacy/bypass/residual 和全关/仅 RIR-LP 六组组合中对照穷举，分别为 1/0。
4. **真的触发库错误**：Linux GNU/Clang 测试目标使用链接器 wrap，仅在测试中检查 PBMC 传入 GLPK 的列边界/整数性，并故意在 simplex 前写入错误 `[0,0]`、`[1,1]`，或在正常 simplex 后、intopt 前写入错误固定列。要求真实 GLPK 返回 `GLP_EBOUND`，生产 `optimize()` 明确报出相应阶段，unknown/精确检查/提交均不增加，trail、Reason、overlay 不变。GLPK 内部整数搜索子问题可以合法使用固定列，测试不把其内部调用误当成 PBMC 建模入口。

无故障测试必须没有 `GLP_EBOUND`；故障注入测试则必须恰好观察到预期错误，不能把错误漏报当通过。非 Linux GNU/Clang 环境不编译该链接器注入层，保留其他功能测试；本轮不宣称已验证这些其他平台。最终计数一致不足以证明 LP 在工作，必须同时检查 MIP 调用、候选、精确复核、删行提交与错误处理。

**本轮验收**：普通 Release **46/46**（24.25 秒）、GLPK Release **52/52**（23.71 秒）全部通过；GLPK + PaToH Debug 的 **ASan/UBSan LP/消融/计时专项 8/8**（10.90 秒）通过，包括本轮真实 `GLP_EBOUND` 注入与状态不变断言。这是 sanitizer 专项，不冒充重新执行了整个 52 项套件；此前完整 sanitizer 回归的范围及内存测试跳过仍见 17.19。环境为 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，不声明 LeakSanitizer 覆盖；耗时仅为本机并行构建/测试记录，不是性能对比。日志 `/tmp/pbmc-glpk-bounds-{default,lp,asan}-tests.log`。

`bin/pbmc`、`bin-lp/pbmc` 同步验证后的构建，`git diff --check` 通过。没有修改参考 EDPLLSim/历史归档、无关共享结构、数学规则或用户未跟踪目录，未创建 git 提交。后续若引入增量固定列，按本节重新验收初始和更新两个位置；未把迁移来源的 174/205/31 当作 PBMC 验收数字。

### 17.21 整体框架审查、资源修复与去冗余（2026-12-15）

#### 审查范围与真实顺序

本轮重新检查 `src/core/simplify.cc/.h` 全文及 `Counter::simplifyNode()/count_main()` 调度，核对原生传播、Reason、等式双向发布、overlay/undo、组件绑定和相关缓存使用点；未重写原公共数据结构、根预处理、冲突学习或分支启发式。改变运行顺序是另一项算法调度决策，本轮先向用户提供真实状态，未擅自重排。

节点流程仍为：**原生 UP 到不动点 → 无冲突时执行以下简化顺序 → 组件分解 → cache lookup → 分支**。真实传播冲突走原有分析/选择性学习/回跳；恢复状态后重新 UP。任何技术提交 `IMPLIED/ROW_CHANGED/ROW_REMOVED` 都立即返回传播，再从 BRS 重入；不是先在旧 residual 上跑完全部规则再统一提交。

| 调用顺序 | 阶段 | 方法 | 当前作用 | `-ablation` 关闭编号 |
| --- | --- | --- | --- | --- |
| 1 | 变量/基础 | BRS `brs()` | 原生不动点审计、满足行删除；已合并 BasicCheck 与原 RIR | 1 |
| 2 | 变量 | BICP `bicp()` | 双向原生探测：失败文字、公共蕴含，正式 Reason 提交 | 2 |
| 3 | 变量 | SB-LP `sblp()` | 优化变量上下界产生固定候选，精确 PB 复核 | 10 |
| 4 | 系数 | CS `cs()` | 单行系数饱和 | 3 |
| 5 | 系数 | GCD `gcd()` | 系数公因子约简，RHS 精确向上取整 | 5 |
| 6 | 系数 | Cardinality `card()` | 原生等价基数约束识别/规范化 | 6 |
| 7 | 系数 | SC `sc()` | 目标行 + 单条 helper 的两行强化，复用 occurrence | 4 |
| 8 | 系数 | SC-LP `sclp()` | 当前适用辅助行联合优化，精确复核后缩系数或删目标行 | 11 |
| 9 | 约束 | RPR `rpr()` | 平行/反向平行行比较，冗余删除或真实组件冲突 | 7 |
| 10 | 约束 | RSR `rsr()` | 精确差分界的广义包含删除 | 8 |
| 11 | 约束 | RUP `rup()` | 隔离公式加入目标否定，只用原生传播检验冗余 | 9 |
| 12 | 约束 | RIR-LP `rirlp()` | 排除目标后优化其左式，精确复核冗余并删除 | 12 |

**编号不是执行次序**；例如 `10` 是 SB-LP，不是第十个调用。GLPK 未编译时三种 LP 不执行。这里的 LP 后端仍是 0/1 整数优化，不是只做连续松弛。`syncDirty()` 是 CS/GCD/Cardinality 之前的调度辅助，不是第十三项技术。RV 体现在按 trail 构造残余行，没有独立消融入口；Equality-aware 是所有规则的安全要求，独立 Equality-specific 技术仍未实现。根预处理与 RootK 诊断不属于以上 12 项，K 仍未选路。

#### 两个已复现问题

1. **LP 临时精确检查器缺少资源释放**。原 `ExactSolver` 继承的 `rs::Solver/ConstraintAllocator` 没有释放原始 `ca.memory` 的析构函数。每次 exact checker 都创建新 arena，安全大系数约束还持有独立 heap 对象。RUP 已有局部析构修补，但三种 LP 共用的精确检查器没有它。新增回归在旧生产实现上失败：预热后连续 8 次真实检查，虚拟内存增长 **35684352 字节**；这不是最终模型数比较能发现的问题。
2. **SC 错把目标准入条件应用于 helper**。原来只有本身能成为 SC 目标的行才进入索引；若一行在当前 trail 下未饱和，即使其母版残余经安全截顶后能作 helper，也被整个排除。回归原式 `5x1+3x2+2x3>=5` 与 `5x2+3x3+2x4>=5`，令 `x4=1`，第二行未赋值系数为 5/3、gap 为 3；它不能直接作为当前实现的目标，但作为 helper 可证明第一行 `x1` 系数缩到 3。旧实现漏做该步，新增单测失败。该问题是漏简化，不据此宣称旧计数错误。

旧实现的两项失败日志：`/tmp/pbmc-simp-review-baseline-tests.log`。测试先于生产修改编译并执行，不能用编译前的旧测试二进制或只检查最终计数作为复现证据。

#### 实际修复与简化

- **一个 `ProofSolver` 管理两类隔离检查器的资源**：仍放在 `simplify.cc`，复用原生 solver；`input()` 沿用 LP 的原生输入路径，`conflict()` 沿用 RUP 的传播路径，不把 RUP 改成完整 SAT 搜索。退出时对 `constraints` 中仍持有的对象 `freeUp()`，再释放 arena；原生 `reduceDB()` 已释放并移除的对象不二次释放。覆盖正常 SAT/UNSAT/假设不一致、提前返回及异常的对象生命周期，不修改全局/主搜索 solver 的析构协议。
- **SC 目标/helper 分别准入**：行的 target 或 helper 任一可用即保留视图，目标循环跳过无 target 的行；helper 仍取活动母版残余、按原规则截顶，使用原 occurrence 索引并在提交前重验。没有使用任意伪造 overlay 作为证明依据，也没有新增多条非 LP helper 联合定理。`sc_rows` 现在统计保留的目标或 helper 行视图数，不能误称全部都是可改写目标。另减少一次不必要的 residual 内容深复制。
- **BICP 基线每次调用只保存一次**：同一真实节点下所有双向探测都必须恢复到相同基线，因此不再为每个假设重新复制整套 trail/Reason/phase/活动度/约束状态。正常与异常共用一个 `restore`；每次恢复与逐项校验仍保留，正式蕴含提交仍立即返回。原生工作量按每次 `getDetTime()` 差值计量，`NTRAILPOPS` 保持单调，不能为减少统计而破坏 watched 扫描代数。减少的是重复快照创建/分配，不是删除每次恢复，更不宣称整体 BICP 最坏复杂度发生阶数改善。
- **直接去冗余**：11 处相同组件 ClID 筛选代码收为短函数 `rowScope()`；它每次构造当前作用域，不缓存可能过期的 residual。三个 GLPK 输出状态恢复使用同一个短作用域对象；移除 SC-LP/RIR-LP 局部候选中写入但从不使用的 `group` 字段（真正等式身份仍从 RowInfo 校验）；Undo 恢复移动已消费的内容，避免两次深复制；`run()` 最后一项直接返回。没有新增规则 namespace、通用插件层、预算/开关或修改公共头文件。

#### 依赖与后续热点

各项消融可分别关闭，但不是数学上互不相关：GCD/Cardinality 和 SC 目标目前要求残余满足相应饱和前提，关闭 CS 可减少它们的适用机会；本轮修复的是不必要的 **helper** 排除，没有偷偷把目标前提去掉。三种 LP 位置、BICP 与廉价系数规则的先后，留给用户统筹与对照实验，不能仅按调用名推断哪个顺序更快。

`solverRef/findRow/findGroup` 的部分线性定位、各规则重复构建 residual、CS/GCD/Cardinality 的相似但带不同统计/等式事务的遍历、LP 反复建模/证明重建和 RootK 大例完整计算仍有优化空间。本轮没有为缩短文件强行合并其不同证明语义。特别是 `ComponentBind.cref` 属于 **ComponentManager 自己的 allocator 副本**，不能直接拿去索引主 solver 的 `ca` 来“加速” `solverRef()`；后续若增加定位缓存，必须处理 GC/版本/对象所有权，而不是复用错误地址。

#### 回归要求与结果

新增 Linux `revision_lp_proof_memory`：两组小系数/安全大系数母版，伪造但不获证明的 LP 候选，要求完整执行 **520 次真实 exact rejection**、不提交赋值；256 MiB 进程地址空间限制和 16 MiB 预热后增长阈值只属于测试，不是生产简化额度。修复后实测预热后虚拟空间增长 **0 字节**；这不是全项目无泄漏证明。ASan 下该 RLIMIT_AS 测试明确返回 77，原因仍是影子地址空间不兼容；普通单测另执行两组各 16 次 proof，保证 sanitizer 并不跳过重复构建/销毁的功能覆盖。

BICP 的 40 候选/80 probes 验证重复三次，检查累计 120/240 且 trail、Reason、phase、活动度不变；保留失败文字、公共蕴含、等式、GC 后恢复测试。SC 新单测在正式决策/UP 后检查缩系数、原始约束对象与 Reason 不变，独立穷举脚本比较带 `x4=1` 前提的改写前后完整模型集合。原三 cache、dirty 唤醒、Undo、等式、数值拒绝、GLP_EBOUND 故障注入和计数 oracle 均继续执行。

**最终验收**：普通 Release **46/46**（17.45 秒）、GLPK Release **53/53**（16.91 秒）通过；GLPK + PaToH Debug 的完整 ASan/UBSan 回归 **51 项通过、2 项明确跳过、0 失败**（266.12 秒）。两个跳过项为 RUP 与新增 LP 的 RLIMIT_AS 内存测试，两者在 Release 实际执行并通过；sanitizer 仍执行重复 proof 功能、等式、Reason/GC/Undo、SC、新旧 cache 和独立 MC oracle，不把跳过计作通过。环境沿用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，未声明 LeakSanitizer 覆盖。日志 `/tmp/pbmc-simp-review-{default,lp,asan}-tests.log`；耗时只是本次环境记录，不用于性能比较。

生产 `simplify.cc` 从 2759 行减为 2702 行，净减少 57 行；不以行数代替正确性或性能验证。`bin/pbmc`、`bin-lp/pbmc` 已同步 Release 构建，`git diff --check` 通过，未创建提交。没有改动原公共头文件/计数回跳/缓存协议、用户未跟踪的 EDPLLSim 副本或历史归档。本轮不宣称全 PB 数据集性能提升或发现了错误解数；下一步由用户先统筹表中的阶段/技术顺序，再做单独的调度变更与差分实验，不提前恢复预算或启用 K 自动选路。

### 17.22 SC 超图优先选择核实与统一交付（2026-12-15）

**SC 已实现的选择机制**：以变量为顶点、约束支持集为超边；复用 `ComponentManager::rowOccurrences()` 的冻结 incidence，不维护第二套超图。对目标行的每个未赋值变量查 occurrence，过滤当前组件、失活行和自身，再对母版残余支持重新检查交集。候选按 `|support(target) ∩ support(helper)| / |support(target) ∪ support(helper)|` 降序排序，相同分数按 RowVersionID 稳定排序；比较使用整数交叉乘法，不用浮点 Jaccard。没有 Top-8 或候选额度，只有有效提交才返回传播；冻结 occurrence 只定位候选，不当作逻辑证明。既有 indexedHelper/disjointIndex/full-scan 测试覆盖相关候选优先于干扰行、失活过滤、不相交排除和完整配对。

这属于超图重叠启发式，不是调用 PaToH 分区来选择 SC helper。非 LP SC 仍是“一个目标 + 一条 helper”的两行定理；多条 helper 同时联合优化由 SC-LP 实现，不能把候选超图索引误报成已经实现任意多辅助行的非 LP 联合推理。

**为何曾有两套目录**：`build-lp/bin-lp` 是含 GLPK 的构建产物，普通 `build/bin` 曾可不含 GLPK；不是另一个 SC/LP 算法源码。运行时 LP 独立模式在 17.18 已删除，但构建接口没有同步收敛，这是本轮清理对象。LP 与非 LP 早已在同一 `run()`，此次不改变技术顺序或数学规则。

**当前唯一交付合同**：

- `make` / `make release` 在 `build/` 编译，输出 `bin/pbmc`，内含全部 LP/非 LP 技术；GLPK 为必需依赖。`make` 复用/构建仓库内 GLPK，直接 CMake 缺少库时报错并提示依赖准备，不静默省略技术。
- 删除 `release-lp/debug-lp/test-lp/reviewer-lp` 和 `build.sh rlp/dlp` 入口，不保留别名。`make check` 运行同一 `build/` 的全部测试。审稿人 `make reviewer` 准备本地 GMP/GLPK 后，也输出同一个 `bin/pbmc`，`check-reviewer` 检查同一构建目录。
- 删除 `PBMC_USE_GLPK` 构建选项、源代码中无后端空操作/输出分支；原缓存中的该选项被清除，防止 OFF 旧值造成误读。保留 `PBMC_GLPK_ROOT` 指定库安装路径，它不是算法模式。所有三种 LP 测试均纳入统一构建。
- Release 与 Debug 只是优化/诊断编译配置，不是 LP/非 LP 算法变体。保留普通 Debug、静态链接工具入口，不额外产生 LP 专属版本。PaToH 的可选启发式依赖与本次统一 GLPK 无关，未擅自改动。
- README、Makefile、build/clean 脚本及审稿人依赖说明同步修改；不修改用户其他缓存、启发式工作或历史归档。旧 LP 产物在统一构建验收后移出工作区，放入 `/tmp` 恢复目录，而不是删除技术实现或依赖源码。

**验收**：真实执行 `make release JOBS=2`、`make check JOBS=2`，统一 Release **53/53** 通过（9.73 秒），包含 SC occurrence/排序/完整扫描、三种 LP、故障注入、资源回归、缓存与启发式交叉计数。日志 `/tmp/pbmc-unified-build.log`、`/tmp/pbmc-unified-tests.log`。同一个 `bin/pbmc` 全开/关闭 10:11:12 均得到示例 MC=5；详细输出确认 GLPK 后端与全开消融。已移除的 `build.sh rlp` 与 `make release-lp` 均明确拒绝，未生成旧目录。shell 语法与 `git diff --check` 通过。

核对三个旧目录均为本项目的生成物后，将 `build-lp/`、`bin-lp/`、`build-reviewer-lp/` 移至可恢复目录 `/tmp/pbmc-retired-lp.StMgQV`，当前工作区不再保留它们；未删除源码、依赖或用户缓存/启发式改动。审稿人入口已同步并用 dry-run 核对，不把 dry-run 报成重新执行了本地 GMP 自检；本轮未重跑 sanitizer，前次结果范围仍见 17.21。技术顺序仍按 17.21，未来阶段选路由用户另行统筹，不新增开关或预算。

## 18. 用户关注点与待决策事项（持续维护）

本节是项目内的持久记录。以后用户要求整理“我在意的地方”时，应结合这里与第 17 节的实际进度，区分已经实现、已确定要求与尚未决策的问题，不把讨论建议写成已完成结果。

- **唯一目标与安全底线**：只做无权精确 MC；所有 `>=/<=/=` 保持完整模型集合。不能为加速丢失模型、用浮点猜测提交改写，或破坏仍被 trail 引用的原生 Reason。overlay、证明依赖、等式双方向、回溯和分量计数必须一起正确。
- **代码风格**：参考 EDPLLSim 的集中、直接实现，短函数名，复用原公共代码/数据结构，尽量少抽象与重复。规则留在 `simplify.cc/.h`；不新建规则 namespace，现有 GPMC 是项目作用域而非一个函数。实现定义与调用处均标注 `// BICP` 等短标签，不堆砌解释性长注释。
- **文档和消融**：不再写独立伪代码；每轮先看本指南，模块完成后同步真实范围、测试、限制及下一步。单一 `-ablation` 控制所有技术，没有 `-inprocess` 或 LP 独立运行模式；BRS 已替代 BasicCheck+RIR，一个方法一个编号。普通精确 MC 默认全开。
- **Cache 与超图**：以已迁移的 EDPLLSim 风格母版、残余身份、懒处理/唤醒、打包压缩及 PBMC gap 合同为现状，不从旧草稿重新造 cache。SC 已复用 occurrence；未来 DHP-P 按需导出共享 incidence，不先维护第二套重复超图。
- **不设置简化预算**：用户已明确取消候选数、Top-8、ratio 数、配对数、work、LP 变量门槛、局部时限以及 RootK 额度，见 17.19。work 只保留统计，不影响控制流；以后只有用户需要时再添加额度，不提前保留双实现。数值/证明/Reason/恢复与库接口安全条件仍然有效。
- **LP 转换不是重复数学规范化**：PB 正文字/负文字形式要转为 GLPK 的变量列与有符号 double 矩阵，例如 `3~x+2y>=4` 转为 `-3x+2y>=1`；原 PB 不被浮点覆盖。超出当前 `2^53` 安全范围则跳过该 LP 机会，继续精确搜索，不截断原系数。
- **容差与复核成本**：`#ifndef` 等是编译条件，不是数学证明；具体区分见 7.6。当前 `integerObjective()` 先检查有限性/范围，再近整数 `round` 并要求偏差不超过 `1e-7`，最后才转整数，不是直接强转。EDPLLSim 的带 EPS 的 `ceil/floor` 可作候选转换参考，但 EPS 不是逻辑证明。当前 exact checker 是进程内 RoundingSat SAT 检查，不是调用外部计数程序；仍会有重建与搜索开销。17.15 已补分项计时，是否复用或换更便宜的可靠证明方式须看结果，不能默认新增复核必然划算。
- **GLPK 固定边界迁移**：固定列必须用 `GLP_FX`，创建与更新都需检查；这不是大整数精度或 EPS 问题。当前 PBMC 消元已赋值变量、代入 RHS，只有未赋值的 `[0,1]` 列；`GLP_EBOUND` 已改为显式模型错误，不能当 unknown/UNSAT。以后迁移或改成增量模型时重查 17.20，验收同时看实际优化/提交和错误，不只看最终解数；来源实验数字与 PBMC 结果严格分开。
- **Adaptive K 的口径**：PB 数据集的 n/m 通常大于此前 EDPLLSim 实验；使用原始输入特征，等式按原行只计一次，并区分声明/实际/活动变量。根特征和精确预算化 Jaccard/K 诊断已实现（17.17，n0 使用实际语法变量数），阶段选路与 PB 标定仍未完成；不能拿固定额度、部分行对统计或诊断完成冒充已经验证的自适应策略。

