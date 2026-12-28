# PBCSim

## 简介

PBCSim 读取原生 OPB 约束，精确计算所有声明布尔变量的满足赋值数。求解器使用 RoundingSat 的 PB 传播和冲突学习，并结合递归简化、分量分解和组件缓存。

## 编译

在 Ubuntu/Debian 上安装基础工具，然后在仓库根目录构建。

```bash
sudo apt install build-essential cmake python3 xz-utils libgmp-dev libboost-dev
make JOBS=4
```

`JOBS=4` 允许最多四个构建任务并行。构建会准备随附的 GLPK，并在根目录生成 `./PBCSim`。可用 `make reviewer JOBS=4` 使用随附源码构建的 GMP。 [依赖与复现说明](utils/README.md)

默认的 DHP-P 使用 PaToH。构建会查找本地 EDPLLSim 参考目录中的 PaToH，也支持 `make PBMC_PATOH_ROOT=/path/to/patoh`。在没有 PaToH 的环境中，`make PBMC_USE_PATOH=OFF` 构建以 VCIS 为默认启发式的版本。

`make check` 运行回归，`make clean` 清理 `build/` 和 `./PBCSim`，保留本地依赖和数据集。

## 数据集

原始 OPB 数据文件需在本地准备，并放在以下目录。小型回归输入位于 `tests/examples/`。

| 数据集 | 目录 |
|---|---|
| Auction | `benchmarks/opb/auction/` |
| 多维背包 | `benchmarks/opb/knapsack/` |
| Sensor placement | `benchmarks/opb/graph/` |
| Cost-aware sensor placement | `benchmarks/cost-graph/` |

## 使用

```bash
./PBCSim <instance.opb> [options]
```

`[INFO]` 显示启发式、输入规模、简化配置和缓存参数。两条星号线之间的 `Number of solutions` 是精确解数，同一区域还报告搜索、缓存、耗时和峰值内存。

搜索统计依次显示 `Decompose count`、`Select_variable count`、`Total actions` 和 `Conflicts`。`Total actions` 是分解次数与变量选择次数之和。

`Run time (s)` 从主程序入口开始计时，包含读取、预处理和搜索。

### 真实测例

从项目根目录运行。以下四个实例均使用 DHP-P、默认缓存准入上限 512 和全部简化技术。省略 `-ablation` 即全开，输出会显示 `Disabled simplifications: none (all enabled)`。

```bash
./PBCSim benchmarks/opb/auction/auction-bench-396-24-2-0.57.opb -heuristic=dhp-p
./PBCSim benchmarks/opb/knapsack/k-dim-knapsack-bench-238-30-1.opb -heuristic=dhp-p
./PBCSim benchmarks/opb/graph/random-gnm-graph-37.mtx.opb -heuristic=dhp-p
./PBCSim benchmarks/cost-graph/cost-random-er-graph-28.mtx.opb -heuristic=dhp-p
```

| 数据集 | 变量 / 约束 | 实测精确计数 |
|---|---:|---:|
| Auction | 24 / 2 | 2,693,160 |
| 多维背包 | 30 / 1 | 459,312,152 |
| Sensor placement | 24 / 75 | 11,414 |
| Cost-aware sensor placement | 20 / 159 | 2,566 |

### 常用参数

| 参数 | 用途 |
|---|---|
| `-heuristic=NAME` | 选择分支启发式，标准构建默认 `dhp-p` |
| `-ablation=IDS` | 关闭指定简化技术，例如 `-ablation=2:6:10` |
| `-cache-max-cells=N` | 残余变量数 × 内部约束行数 ≤ N 时准入缓存，默认 512，0 关闭缓存 |
| `-cache-max-age-inserts=N` | 缓存插入年龄上限，默认 102400，对应全局清理阈值 2048000 条。0 关闭年龄和数量淘汰 |

其他可用的输入参数如下。布尔选项可用 `-no-` 前缀关闭，例如 `-no-bj`。

| 参数 | 默认值 | 用途 |
|---|---|---|
| `-heuristic-seed=N` | 1 | PaToH 的分区种子 |
| `-vs=0` 或 `-vs=1` | 1 | GPMC 评分选择规则。1 依次比较额外评分、出现频率和活动度，0 使用出现频率与额外评分的组合规则。动态 VCIS 要求 1 |
| `-bj` / `-no-bj` | 开启 | 控制受限非顺序回跳 |
| `-bjthd=R` | 0.5 | 回跳目标层数与当前层数的比值阈值，取值 0 < R < 1 |
| `-cpu-lim=N` | 无程序设置的上限 | 进程 CPU 时间限制，单位秒 |
| `-mem-lim=N` | 无程序设置的上限 | 进程虚拟地址空间限制，单位 MiB |
| `-help` | — | 显示全部参数、默认值、解释和可选启发式名称 |

以下参数用于 `td`、`vcis` 和动态 VCIS 的树分解评分。

| 参数 | 默认值 | 用途 |
|---|---|---|
| `-alwtd` / `-no-alwtd` | 关闭 | 强制尝试树分解并采用其评分 |
| `-tdvarlim=N` | 150000 | 自动尝试树分解的变量数上限 |
| `-tddenlim=R` | 0.10 | 原始图边数 / 变量数平方的上限 |
| `-tdratiolim=R` | 30 | 原始图边数 / 变量数的上限 |
| `-twvarlim=R` | 0.25 | 采用树分解评分时的树宽 / 变量数上限 |
| `-tdtime=T` | 0 | 树分解迭代改进的 CPU 时间阈值，单位秒 |
| `-tdout=FILE` | 关闭 | 将构建出的树分解写入文件 |

