# PBMC 缓存审查与优化（2026-12-15）

> 当前接口更新（2026-12-16）：已删除 `-cs`、`-simp-cache`、旧缓存及模式切换。本文的旧参数和测量仅作为历史记录；当前只有残余内容缓存，`-cache-max-cells=0` 关闭，默认20。参见[项目 README](../../README.md)。

后续实现更新见 [EDPLLSim/PBMC 逐项复核](cache_edpllsim_followup_20261215_CN.md)：该轮新增数值模板 ID 排序、同 LHS 最大 gap 合并、residual gap 饱和及可选 N*M 准入。本文下述实现与测量保留为当时版本记录。

## 审查结论

当前 residual cache 的数学身份和精确判等可以保留。SC 等简化之后读取真实残余系数、文字符号和 gap，等式保留上下侧及活跃标记；变量列表也进入键。hash 仅定位桶，最终比较完整 bytes。lookup 前冻结快照、完成求解后存储该快照，避免把子递归的临时变化误当成当前 entry 的身份。

已有的 single-sort 优化成立：在同一个模板池中，相同模板内容唯一对应一个存活 ID，最终对完整编码记录排序便可消除行排列影响。不同池的 ID 不必相同；不应以跨池 bytes 相等作为验收条件。查询只 probe、插入才 acquire 的规则继续保留。

本轮主要修复缓存管理层；PBMC 是单线程求解，每个缓存拥有自己的模板池，没有为它增加锁。

## 发现与修复

| 严重程度 | 原问题及影响 | 本轮处理 |
| --- | --- | --- |
| 高 | 每次 store 全量重算全部条目、桶和模板，累计管理开销随缓存增长接近平方增长 | 改为条目、桶容量和模板池的增量账本；全量重算仅用于初始化、显式诊断 |
| 高 | 淘汰/清空通过 reverse iterator 遍历桶，同时 pop_back；第一次删除便使相关迭代器失效 | 删除入口先按 ID 摘除对应桶元素；末项删除后立即释放空桶，取消整张哈希表清扫 |
| 中 | 模板 reclaim 只释放 key bytes，Entry 永久追加；反复唤醒还会留下重复的队列记录 | 使用槽位内链表保存待回收项和空闲槽；每槽最多排队一次，实际回收后复用槽位 |
| 中 | 初始化预留 2,000,000 个 entry 指针，64 位环境约 16 MB；未计入预算 | 移除巨大预留，entry 数组按需增长；桶数组最多占配置预算的约 1/8，并保留原最大桶数 |
| 中 | 漏算 entry/free-slot 数组容量、桶闲置容量、模板 hash bucket 数组和大整数空间；重复计算 value 对象本体 | 按 capacity 和动态 payload 估算；GMP 计入已分配 limbs，MPFR 计入精度对应 mantissa；模板池对象不重复计算 |
| 中 | legacy packed 大小扫描首个零 word，不能代表 malloc 实际分配长度；clear 使用 delete 释放 malloc 数据 | 保存分配 word 数，大小查询为常数时间；clear 使用 free |
| 中 | 再次 init 直接 clear 指针容器，会泄漏已存在的条目、桶和模板引用 | init 和析构共用释放流程，之后重新建立空池 |
| 低 | 使用 double 排序年龄，时间戳存储又缩窄到 unsigned；统计重建遗漏 root | 时间戳统一 uint64_t，nth_element 选择中位年龄；条目统计随删除增量更新 |

模板槽位复用仅发生在引用数为零且实际从模板索引移除以后。仍存活的 compact key 持有模板引用，因此其 ID 不会被重用。未命中的查询构造的是临时 key，不保存 probe 得到的 ID；待插入的快照保存模板内容，插入时重新 acquire。因此槽位复用不会使旧快照产生错误命中。

## 复杂度及预算边界

正常 store 的管理开销现在取决于当前 key、引用模板数和当前桶的容量变化，不再遍历所有缓存条目。模板池 sizeInBytes 和总引用计数均为常数时间；诊断 checkMemoryAccounting 会主动扫描以验证账本。

淘汰仍保留原来“按年龄删除约一半可删除 entry”的策略，选择 cutoff 改为平均线性时间。它仍需扫描 entry 数组，并在删除时维护后代树及查找对应桶元素；没有将其宣传成严格 O(1) 淘汰。模板槽位数组和 hash bucket 数组保留历史容量用于复用，容量已计入估算；内存不再随累计创建模板数无界追加。

`-cs` 仍然是源码选项声明的软上限。搜索栈中的活跃 entry 和 root 必须保留；一次新 key/value 分配也可能暂时越过预算，后续创建 entry 时触发清理。账本不包含 malloc 元数据、碎片和 solver 其他内存，因此不等于进程 RSS。预算边界变化会改变淘汰次数和命中率，精确计数必须保持不变。

## 后续可独立评估的方向

