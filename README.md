# PBMC

## 简介

PBMC 是无权精确伪布尔模型计数器，结合分量分解、组件缓存、RoundingSat 的 PB 传播与冲突学习，以及递归简化技术。输入为 OPB 文件，输出全部原始布尔变量上的满足赋值数。

## 编译

需要 Linux、C++17 编译器、Make、CMake、GMP、Boost 头文件和 GLPK。Ubuntu/Debian：

```bash
sudo apt install build-essential cmake python3 xz-utils libgmp-dev libboost-dev
make JOBS=4
```

`make` 自动从随附源码包构建 GLPK，生成 `./pbmc`。没有系统 GMP 时可运行 `make reviewer JOBS=4`，使用本地依赖；详见 [依赖说明](utils/README.md)。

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

`benchmarks/cnf/` 是编码后的 CNF，不是 PBMC 的原生输入。`tests/` 下的小文件仅用于正确性回归。

## 使用

```bash
./pbmc <instance.opb> [options]
```

结果中的 `Number of solutions: N` 是精确计数。运行未完成时不会把结果报告为零。

### 原生数据集上的简化对比

以下直接运行原始背包文件，对比固定 BRS 与增加 RIR-LP；其他可选技术关闭。测量使用 Ryzen 9 7950X、Release 构建、关闭 TD、128 MB 缓存预算及默认 residual 缓存，取三次串行运行的墙钟中位数。

| 原生实例编号 | 变量 / 约束 | 固定 BRS | BRS + RIR-LP | 加速 | 精确计数 |
|---|---:|---:|---:|---:|---:|
| `556-74-10` | 74 / 10 | 46.06 s | 19.25 s | 2.39× | 15775294 |
| `590-249-4` | 249 / 4 | 1.23 s | 0.29 s | 4.18× | 156340626 |

主例的决策数从 1,461,062 降至 74,946。第二例运行较短，便于快速核对；耗时随机器变化。[完整实测记录](docs/experiments/native_simplification_20261216/README.md)保存命令、逐次结果及日志。

```bash
instance=benchmarks/opb/knapsack/k-dim-knapsack-bench-556-74-10.opb
./pbmc "$instance" -no-td -cs=128 -verb=2 -ablation=1:2:3:4:5:6:7:8:9:10
./pbmc "$instance" -no-td -cs=128 -verb=2 -ablation=1:2:3:4:5:6:7:8:9

instance=benchmarks/opb/knapsack/k-dim-knapsack-bench-590-249-4.opb
./pbmc "$instance" -no-td -cs=128 -verb=2 -ablation=1:2:3:4:5:6:7:8:9:10
./pbmc "$instance" -no-td -cs=128 -verb=2 -ablation=1:2:3:4:5:6:7:8:9
```

### 参数

```text
-ablation=IDS           关闭指定简化技术，以冒号分隔；默认全部开启
-simp-cache=MODE        residual（默认）、legacy 或 bypass
-cs=MB                 组件缓存内存软预算，默认 4000 MB
-heuristic=NAME         分支启发式，默认 legacy
-no-td                 关闭树分解
-verb=0|1|2             结果、简洁摘要、详细统计；默认 1
```

BRS（原生传播及基础 RIR）固定执行，不参与消融。可选技术按执行顺序编号：

| 编号 | 技术 | 编号 | 技术 |
|---:|---|---:|---|
| 1 | BICP | 6 | SC-LP |
| 2 | SB-LP | 7 | RPR |
| 3 | CS+GCD | 8 | RSR |
| 4 | Cardinality | 9 | RUP |
| 5 | SC | 10 | RIR-LP |

```bash
./pbmc input.opb -ablation=2:6:10                   # 关闭三种 LP 技术
./pbmc input.opb -ablation=1:2:3:4:5:6:7:8:9:10     # 只保留固定 BRS
```

启发式可选 `legacy`、`dom`、`random`、`bc`、`bc-p`、`wdeg`、`domwdeg`、`domwdeg-p`、`dhp`、`dhp-p`、`shp`。后三种需要以 `-DPBMC_USE_PATOH=ON` 构建；详见 [启发式说明](docs/heuristics/README.md)。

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
