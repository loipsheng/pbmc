# PBMC entry 懒淘汰与等式、排序复核（2026-12-15）

> 当前接口更新（2026-12-16）：已删除 `-cs`、`-simp-cache`、旧缓存及模式切换。本文的旧参数和测量仅作为历史记录；当前只有残余内容缓存，`-cache-max-cells=0` 关闭，默认20。参见[项目 README](../../README.md)。

> 配置语义更新（2026-12-16）：当前 `-cache-max-cells` 默认20，0表示关闭缓存。本文记录旧版0=不限的历史行为；当前实现与验证见[最新审查报告](cache_design_audit_20261216_CN.md)。

## 本轮实现的 entry 懒淘汰

默认 `-cache-max-age-inserts=51200`，同 EDPLLSim 的默认年龄。`0` 在 PBMC 中明确表示关闭 entry 年龄淘汰；这与 EDPLLSim 当前 `0` 仍保留零阈值 lazy expiry 的特殊语义不同。legacy 和 residual 均支持，bypass 不执行。

年龄基于实际成功存入的 entry 序号：创建 pending/traversal entry、准入拒绝、查询及 hit 都不推进序号；hit 不刷新 entry 的年龄。判断条件为 `current_sequence - stored_sequence > max_age`，等于阈值时还不算过期。root 和 component_stack_id 非零的活跃 entry 不参与年龄回收，尚未存入计数的快照也不参与。

桶内维持 oldest → newest 顺序，查询从 newest 向 oldest 遍历。先比较完整 key，再检查年龄，因此遇到一个老的精确匹配项时仍可命中；遇到非匹配的可回收过期项，则清理当前桶更老的一段并返回 miss。插入时先为即将存储的 key 持有模板引用，再清理目标桶的过期项，最后发布新 entry 并推进序号。

每次只查看当前桶，不为年龄清理扫描整张哈希表。原有内存压力下的全局半数清理仍然存在；这里迁移的是 EDPLLSim 的按桶年龄懒淘汰，没有将其全局 entry-count 清理策略一并替换进来。

旧的 swap-and-pop 会破坏桶的年龄顺序，本轮改为保序 erase。桶仍是 vector，单项删除及维护后代树并非 O(1)，不能宣称整体复制了 EDPLLSim 的双向链表复杂度。按桶懒清理、全局容量清理和显式清空都在一批删除后统一回收模板；仍被新 entry 或其他 entry 引用的模板不会被回收。entry/free-slot/bucket/template 的增量内存账本继续维护。

插入序号和原有 creation_time 分离：后者仍用于 PBMC 原来的内存压力淘汰。重复对同一个 entry 存值被拒绝；它既不重复挂桶，也不续龄。uint64_t 插入序号耗尽时显式报错，不静默回绕。

输出 `Cache age inserts` 表示当前配置，`Cache lazy evict` 是按年龄实际删除数；`Cache reduce` 仍统计内存压力批量清理次数，两者不混为一项。

## N*M 配置已经存在

上一轮已实现并测试：

```bash
-cache-max-cells=20
```

只允许 component.nVars()*component.nlongCls() <= 20 的分量构键、查询和存计数，默认 0 不限制。该选项与年龄阈值、内存软预算相互独立；未准入的搜索管理记录仍保留供回跳和污染清理使用。等式拆出的两条内部行分别计入 M。

## 等式拆分后为什么还有 EqGroup

数学上 `L=b` 等价于 `L>=b` 和 `L<=b`；转换成正系数文字形式后，两侧都是 RoundingSat 可处理的不等式。`PBcounter::addEq()` 确实调用 invert() 构造反方向，再分别 addDir()，并且 row.content.equals=false。

但同一个函数还明确创建 EqGroup、LOWER/UPPER 和两个 RowVersionID；`addRows()` 会调用它。现有 CS/GCD/Cardinality/SC/RPR 等递归简化及 SimpRows::setGroup()/undo 利用这套关联同步发布两侧变更。SimpRows::set() 甚至会拒绝对其中一侧按普通行单独发布。因此“传播层没有 equals 算子”与“上层已经移除等式契约”是两件事。

