# EDPLLSim 启发式迁移到 PBMC 实施指导

本文以当前仓库 `AAAI_EDPLLSim/src/` 和 `core/` 为依据，设计先迁移非 P 启发式、再迁移 P 启发式的实施路径。算法集中到新建的 `core/heuristic.h` 与 `core/heuristic.cc`，PBMC 搜索器负责提供当前组件的残余结构和管理搜索状态。

以下章节保留完整实施设计；第 0 节记录当前实现范围。第一阶段优先 exact MC；PMC、WMC、WPMC 的候选过滤和验证要求也在下文明确。

## 0 当前实现范围

已实现 `core/heuristic.h/.cc`、统一残余视图、Legacy/Dom/Random/BC/DHP/Wdeg/DomWdeg、BC-P/DHP-P/DomWdeg-P 和 SHP 分发、种子和回退参数、可选 PaToH 构建及统计。工作树修改同步到 `pbmc-mod/core/`。新增策略当前在参数解析阶段限制为 exact MC 且关闭 d-DNNF；默认 Legacy 继续支持原有模式。

历史权重在 `HeuristicEngine` 中按稳定行版本保存，view 取得其快照。原生传播冲突按 solver ID 映射增权，真实 RPR 冲突携带两条前提行增权；BICP 探测不更新历史。学习约束无法映射时记录 unmapped。第一版 BC 使用 Brandes 累积方式和 long double；BC 工作量、DHP 输入规模/非零项预算分别受内部 200 万上限约束。

已加入 `heuristic_unit` 与 `heuristic_exact_mc` 测试。后者使用 18 个已有合法小实例、40 个固定种子随机实例和 1 个确保 P 队列复用的环形实例，在化简关闭、bypass 且关闭回跳、residual 且开启回跳三种设置下逐策略对照穷举结果；启用 PaToH 时共 1947 次计数检查，关闭时共 1416 次。另有参数拒绝测试。测试命令及使用方式见根目录 README 第 13 节。

P 状态使用不可变候选顺序和按访问复制的游标。`Component` 保存输入及选择后的状态，`pushDecision` 保存后代快照，`splitComponent` 给每个子组件复制这份快照。后代只修改自己的游标，`changeBranch` 无需修改父快照即可恢复第二值分支；回跳丢弃离开的组件和决策，保留祖先决策的快照，并在选择时按当前 eligible 集合过滤。单元测试实际经过双组件搜索、双值分支和回跳，端到端测试还检查每个 P 策略确实产生队列命中。

SHP 在首次根分解前建立一次静态顺序，保留全根行顶点并按队列广度展开；根赋值和已满足行在构图前过滤。分支游标复用上述组件与决策快照生命周期，回跳不重建根顺序。根构建累计扫描预算为 200 万，资源或后端失败的叶子按稳定 ID 排序追加；统计记录回退叶子数。单元测试覆盖根割集前缀、完整变量排列、根只初始化一次、搜索中不再分区、双分支/分解/回跳、预算回退和跨实例重置。其他计数模式的开放与大规模性能比较仍为后续工作。

## 1 源码入口和实际行为

| 阅读入口 | 迁移时关注的内容 |
| --- | --- |
| `AAAI_EDPLLSim/src/heuristic.h` | 10 种枚举模式；`BH_HP` 对应 DHP，`BH_HP_P` 对应 DHP-P |
| `AAAI_EDPLLSim/src/heuristic.cc` | 策略分发、BC、Wdeg、Dom/Wdeg、PaToH 构图、P 队列、SHP |
| `AAAI_EDPLLSim/src/linear_constraint.cc` | `initPID`、`domWdeg_Heur`、`select`、`getRange`、分解继承和冲突增权 |
| `AAAI_EDPLLSim/src/solver.cc` | 根初始化、化简、缓存、分解、选变量，以及 `tlc = lc` 的分支复制 |
| `core/Counter.cc` | `PBcounter::count_main` 中传播、化简、分解、SAT 子组件处理后的选变量调用 |
| `core/ComponentManager.cc` | 两个 `pickBranchVar` 重载；`effectiveRow`、`searchComponent`、组件创建 |
| `core/Component.h` | `Component`、`Decision<T_data>`、`ComponentManager<T_data>` 的声明均在此文件 |
| `core/simplify.h`、`core/pbconstraint.h` | 残余覆盖层、撤销、行版本、来源和等式组身份 |
| `core/Config.cc`、`CMakeLists.txt` | 参数解析和构建接入 |

