# PBCSim

## 简介

PBCSim 是无权精确伪布尔模型计数器，结合分量分解、组件缓存、RoundingSat 的 PB 传播与冲突学习，以及递归简化技术。输入为 OPB 文件，输出全部原始布尔变量上的满足赋值数。

## 编译

Ubuntu/Debian 可用下面两条命令安装基础工具并构建。

```bash
sudo apt install build-essential cmake python3 xz-utils libgmp-dev libboost-dev
make JOBS=4
```

`JOBS=4` 允许最多四个构建任务并行执行。`make` 默认用两个构建任务，并从随附源码包准备 GLPK，生成根目录的 `./PBCSim`。可用 `make reviewer JOBS=4` 构建并使用随附源码包里的 GMP。

默认启发式 DHP-P 需要 PaToH。构建会查找本地 EDPLLSim 参考目录中的 `patoh.h` 和 `libpatoh`，也可以用 `make PBMC_PATOH_ROOT=/path/to/patoh` 指定安装前缀，或将文件放入 `lib/patoh/include` 和 `lib/patoh/lib`。没有 PaToH 的环境可显式运行 `make PBMC_USE_PATOH=OFF`，该构建默认使用 VCIS。 [依赖说明](utils/README.md)

```bash
make check JOBS=4   # 完整回归测试
make clean         # 清理程序和构建目录，保留数据及本地依赖
```

## 数据集

原生 OPB 数据集放置在以下目录，数据文件不随 Git 分发，需要事先解压到本地：

| 数据集 | 目录 |
|---|---|
| Auction | `benchmarks/opb/auction/` |
| 多维背包 | `benchmarks/opb/knapsack/` |
| Sensor placement | `benchmarks/opb/graph/` |
| Cost-aware sensor placement | `benchmarks/cost-graph/` |

`benchmarks/cnf/` 是编码后的 CNF，不是 PBCSim 的原生输入。`tests/` 下的小文件仅用于正确性回归。

## 使用

```bash
./PBCSim <instance.opb> [options]
./PBCSim tests/examples/two-components.opb   # 预期 9 个解
```

`[INFO]` 行显示求解器名称、启发式、输入规模、简化和缓存设置。两条星号线之间的 `Number of solutions: N` 是精确计数，其余各行是搜索、缓存、耗时和内存摘要。

### 原生数据集上的简化对比

以下直接运行原始背包文件，对比固定 BRS 与增加 RIR-LP；其他可选技术关闭。下表是缓存清理前的历史构建测量，使用 Ryzen 9 7950X、Release、关闭 TD，取三次串行运行的墙钟中位数；具体旧参数见原始实测记录。当前构建已移除原缓存模式与字节预算，需重新测量，不能直接沿用表中性能结论。

| 原生实例编号 | 变量 / 约束 | 固定 BRS | BRS + RIR-LP | 加速 | 精确计数 |
|---|---:|---:|---:|---:|---:|
| `556-74-10` | 74 / 10 | 46.06 s | 19.25 s | 2.39× | 15775294 |
| `590-249-4` | 249 / 4 | 1.23 s | 0.29 s | 4.18× | 156340626 |

主例的决策数从 1,461,062 降至 74,946。第二例运行较短，便于快速核对；耗时随机器变化。[完整实测记录](docs/experiments/native_simplification_20261216/README.md)保存命令、逐次结果及日志。

下列命令统一使用 EDPLLSim 的默认缓存准入上限 20 和 DHP-P。上表保留原始测量时的配置与结果。

```bash
instance=benchmarks/opb/knapsack/k-dim-knapsack-bench-556-74-10.opb
./PBCSim "$instance" -heuristic=dhp-p -cache-max-cells=20 -ablation=1:2:3:4:5:6:7:8:9:10
./PBCSim "$instance" -heuristic=dhp-p -cache-max-cells=20 -ablation=1:2:3:4:5:6:7:8:9

instance=benchmarks/opb/knapsack/k-dim-knapsack-bench-590-249-4.opb
./PBCSim "$instance" -heuristic=dhp-p -cache-max-cells=20 -ablation=1:2:3:4:5:6:7:8:9:10
./PBCSim "$instance" -heuristic=dhp-p -cache-max-cells=20 -ablation=1:2:3:4:5:6:7:8:9
```