回跳、资源限制、树分解调节和帮助参数继承自 GPMC。缓存键固定采用单次排序构造。

`-vs` 用于 Legacy、TD 和静态 VCIS 的评分排序。DHP-P 正常选点使用超图分区和候选复用，在回退到 Legacy 时应用 `-vs`。

#### 启发式选项

用 `-heuristic=NAME` 选择策略，例如 `-heuristic=td`。标准构建默认 `dhp-p`。

| `NAME` | 选变量的依据 |
|---|---|
| `dhp`、`dhp-p` | 对偶超图分区，DHP-P 复用割集候选 |
| `shp` | 在根节点计算静态超图分区顺序 |
| `bc`、`bc-p` | 变量共现图的介数中心性，BC-P 复用候选 |
| `wdeg`、`wdeg-p` | 约束加权度，Wdeg-P 复用最高权重的并列候选 |
| `legacy` | 变量出现频率与冲突活动度 |
| `td` | 树分解评分 |
| `vcis` | 树分解与静态 VCIS 评分 |
| `dyvcis`、`dyvcis-p` | 树分解与动态 VCIS 评分，P 版复用候选 |
| `dyvcis-tight`、`dyvcis-tight-p` | 树分解与紧度加权的动态 VCIS 评分，P 版复用候选 |

`dhp`、`dhp-p`、`shp` 需要 PaToH。`-heuristic-seed=N` 设置 PaToH 的分区种子，默认 1。运行时可在 `[INFO] Branch heuristic` 查看所选策略。 [评分与树分解参数](docs/heuristics/README.md)

#### 简化消融

BRS 包含原生传播和基础 RIR，固定执行。其余技术可按下表编号消融。

每个计数节点先执行 BRS，再按顺序执行一轮可选简化。BICP 和 SB-LP 在各自阶段内批量固定变量，并完成传播、代入和已满足行清理。SC 和 SC-LP 负责缩系数并检查改写行是否冲突。约束阶段和分解直接读取改写后的行。报告冲突时关闭该分支，其余未传播的约束随分量交给后续计数节点。只有无约束的单变量分量计为两个取值。

SC 和 SC-LP 都启用，或 SB-LP、RIR-LP 中至少有一项启用时，从原始约束计算一次版本 A 的自适应阈值 `K`。原始等式计一行，根统计无需枚举行对。各规则在自己的入口读取当前分量列表里的未赋值变量数 `N`。

- **系数阶段**在 SC 和 SC-LP 都启用时，`N <= K` 选 SC，`N > K` 选 SC-LP。只启用一种时直接运行该技术，两种都消融时跳过系数阶段。
- **SB-LP 和 RIR-LP** 只在对应规则启用且 `N > K` 时追加。两项分别在 BICP 的赋值传播后和 RUP 的行清理后检查门槛。BICP、RUP 继续由各自的消融开关控制。 [公式与验证口径](docs/K/PBCSim_AdaptiveK_A_Codex.md)

| 编号 | 技术 | 编号 | 技术 |
|---:|---|---:|---|
| 1 | BICP | 6 | SC-LP |
| 2 | SB-LP | 7 | RPR |
| 3 | CS+GCD | 8 | RSR |
| 4 | Cardinality | 9 | RUP |
| 5 | SC | 10 | RIR-LP |

### 实验资源限制

省略资源参数时，PBCSim 继承运行环境的限制。每个实例限定为 3600 秒实际经过时间、16 GiB 虚拟内存，可运行下面的命令。

```bash
timeout --signal=TERM --kill-after=5s 3600s ./PBCSim benchmarks/opb/auction/auction-bench-396-24-2-0.57.opb -mem-lim=16384
```

`timeout` 到期发送终止信号，5 秒后仍在运行则强制终止。`-mem-lim` 以 MiB 为单位设置虚拟地址空间上限。`-cpu-lim` 按 CPU 时间计时，与实际经过时间分别控制。

### 按固定顺序跑批量实验

Auction 和 Knapsack 按文件名中的实例编号从 1 排到 1,000。Sensor placement 按六个图子系列分组，每组按实例编号从 1 排到 250。对照配置可以使用同一份清单。[数据集结构统计](docs/inprocessing/pbcsim_benchmark_profile_20261224_CN.md)

| 数据集 | 顺序清单 | 实例数 |
|---|---|---:|
| Auction | [auction_order.txt](benchmarks/auction_order.txt) | 1,000 |
| 多维背包 | [knapsack_order.txt](benchmarks/knapsack_order.txt) | 1,000 |
| Sensor placement | [graph_order.txt](benchmarks/graph_order.txt) | 1,500 |

在 Bash 中将 `dataset` 设为 `auction`、`knapsack` 或 `graph`。

```bash
dataset=auction
while IFS= read -r instance; do
    printf '\n=== %s ===\n' "$instance"
    ./PBCSim "benchmarks/opb/$dataset/$instance" -heuristic=dhp-p || break
done < "benchmarks/${dataset}_order.txt"
```

## 源码入口

| 文件 | 内容 |
|---|---|
| `src/core/Main.cc` | 命令行和结果输出 |
| `src/core/Instance.cc` | OPB 读取和根部预处理 |
| `src/core/Counter.cc` | 搜索、传播和冲突处理 |
| `src/core/ComponentManager.cc` | 分量分解 |
| `src/core/ComponentCache.cc` | 分量缓存 |
| `src/core/simplify.cc` | 递归简化与根部 K 诊断 |
| `src/core/heuristic.cc` | 分支启发式 |