注意：仓库没有单独的 `core/ComponentManager.h`，修改声明应落在 `core/Component.h`。

### 1.1 启发式对照

| EDPLLSim ID | 名称 | 源码实际选择规则 | PBMC 迁移阶段 |
| --- | --- | --- | --- |
| 1 | DHP / `BH_HP` | 当前问题重新二分约束集合，选择按局部变量索引扫描得到的第一个跨分区变量 | 第一阶段 |
| 2 | DHP-P / `BH_HP_P` | 先消费继承队列；无有效候选才重分区；割集按 Dom/Wdeg、PID 排序 | 第二阶段 |
| 3 | SHP / `BH_dTreeHP` | 根问题建立静态顺序，局部游标扫描顺序；构造过程采用队列广度展开 | 第三阶段 |
| 4 | BC | 变量共现图上的介数中心性，选择最大者 | 第一阶段 |
| 5 | BC-P | 先消费继承队列，否则保存最大 BC 的全部并列者，按 Dom/Wdeg 排序 | 第二阶段 |
| 6 | Dom/Wdeg | 域大小除以动态加权度，取最小 | 第一阶段 |
| 7 | Dom/Wdeg-P | 保存最小比值的并列者，按域大小、局部索引排序，再跨子问题复用 | 第二阶段 |
| 8 | Dom | 最小域；并列取当前局部索引最小者 | 第一阶段 |
| 9 | Wdeg | 最大动态加权度；仅累加残余支持大小大于 1 的约束 | 第一阶段 |
| 10 | Random | `rand() % n` | 第一阶段 |

默认模式是 DHP-P。非 P 模式也可能需要历史状态：Wdeg、Dom/Wdeg 使用跨分支持续累加的约束权重。不能用“非 P”作为关闭所有全局历史的条件。

### 1.2 P 的源码含义

在本实现里，P 的关键机制是复用候选列表 `lc.kbest`：

1. `findCID` 建立当前 `PID -> 局部索引` 映射，依次丢弃已不在当前问题中的队列项。
2. 找到有效项便立即选择，不重新评分。
3. 队列耗尽后才重算割集或最高/最低分候选。
4. 当前候选以局部索引排序，剩余项转换为稳定 PID 保存。
5. `tlc = lc` 使不同赋值分支各自获得一份队列；`decompose()` 也给各子组件复制队列和 `dtree_pos`。

P 后缀与 PBMC 的投影计数 PMC 是两个独立概念。DHP-P 可以用于普通 MC；DHP 也可以在经过验证后用于 PMC。

## 2 PBMC 中应保持的边界

新的启发式只返回变量。相位、`decide()`、权重乘积、d-DNNF 节点、模型数累积、回跳与缓存写入继续由现有流程负责。

接入位置是 `count_main()` 的 `cmpmgr.pickBranchVar(activity, exscore)` 附近，此时当前组件已经经过传播、可选递归化简和分解，无投影变量的组件也已由 SAT 流程处理。不要把 PaToH 或 BC 插入传播循环，也不要以启发式失败作为 UNSAT 依据。

第一阶段保留原 `-vs=0/1` 行为作为 `legacy`，新增单独的 `-heuristic` 参数选择迁移策略。默认 `legacy`，因此可以直接比较迁移前后的性能和正确性。

`ComponentManager` 持有实例级 `HeuristicEngine`，负责调用算法和组织组件视图；`PBcounter` 把真实赋值及原生冲突事件交给它。算法实现使用普通非模板类，避免将大量定义放入 `Counter<T_data>` 或组件模板头文件。

## 3 统一残余问题视图

### 3.1 变量身份

统一以 PBMC 组件使用的 **0 基变量编号**存储候选、返回值和 P 队列。它在当前求解实例的预处理、重编号完成后稳定，起到 EDPLLSim PID 的作用。

RoundingSat 的变量是 1 基：访问 `phase`、`Pos` 或构造求解器文字前应显式转换为 `v + 1`。输入 OPB 编号、组件局部下标、0 基稳定编号、1 基求解器编号必须分清。不要将超图局部 net 编号直接作为求解器变量返回。

视图包含两套变量集合：

- `variables`：当前组件全部未赋值变量，用于构图，包括 PMC 下的非投影变量。
- `eligible`：允许当前计数层决定的变量；MC 下是全部，PMC 下沿用 `isPVar` 限制。