### 参数

```text
-ablation=IDS           关闭指定简化技术，以冒号分隔；默认全部开启
-cache-max-cells=N      残余变量数*内部约束行数 <= N 才准入，默认 512，0 关闭缓存
-cache-max-age-inserts=N  懒淘汰年龄，默认 51200；20*N 条目触发清理至约 1/4；0 同时关闭两者
-heuristic=NAME         统一选择分支策略，默认 dhp-p（DHP-P）
-heuristic=legacy       使用频率/活动度基线，不计算 TD/VCIS 分数
-verb=1                 简洁摘要，可省略
```

当前只有一套缓存，按残余内容建立 LHS 模板，执行 `>=` 的 GCD/向上取整与 gap 饱和，同 LHS 保留最大 gap；变量、文字和模板 ID 使用差分编码，命中比较完整键。正 gap `s` 存为 `s−1`，规范化后系数全为 1 且 gap 为 1 的子句省略 gap 字段。CS/SC 的改写不覆盖已冻结快照。缓存桶与全局插入顺序使用双向 ID 链，按负载自动扩桶；批量淘汰跳过 root 和活跃搜索节点。完整键重复插入只保留已有payload，不新增条目、不续龄；重复搜索节点仅保留回跳管理信息。缓存由 `-cache-max-cells` 控制启用与准入；回收只依据插入年龄和 `20×age` 数量阈值，已移除 `-cs` 与 `-simp-cache`。完整设计、与 EDPLLSim 的差异及审查修复见 [缓存设计与审查](docs/inprocessing/cache_design_audit_20261216_CN.md)。

BRS（原生传播及基础 RIR）固定执行，不参与消融。可选技术按执行顺序编号：

| 编号 | 技术 | 编号 | 技术 |
|---:|---|---:|---|
| 1 | BICP | 6 | SC-LP |
| 2 | SB-LP | 7 | RPR |
| 3 | CS+GCD | 8 | RSR |
| 4 | Cardinality | 9 | RUP |
| 5 | SC | 10 | RIR-LP |

输入行进入 RoundingSat 时执行基础 `postProcess()`；递归中的 CS+GCD 和 Cardinality 仅在相关赋值、行改写或回溯改变残余行后重新处理，并在一次调用中处理完当前分量的待处理行。各阶段共用当前完整残余系统；SC、SC-LP、RPR、RSR、RUP 和 RIR-LP 在本阶段内连续提交改写或删除，再进入下一阶段。BRS 批量删除已满足行，并负责改写行的单位传播与冲突检测；发现固定变量时先交回传播流程。

三种 LP 技术直接使用当前活动残余行建立 GLPK 的 0/1 整数模型，不再启动第二个 PB 求解器复核；保留求解状态、数值范围与整数目标值检查。SC-LP/RIR-LP 排除正在处理的目标行，提交结果后更新系统再处理下一候选。RUP 保留定义所需的传播证明，采用分量内局部变量编号，每个成功候选只证明一次。

```bash
./PBCSim input.opb -ablation=2:6:10                   # 关闭三种 LP 技术
./PBCSim input.opb -ablation=1:2:3:4:5:6:7:8:9:10     # 只保留固定 BRS
```

使用 `-heuristic=NAME` 选择策略。`vcis` 使用 TD 与静态 VCIS。`dyvcis`、`dyvcis-tight` 及其 `-p` 版本使用动态评分。`-p` 自动复用候选。 [启发式说明](docs/heuristics/README.md)

回归和需要逐规则统计的实验使用构建目录中的 `build/PBCSim-stats`。它运行同一计数算法，并在 stdout 输出回归脚本读取的统计。

## 源码入口

```text
src/core/Main.cc              命令行与结果输出
src/core/Counter.cc           主计数算法、传播和冲突处理
src/core/simplify.cc          递归简化
src/core/ComponentManager.cc  分量分解
src/core/ComponentCache.cc    组件缓存
src/core/heuristic.cc         分支启发式
src/core/Instance.cc          OPB 输入与根部处理
```
