# 基础简化框架与主算法复核（2026-12-16）

本轮按用户最终定义实施：BRS（原生传播及基础 RIR）固定前置；CS+GCD 共用消融；Cardinality 独立。保留工作区中此前的脏行、SC 行任务和其他优化。对照本地两份 EDPLLSim 的主算法及返回代码，不以文档中的建议替代用户要求。

## 1. 调度与职责

```text
原生 PB 传播到不动点
  ├─ 冲突 → 分支计数 0；有合法学习约束时按计数边界回跳
  └─ BRS：基础 RIR，清理当前赋值下已满足的有效行
       ├─ 已无开放行 → solved → 统计自由变量，不执行后续技术
       └─ BICP → SB-LP → CS+GCD → Cardinality → SC → SC-LP
                    → RPR → RSR → RUP → RIR-LP
            ├─ 有进展 → 返回主循环，重新传播和简化
            ├─ 精确证明冲突 → 当前分支计数 0，顺序回溯
            └─ 无进展 → 分解；不可继续分解时枚举变量
```

BRS 是基础阶段的名称，不再是一项可关闭的增强技术。`runPropagationWithoutLearnt()` 已通过传播队列处理新推论，直到队列为空；不另写第二套传播器。`brs()` 是其中的行清理部分。固定变量对剩余约束的代入由 residual 行视图处理，不要求物理删除原变量或原生约束。

正系数布尔文字行 `Σaᵢlᵢ ≥ d` 的当前 gap 为 `d - Σ(已为真项的系数)`。gap≤0 时整行已满足，这对应 EDPLLSim 基于变量域最小/最大活动值的基础 RIR。冲突和强制赋值由此前的原生传播处理。基础 RIR 与需要其他约束共同证明冗余的 RUP、RIR-LP 判据不同。

本轮 BRS 在一次调用中批量清理满足行，等式两侧仍按原子组事务发布。使用共享脏行记录，只重算赋值或内容变化后的满足状态。纯满足行删除不产生新赋值，可在同一轮继续执行后续阶段。`SimpResult::solved` 明确表示没有开放行；此时 `Counter` 不因 ROW_REMOVED 再重复一轮，而直接调用原有分量处理，计入自由变量。

默认缓存 auto 现在始终为 residual。显式 legacy 保持原有“结构改写只提案”的兼容策略，分量遍历仍排除满足行，求解完成的数学含义不变。

## 2. CS+GCD 与 Cardinality

CS+GCD 位于原系数约减阶段，顺序为先饱和、再公因子约减。两者共享一次 residual 构造、脏行过滤、等式配对和一次发布。例：`8x₁+4x₂+2x₃ ≥ 6`，CS 得到 `6x₁+4x₂+2x₃ ≥ 6`，GCD 随即得到 `3x₁+2x₂+x₃ ≥ 3`。不再为了 GCD 单独重走一轮框架。

两项的统计仍分别保留，以观察各变换发生多少次；它们没有独立消融状态。两项都改变同一行时，各自 commits 计数增加，但只提交一次物理行事务。

Cardinality 保持独立，并可在 CS+GCD 被关闭时完整运行。它可在私有副本上做识别所需的等价饱和，但只有最终识别为基数约束才发布；不会顺带发布一般的 CS 改写。此前一个“不是 Cardinality”的测试实际上在原生传播后可变为 OR，已换为真正不能转为 Cardinality 的实例；原有转换能力及消融独立性继续由其他用例覆盖。

| 编号 | 当前含义 |
|---:|---|
| 1 | BICP |
| 2 | SB-LP |
| 3 | CS+GCD，统一消融 |
| 4 | Cardinality |
| 5 | SC |
| 6 | SC-LP |
| 7 | RPR |
| 8 | RSR |
| 9 | RUP |
| 10 | RIR-LP |

编号按可选阶段的执行顺序连续排列，不保留旧编号别名。BRS 不占编号。所有可选技术关闭的命令为 `-ablation=1:2:3:4:5:6:7:8:9:10`。

## 3. 与 EDPLLSim 主算法的对应关系

检查文件：`AAAI_EDPLLSim-main/src/solver.cc`、`linear_constraint.cc`，以及 `AAAI_EDPLLSim/src` 中对应实现。两份参考的计数骨架一致：