图结构应包含非投影变量，最终选择才过滤。割集中没有 eligible 变量时走回退；不能为了取割集而在 PMC 计数层随意决定非投影变量。

### 3.2 读取有效约束

新增 `ComponentManager::buildHeuristicView(assigns)`，复用现有私有 `effectiveRow()`，不要直接遍历求解器约束分配器或只读导入时的约束副本。

逐行执行：

1. 遍历当前组件的 ClID，通过 `effectiveRow()` 取得覆盖层生效后的内容。`active=false` 的行跳过。
2. 按真实赋值计算残余右端 `gap = rhs - sum(已为真文字的系数)`；只收集未赋值变量。
3. `gap <= 0` 的已满足行跳过。正系数规范表示下，剩余系数和小于 gap 意味着搜索流程尚未处理冲突，应报状态错误，不能继续构图。
4. 支持去重、排序，确认所有未赋值支持都属于当前组件。如果存在外部未赋值变量，说明组件或视图不一致，不能静默裁掉后当作完整行。
5. 保留支持大小为 1 的活跃行供视图审计；Wdeg 计算显式忽略它。常量行不进入图；其真假应已在传播/化简中处理。

`rowOccurrences()` 是冻结的导入关联表，只能辅助定位，仍须检查覆盖层、真实赋值和组件范围。当前 `effectiveRow()` 在 LEGACY 缓存模式下拒绝覆盖层，迁移时应遵循已有缓存模式约束。

第一版每次决策重新构造视图，以免残余状态缓存失效造成偏差。以后如缓存视图，需要同时识别组件生命周期、赋值状态、覆盖层修订和撤销，不能只按 decision level 或可复用的组件缓存 ID 索引。

### 3.3 等式和学习约束政策

第一版使用 PBMC 现有活动行表示：等式上下界分别作为两行处理。BC 的简单图邻接去重后不会因相同支持重复加边，但 DHP 的约束顶点数和 Wdeg 会受到双侧表示影响。

这与 EDPLLSim 输入表示之间可能存在搜索顺序差异，性能报告须写明。后续可以增加“按等式组折叠结构行”的实验选项，但必须单独定义两侧支持不同时的处理和历史权重，不能悄悄混入基线。

结构视图使用组件管理器维护的原始/有效约束，不额外把全部 learned 约束纳入图。学习约束可以跨组件，直接纳入会改变分解语义。历史增权也不要拿求解器 activity 代替约束失败次数。

## 4 heuristic.h 和 heuristic.cc 的职责及接口草案

新文件建议使用 `GPMC` 命名空间和 `PBMC_HEURISTIC_H` 头文件保护，避免与 EDPLLSim 的通用头文件名、静态对象冲突。

以下展示接口形状，尚未包含完整配置、统计和实现。权重先通过 view 提供，以便结构算法与冲突来源解耦。

```cpp
// core/heuristic.h
#ifndef PBMC_HEURISTIC_H
#define PBMC_HEURISTIC_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>
#include <gmpxx.h>
#include "core/SolverTypes.h"
#include "core/pbconstraint.h"

namespace GPMC {

enum class BranchHeuristic : std::uint8_t {
    Legacy, DHP, DHP_P, SHP, BC, BC_P,
    DomWdeg, DomWdeg_P, Dom, Wdeg, Random
};

struct HeuristicRow {
    RowVersionID version = NO_ROW_VERSION;
    SourceRowID source = 0;
    std::vector<Glucose::Var> support; // stable zero-based IDs
    mpz_class failure_weight = 1;
};

struct HeuristicView {
    std::vector<Glucose::Var> variables; // sorted; all active variables
    std::vector<Glucose::Var> eligible;  // sorted decision candidates
    std::vector<HeuristicRow> rows;
};

struct HeuristicPathState {
    std::shared_ptr<const std::vector<Glucose::Var>> pending;
    std::size_t next = 0;
    std::size_t shp_next = 0;
};

enum class HeuristicStatus : std::uint8_t {
    Selected, EmptyCandidates, EmptyCut, Budget, BackendFailure
};

struct HeuristicChoice {
    Glucose::Var variable = var_Undef; // SolverTypes.h defines a macro
    HeuristicStatus status = HeuristicStatus::EmptyCandidates;
    HeuristicPathState child_state;
};

class HeuristicEngine {
public:
    explicit HeuristicEngine(BranchHeuristic kind, std::uint32_t seed);
    void reset(); // new instance; also reset random and SHP state
    HeuristicChoice select(const HeuristicView& view,
                           const HeuristicPathState& inherited);
    void initializeRootOrder(const HeuristicView& root); // SHP only

private:
    BranchHeuristic kind_;
    std::uint32_t seed_;
    std::mt19937 random_;
    std::vector<Glucose::Var> root_order_;
    // private helpers in heuristic.cc; no PaToH types in this header
};
}
#endif
```