缓存从数学上只保存两条完整不等式也足以确定模型集合，并不天然需要额外的等式标签。但当前实现保留原子双侧记录，与既有分组快照和测试契约一致；本轮没有仅因底层拆分就删除上层元数据或成对更新检查。若输入本身全部为普通不等式，则 groups_ 为空，自然只走普通记录路径。

## EDPLLSim 在简化后确实会排序

`AAAI_EDPLLSim-main/src/linear_constraint.cc`：

- read() 两个入口：第 187/212 行直接 sort(matrix)。
- simplify()：第 400 行 `if (ctag) sortMatrix()`；SC、变量消去和若干冗余删除改变矩阵时会置位 ctag。
- sortMatrix()：第 1220 行起，按 matrix[a] < matrix[b] 排完整行，并在启用 global state 时同步 mPID。

此前“只在读入时排序”的聊天表述不完整，现已补正上一份报告。

PBMC 对应需要分别维护：每行的系数/文字规范顺序，以及缓存记录的顺序。前者由 contentOf()、sortDescendingCoeff() 及相关 RoundingSat 规范化流程维护；后者由 compactKey() 在每次构键时按当前内容模板的数值 ID 重新整理。CS/SC 修改 overlay 后，下次构键读取当前真实内容并重新建立这一顺序，不依赖旧 ClID 恰好有序。

因此，不需要为了缓存在每次 CS/SC 后整体重排 solver 的约束数组。它会牵涉 ClID、RowVersion、occurrence 和等式绑定；EDPLLSim 的动态 dense matrix 与 PBMC 的冻结公式＋overlay 数据结构不同。

## 验证

Release + GLPK 构建完成，完整 CTest **53/53 通过**。新增真实 hash-bucket 碰撞的单元测试，分别覆盖查询清理和插入清理，核对老 entry 先判等命中、hit 不续龄、pending 不推进插入序号、active 保护、root 保留、过期段删除、模板引用释放和增量内存账本。已有准入单元测试增加“拒绝存入不推进年龄”检查。

Gate 2E 的固定/随机枚举 oracle 对照继续通过，并增加 tiny-age=1 的 legacy/residual 准入组合；对 30 个随机可满足实例开启全部简化，检查 max-cells=0/1/20 与 age=0/1 的精确计数一致。

补充两个图实例，各运行 legacy/residual、age=0/1/51200、max-cells=0/20、cs=1/4 的全组合，共 **48/48 完成**，解数分别始终为 11414 和 2738880。age=1 时两种缓存均实际发生懒淘汰，age=0 的所有懒淘汰计数为 0。数据见 [压力检查 CSV](cache_lazy_20261215_stress.csv)。这是正确性压力验证，不作为速度或内存收益的结论。

WMC/PMC/WPMC 基础示例及图实例的 legacy d-DNNF 路径，也验证了 age=0/1 结果一致。缓存实现及 reference-key-test 两个编译单元的 ASan/UBSan 检查通过，链接其余 Release 库；当前 ptrace 环境不支持 LeakSanitizer，已关闭泄漏扫描，不宣称全程序插桩或泄漏检测通过。

```bash
cmake --build build-reviewer-lp -j2
ctest --test-dir build-reviewer-lp --output-on-failure -j2
build-reviewer-lp/pbmc -cache-max-cells=20 -cache-max-age-inserts=51200 input.opb
```

实现入口：[缓存年龄与查询清理](../../src/core/ComponentCache.cc#L643)、[插入及桶顺序维护](../../src/core/Component.h#L1442)、[配置](../../src/core/Config.cc#L34)。等式契约：[addEq](../../src/core/Counter.cc#L309)、[成对更新](../../src/core/simplify.cc#L513)。简化后排序：[EDPLLSim simplify](../../AAAI_EDPLLSim-main/src/linear_constraint.cc#L399)、[sortMatrix](../../AAAI_EDPLLSim-main/src/linear_constraint.cc#L1220)。