| 语义 | EDPLLSim | PBMC |
|---|---|---|
| 冲突 | simplify 返回 0 | 原生冲突或精确组件冲突，关闭当前分支为 0 |
| 无有效约束 | simplify 返回 getSpace() | BRS 返回 solved，分量遍历将未赋值自由变量各乘 2 |
| 尚未求解 | simplify 返回 -1，再缓存/分解/枚举 | UNCHANGED 且非 solved，再分量缓存/分解/枚举 |
| 独立分量 | 递归返回数相乘 | Decision::increaseModels 对当前值分支的分量贡献相乘 |
| 枚举分支 | 各个域值递归计数相加 | 布尔两分支的 Decision::totalModels 相加 |
| 自由变量 | free_variable() 的域大小乘积 | splitComponent() 中孤立未赋值变量各乘 2 |
| 栈状态 | 复制 LinearConstraint，递归返回恢复 | trail/decision/component 栈和 overlay undo 恢复 |
| 缓存写入 | 完整子问题返回后写入 | 当前组件两值分支完成后写入 |

注意 `M=0` 指有效约束为空。PBMC 可能仍保留原始行，为真实 Reason 和冲突分析提供活对象；不能用 `constraints.empty()` 判断是否求解完毕。

当前 EDPLLSim 的 SB 是不动点循环，后面的 SC/RIR/RPR/RSR 主要按序执行，再以 -1 返回尚未求解；其整个 simplify() 没有包在全阶段不动点循环内。PBMC 的全阶段有进展即返回传播循环，保持更充分的全阶段不动点。这里参考返回语义，并未直接移植数值哨兵。

## 4. 冲突学习与回跳的审查结论

本轮代码检查及下述测试没有发现新的计数错误。需要保留的边界是：

1. `limlevel` 保护已枚举或已累积的分支。`ResolveWithoutLit()` 仅在真实断言层不低于该边界且满足跳跃条件时回跳，不能把 max(断言层, limlevel) 当成任意可挂接层。
2. 原生冲突分析失败时仍已证明当前分支 UNSAT；现有 fallback 将该分支计为零并顺序回溯，不重新进入相同冲突节点。
3. 回跳同时恢复原生 trail、简化 overlay 和组件栈，并清理未完成子问题的缓存污染。
4. 简化阶段的组件局部冲突没有原生冲突对象，不能伪造 Reason 或用它跳过尚未计数的分支；仍通过 closeBranch() 顺序关闭。
5. 当前原生冲突路径只在实际允许的非顺序回跳中挂接学习约束。分析成功但改为顺序回溯时，该候选不会被保留。这是学习强度的限制，不能宣称每次冲突均完成学习；本轮没有擅自更改这项策略。

因此“只比 EDPLLSim 多了冲突学习”可作高层直觉，不能作实现层面的完整描述。PBMC 是布尔域的迭代组件计数框架，传播方式、状态恢复、缓存表示和全阶段不动点调度也有差别。

## 5. 验证

新增 `tests/inprocessing/run_main_loop.py` 并加入 CTest。106 个实例包括原有回跳/分析 fallback、带守护变量的冲突子系统与独立 OR 分量、自由变量、空约束、固定赋值、恒真/矛盾，以及 96 个确定性随机带权有符号实例。

- 12 种 PBMC 配置覆盖 legacy/bypass/residual、无回跳/激进回跳、不同变量启发式和全部增强技术。
- **1,272 次独立穷举计数核对通过**；实例 SAT 76 个、UNSAT 30 个。累积覆盖实际回跳 5 次、分析 fallback 54 次。
- 同批实例精确转换为 `0≤x≤1` 的整数线性约束，并将等式拆为两侧。
- 从 `AAAI_EDPLLSim-main/src` 的本地对象链接 `/tmp/pbmc-edpllsim-main-reference`，关闭参考的两种可选 LP，分别禁用/启用组件缓存，**212 次 EDPLLSim/穷举/PBMC 结果一致**。此对照用于检验计数语义，不是同配置性能比较。
- 合并变换的单位测试确认 CS 与 GCD 同次生效、只提交一次行修改；另检查编号边界、独立 Cardinality、等式原子性、Reason、垃圾回收、回溯及 SC 待办任务。
- Release 完整 CTest：**55/55 通过**。
- Debug 开启 ASan/UBSan：8 项相关单位测试及另 312 次主循环穷举核对通过；这组检查设置 `ASAN_OPTIONS=detect_leaks=0`，不作为内存泄漏检查报告。

复现：

```bash
cmake --build build -j4
ctest --test-dir build --output-on-failure -j4
python3 tests/inprocessing/run_main_loop.py --solver build/PBCSim-stats \
  --reference /tmp/pbmc-edpllsim-main-reference
```

测试结果不是对全部输入的形式化正确性证明，也不代表真实大规模基准上的速度变化。