`heuristic.cc` 内按以下层次组织辅助函数即可，第一版不必构建动态插件框架：

- 统一支持检查、稳定编号与紧凑图下标映射。
- `computeWeightedDegrees`：Wdeg、Dom/Wdeg 和 P 模式排序共用。
- `buildPrimalGraph`、BC 评分。
- `buildDualHypergraph`、PaToH 封装、割集提取。
- P 候选消费与排序；SHP 根顺序建立。
- `select` 的枚举分发及统计。

`select` 接收 const 输入状态，返回用于后代的状态。算法不能持有 `Component*`、`rs::Constr&` 或覆盖层的临时引用。候选为空和后端失败必须区分；只要计数层仍有合法候选，后者可交给外层 legacy 回退。

`ComponentManager::pickBranchVar` 的 PB 重载增加赋值参数，构造 view 后调用 engine，并验证返回变量未赋值、在当前组件中且 eligible。Legacy 分支直接沿用原代码；新增算法不自动叠加 `exscore`、activity 或 TD 分数。

## 5 第一阶段 非 P 模式

实施顺序建议为接口与 Legacy → Dom/Random → BC → DHP → Wdeg/DomWdeg。最后两项需要额外打通冲突归因，不应以“权重全部为 1”的静态版本冒充完整迁移。

### 5.1 Dom 和 Random

EDPLLSim 的域大小是 `upper - lower + 1`。PBMC 中待决定变量的域均为 `{0,1}`，所以 Dom 退化为 eligible 中最小稳定 ID。它适合验证接口和映射，也可作为复现 EDPLLSim 回退行为的选择。

Random 使用 engine 私有 `mt19937` 和均匀分布，从 eligible 中取变量。给定种子和相同调用顺序可复现。它与原 `rand()%n` 的具体随机序列不同，属于明确的工程调整。

### 5.2 BC

每个残余行的支持形成一个无向团；边去重、无自环，符号和系数大小不参与中心性评分。

源码通过全源 BFS 保存距离和最短路数量，再计算经过各变量的最短路比例；其三重评分循环约为 O(n³)，并保存 O(n²) 数组。建议先用小图对照源码公式确认定义，再以稀疏邻接表和 Brandes 累积方式实现同一排序指标。无向图按有序端点计数与除以 2 的标准分数相差公共因子，不改变排序，但测试和日志应统一定义。

必须处理两个源码边界：非 P BC 初始化 `mx=0,id=-1`，所有分数为零时始终保留 `id=-1`，由 `Solver::count` 回退到 Dom；源码还断言图连通。PBMC 实现建议零分时直接取最小 eligible ID，并对不连通点对贡献记零。此修正应在测试中明确，不能把 `-1` 传给 `mkLit`。

大图构团可能产生平方级边数，需要边数、遍历工作量和内存预算。预算耗尽返回 Budget，由外层选择合法回退；不得拿未完成的分数假装完整 BC。

### 5.3 DHP 和 PaToH

复用源码的**对偶超图**方向：

```text
残余约束 r0, r1, ...  -> PaToH cells / vertices
残余变量 x0, x1, ...  -> PaToH nets / hyperedges
变量 x 出现在哪些行  -> x 对应的 pins
约束被分到不同部分且都含 x -> x 属于变量割集
```

与源码一致设置 `c=行数`、`n=变量数`、`nconst=1`、`_k=2`、`PATOH_CONPART`，cell weight 和 net weight 均为 1。Wdeg 历史权重不作为 PaToH 权重。

`xpins` 长度为 `n+1`，`pins` 为按变量组织的约束局部下标，`partvec` 长度为 `c`。先对行支持建立倒排表即可 O(nnz+n+m) 构建，避免复制 EDPLLSim 对稠密矩阵的反复扫描。