快照仍经过 reference bytes 序列化、再解析为 PendingComponentKey；直接生成结构化快照可以减少临时拷贝。等式查找目前逐组扫描 row_binds，也可建立 group 到两侧 row 的索引。GCD 规范化、相同 LHS 弱行合并、gap saturation 和更强变量重命名会改变缓存的复用范围，需要分别证明 PBMC 的 >=、等式、加权计数和 d-DNNF 条件后再测量。EDPLLSim 的 <= floor 规则不能直接套用。

## 验证

本轮扩展 reference-key-test，覆盖模板 wake/release 循环、槽位复用时的稳定占用、仍被引用模板的保留、强制 hash 碰撞、多项同桶删除、active/root 保护、GMP 大计数导致的真实 1 MiB 预算淘汰、entry ID 复用、再次 init，以及每步增量账本与全量重算一致。legacy 与 residual 都运行生命周期和低容量测试。

启用 GLPK 的 Release 构建通过，完整 CTest **53/53 通过**。命令：

```bash
cmake --build build-reviewer-lp -j2
ctest --test-dir build-reviewer-lp --output-on-failure -j2
```

配对测量使用本轮修改前的源码重建基线，保留用户已有的启发式及简化修改；仅 Component.h 的本轮缓存改动和 ComponentCache.cc 不进入基线。两版均为 Release、GLPK 开启、PaToH 关闭、相同本地 GMP。运行时使用 `-no-td -mode=0 -simp-cache=residual -vs=0 -ablation=1:2:3:4:5:6:7:8:9:10:11:12`；关闭 key profiling。每版每配置运行 3 次，交替先后次序，与编译及回归测试分开执行。超时限制 15 秒，超时会杀死整个进程组。

下表为整体墙钟时间的中位数，单位秒。`-cs` 选项的数值沿用程序接口，底层按 MiB 换算。

| 实例 | -cs | 修改前 s | 修改后 s | 精确计数 |
| --- | --- | --- | --- | --- |
| graph/random-gnm-graph-37.mtx.opb | 4000 | 0.063155 | 0.015655 | 11414 |
| graph/ba-random-graph-205.mtx.opb | 4000 | 2.358389 | 0.209444 | 2738880 |
| knapsack/k-dim-knapsack-bench-312-26-6.opb | 4000 | 0.005692 | 0.003886 | 108 |
| knapsack/k-dim-knapsack-bench-636-24-1.opb | 4000 | 0.008119 | 0.004120 | 7036530 |
| graph/ba-random-graph-205.mtx.opb | 4 | 2.506330 | 0.247662 | 2738880 |
| graph/ba-random-graph-205.mtx.opb | 1 | 三次均超时 | 0.444132 | 新版 2738880 |

共 36 次正式运行：33 次完成，3 次基线超时；所有完成结果计数一致。默认容量四个实例的新旧 lookup/hit/insert 次数一致，均无淘汰。ba-205 默认容量约 11.3 倍的样本加速，与删除逐项写入时全表重算的代码分析相符；其他短实例受启动成本和噪声影响明显，不能推广为通用加速比。

4 MiB 时两版均淘汰 4 次，hit 从 26907 变为 27442，这是预算统计及回收策略修正后允许的行为变化。1 MiB 的新版淘汰 46 次，计数与该实例其他已完成配置相同；由于基线超时，不计算该档加速比。RSS 没有表现出稳定下降，例如 ba-205 默认档中位数为 16896 / 17408 KiB，4 MiB 档均为 13312 KiB；本轮不能声称进程峰值内存整体下降。

[正式原始记录](cache_review_20261215_paired.csv)包含每轮状态、计数、时间、RSS 及缓存统计。测量脚本及基线重建暂存于 `/tmp/pbmc-cache-review/`，没有覆盖源码或用户已有改动。

示例复现新版单轮：

```bash
/usr/bin/time -f 'wall=%e rss_kib=%M' build-reviewer-lp/pbmc \
  -verb=2 -no-td -mode=0 -simp-cache=residual -vs=0 -cs=4 \
  -ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  benchmarks/opb/graph/ba-random-graph-205.mtx.opb
```

基线 executable SHA256：`4dd92501c0c81fd6a08fd4678ecfe979ddfdf2ec15d0f51a140392a95bdaccbe`。
新版 executable SHA256：`5cbc0c05a56a35f0879cf6ea95c2e03a96d1bb5cc4c5ecb13b675052141a39a6`。


额外将 `ComponentCache.cc` 和 `reference_key_test.cc` 编译为 ASan/UBSan 版本，链接本轮其余 Release 库，缓存生命周期测试通过。此检查的插桩范围限于这两个编译单元；不代表整个 solver 的 sanitizer 回归。LeakSanitizer 在当前 ptrace 环境下报运行环境错误，因此成功运行时设置 `ASAN_OPTIONS=detect_leaks=0`，不宣称完成泄漏检测。

代码入口：[缓存管理与模板池](../../src/core/ComponentCache.cc)、[entry 与插入/移除逻辑](../../src/core/Component.h)、[新增生命周期回归](../../tests/inprocessing/reference_key_test.cc)。