非 P DHP 每次都重新分区；返回按 view 稳定 ID 顺序扫描的第一个 eligible 割集变量。空割、少于两个有效行、无 pins、超出 PaToH int 下标范围等条件由包装层处理并返回明确状态。选择 legacy 回退是 PBMC 的工程政策；若做严格行为对照，可切换为 Dom 回退，对应 EDPLLSim `id<0 -> lc.select()`。

PaToH 的初始化、分配、分区返回码全部检查，成功进入分配后确保所有退出路径释放库状态；C++ 数组改用 vector。后端若进程级终止则无法通过普通返回码回退，应通过前置校验减少非法输入。未验证重入性前串行使用 PaToH。

### 5.4 Wdeg 和 Dom/Wdeg

定义当前有效残余行权重初始为 1，失败后增加：

```text
wdeg(v) = sum(weight(r) : v in support(r), |support(r)| > 1)
Wdeg    = argmax wdeg(v)
DomWdeg = argmin domain_size(v) / wdeg(v)
```

只在 eligible 中选择。Wdeg 全为零时请求回退。Dom/Wdeg 对零分母按正无穷处理，全为零时请求回退。域为 2 时，比值排序与 Wdeg 降序一致；第一版可直接比较整数加权度，避免浮点除法。将来若支持不同域，使用交叉乘法比较有理数。

权重以稳定行身份索引，由组件管理器或其专用历史对象持有，实例间清空、回溯时不撤销。当前 PBMC 的覆盖层沿用 `RowVersionID`，因此可先用 version 作为 key；不要用会因 GC 改变的 CRef 或数组位置作 key。将来真正创建新行版本时，须单独定义从父行继承历史的规则。等式上下界在基线中各有权重。

EDPLLSim 的增权发生在 RIR 行矛盾、SB 空域、规范化矛盾、相反方向行界限矛盾等位置；部分 LP 不可行路径会对所有当前行增权。因此仅复制 `select_by_wdeg` 函数还没有迁移完整算法。

PBMC 建议分两类事件接入：

1. 原生传播直接得到冲突行时，在转为 expanded 冲突对象前，通过 solver ID 映射至稳定 version，增权一次。
2. 递归化简提交真实 CONFLICT 时，扩展其结果携带可归因的行版本集合。探测过程中可用于删除某个值的局部失败，不自动当作整个真实节点冲突重复增权。

去重的单位是一次逻辑失败事件，不是 analyze 调用次数。学习约束冲突若不能可靠映射到基础行，第一版记录 unmapped 并跳过；不要按相同下标猜测。采用此政策的 PBMC 冲突序列与 EDPLLSim 不会完全一致，应在实验中说明。仅常量权重版本可用于接口调试，但命名和统计应标为 static。

## 6 第二阶段 P 模式

### 6.1 候选生成及稳定排序

| 模式 | 队列耗尽后生成的候选 | 排序 |
| --- | --- | --- |
| DHP-P | 本次全部 eligible 割集变量 | Dom/Wdeg 升序，再稳定变量 ID 升序 |
| BC-P | eligible 中 BC 最大值的所有并列者 | Dom/Wdeg 升序，再稳定变量 ID 升序 |
| Dom/Wdeg-P | eligible 中最小比值的所有并列者 | 域大小升序，再稳定变量 ID 升序 |

BC-P 源码对第二排序键没有显式规定；新增 ID 键用于确定性。Dom/Wdeg-P 源码最终以局部索引打破并列；PBMC 统一用稳定 ID。BC 并列默认沿用源码精确相等语义；如以后引入容差，应作为独立政策和测试项。

P 模式消费候选时只检查“当前组件内、未赋值、eligible”。不要求它仍是当前图上的割点或最高分变量，这正是源码的跨子问题复用语义。每次重新验证最优性或每次化简强制清空队列，会成为另一种策略。

### 6.2 分支状态生命周期

推荐使用“不可变候选 vector + 局部游标”。只共享只读 vector，游标按分支复制。不能让两个子组件共享一个可变 queue。

将状态挂在组件的搜索访问上下文，并在 `Decision<T_data>` 保存此次选变量后的 `child_state`，供两个值分支分别继承。具体接线如下：

1. 当前组件 C 的输入状态为 S。`select(view,S)` 返回变量 x 和后代状态 S′；S 不被算法修改。
2. `decide(x)`、`pushDecision` 时，把 S′ 保存到新 Decision 的“后代初始状态”字段。
3. 在该 Decision 下分解出 A、B 时，各自复制 S′，分别跳过不属于自己的变量。子组件只修改自己的游标。
4. 第一值分支搜索结束、`changeBranch()` 转第二值分支时，重新从保存的 S′ 初始化后代；不能沿用第一值分支消费后的游标。
5. `popDecision`、组件销毁和非顺序回跳同步丢弃离开的状态。回跳后若无法证明状态仍属于保留的搜索访问，清空该访问的队列并重算，确保候选合法。
6. 组件缓存命中直接使用计数结果，不恢复旧访问的候选队列。启发式状态不进入模型计数缓存 key，也不随缓存结果持久化。

状态继承需接入 `splitComponent()` 中新建组件的位置、`pushDecision()`、`changeBranch()`、`popDecision()` 与 `ComponentManager::backjumpTo()`；只改正常递归路径会漏掉 PBMC 的冲突回跳。

一个必须通过的测试：父选出 x 后保存 `[a,b,c]`；第一值分支的两个组件分别包含 `{a,c}` 和 `{b}`，前者消费 a 后，后者仍能选择 b；切换 x 的第二值分支后仍从 `[a,b,c]` 开始，各自按当前成员过滤。这个测试同时检查兄弟组件和相反赋值分支的状态独立性。

覆盖层撤销后重建 view；历史权重保留。P 队列只保留 ID，不保留旧行指针或 BC 数组，因此无需随行内容逐项恢复。应在日志中区分继承命中、跳过失效变量和重算次数。

## 7 第三阶段 SHP 和后续新启发式

SHP 单独迁移：在根残余视图上构建静态顺序，存于 engine；每个分支保存自己的扫描位置。EDPLLSim 在首次 simplify 前调用 `init_dtree_root`，而 PBMC 建议在根传播/化简稳定后初始化，实验中应明确此时点差异。

源码 `build_dtree_rec` 实际用队列处理切分结果，顺序为割集先出、左右子问题广度展开；函数名中的 rec 不代表深度优先。其子调用仍以根矩阵全部 m 行为 cells，只限制变量集合。若改成只使用诱导子问题的活动行，应另标为改进版，不能声称与源码顺序相同。

为后续新策略保留能力说明：是否需要行支持、动态权重、P 状态、根顺序或外部后端。增加新策略原则上只需枚举/解析、`heuristic.cc` 实现、能力说明和测试。需要新统计数据时再扩展 view；只有确实需要新搜索事件时才增加 Counter 钩子。以后若策略数量和状态种类明显增加，再考虑抽象策略类或注册表。

## 8 DHP 依赖复用和构建

当前可复用的文件是 `AAAI_EDPLLSim/src/patoh.h` 与 `AAAI_EDPLLSim/lib/libpatoh.a`，并非名为 DHP 的独立库。归档中的目标文件为 ELF x86-64；其他平台需要兼容的 PaToH 构建。

建议增加 `PBMC_USE_PATOH` CMake 开关和 `PBMC_PATOH_ROOT` 路径参数。开发初期可从上述本地路径发现头文件和静态库；后续整理至独立依赖目录，避免最终 PBMC 运行依赖 EDPLLSim 的源码目录结构。`heuristic.cc` 使用宏隔离 PaToH 包含和调用。

将 `core/heuristic.cc` 加入 `pbmc` 源文件列表；静态库依赖通过 target link interface 传给最终可执行程序。PaToH 头文件只需 PRIVATE include，公开的 `heuristic.h` 不暴露后端类型。检查该归档实际未解析符号后再补系统链接库，不必把 EDPLLSim Makefile 的 `-lglpk`、`-lgmp` 等整组复制过来。DHP 本身不调用 GLPK。

显式选择 DHP、DHP-P、SHP 但构建未启用 PaToH 时，在启动参数校验时报错；已启用后运行中遇到空割或预算等情况才执行回退。不要悄悄把用户要求的 DHP 整场实验替换成 Legacy。

如果未来将第三方归档复制进发布包，应一并确认其来源及随包许可材料，当前看到的头文件和归档本身不足以判定分发条件。

本仓库 `setup-complete-code.sh` 会将 `pbmc-mod/.` 复制到工作树。实施时同步维护新增的 `pbmc-mod/core/heuristic.h/.cc` 和涉及的覆盖文件，避免重新组装后丢失迁移成果；构建入口按仓库现有 CMake/Make 流程接入。

## 9 参数和观测建议

建议新增以下接口，均为待实现参数：

```text
-heuristic=legacy|dom|random|bc|dhp|wdeg|domwdeg|bc-p|dhp-p|domwdeg-p|shp
-heuristic-seed=<integer>
-heuristic-fallback=legacy|dom
```

默认保持 legacy；新增策略下 `-vs` 仅影响显式配置的 legacy 回退。新策略是否构建原有 TD 仍由既有 `-td` 设置控制；比较性能时分别报告或统一关闭 TD，避免把无用 TD 初始化时间算成算法本身的成本。

预算可以先作为内部配置，稳定后再公开。记录总选择次数、视图构建时间、算法时间、后端调用数、空割/预算/失败回退数、P 命中数、丢弃候选数、权重更新数和 unmapped 冲突数。随机种子也应传递到 PaToH 参数，并记录后端版本/归档信息；相同种子不能保证不同平台后端逐项相同。

## 10 验证和验收

### 10.1 结构和选择测试

| 场景 | 验证目标 |
| --- | --- |
| 非连续稳定 ID、含非投影变量 | 超图/局部图下标正确映射；返回值一定 eligible |
| 满足行、赋值文字、删除行和收缩行 | view 与 effectiveRow 和当前 trail 一致 |
| 路径、星形、团、两节点、孤立点、不连通图 | BC 得分和并列规则；零分返回合法变量 |
| 人工给定约束分区 | 不依赖 PaToH 随机输出，准确验证跨分区变量提取 |
| 真实 PaToH 小图 | CSR 输入合法，结果分区可据此核验割集 |
| 单变量支持和零加权度 | Wdeg 忽略 unary，零分母政策生效 |
| 给指定行增权及回溯 | 选择变化符合定义；历史权重不撤销 |
| 同种子重复运行、多实例连续求解 | Random 可复现；根顺序和历史不串实例 |
| PaToH 关闭、空割、预算耗尽 | 参数错误和运行回退分开处理 |

BC 对照时可用一个直接实现源码公式的小图参考器，但应单独列出零分和不连通修正，避免把源码断言当作测试预期。

### 10.2 搜索状态测试

必须覆盖 P 队列分支复制、兄弟组件独立消费、第二分支重置、传播删除候选、组件缓存命中、覆盖层改写和撤销、冲突回跳，以及 SHP 游标恢复。即使计数最终一样，错误共享队列仍会破坏 P 迁移语义，不能只靠总模型数测试判定通过。

### 10.3 端到端正确性和性能

对小规模 OPB 穷举比较模型数，并对每种启发式运行：递归化简开/关、适用的缓存模式、回跳开/关、SAT/UNSAT、等式、负文字、大系数、自由变量。以枚举结果作为独立正确性依据，Legacy 作为额外回归参照。

先通过 exact MC；开放到 WMC/PMC/WPMC 前分别核对加权计数、投影候选限制和固定非投影 SAT 流程。需要支持 d-DNNF 时再检查编译结果和计数一致性。启发式不会主动修改这些流程，但分支顺序变化可能暴露已有假设，因此不能用 MC 通过代替全部模式验收。

性能实验统一输入、时间限制、构建设置、种子、TD 和化简设置，报告 solved 数、超时、决策数、组件分解和缓存命中，以及构图/评分/PaToH 时间。EDPLLSim 与 PBMC 表示和推理流程不同，优先验证图与评分语义，不要求二者完整搜索轨迹相同。

## 11 实施交付顺序

1. 新建 `heuristic.h/.cc`，接入 Legacy、残余视图、ID 检查和配置，验证默认行为回归。
2. 实现 Dom、Random、BC，完成图参考测试和 exact MC 对照。
3. 复用 PaToH，完成 DHP、后端关闭构建和回退测试。
4. 打通稳定行权重及冲突归因，交付完整非 P Wdeg、Dom/Wdeg。
5. 加入不可变候选列表、分支游标及搜索生命周期接线，依次交付 DHP-P、BC-P、Dom/Wdeg-P。
6. 交付 SHP；对新的启发式按能力扩展接口，并逐项开放其他计数模式。

每一步同时维护工作树与 `pbmc-mod` 覆盖文件。阶段交付须包含源码、针对该阶段的验证结果、已启用模式和行为差异说明。
