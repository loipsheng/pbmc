# PBMC

PBMC 是精确伪布尔模型计数器，基于 GPMC 的分量分解与缓存框架、RoundingSat 的 PB 传播和冲突学习。本仓库还包含递归简化与 EDPLLSim 启发式迁移代码，默认运行无权精确模型计数（`-mode=0`）。

## 1. 目录与开发入口

```text
src/
  core/                 输入、计数、缓存、递归简化和变量启发式
  preprocessor/         预处理与树分解接口
  ddnnf/                d-DNNF 支持（暂保留）
  utils/                参数解析和系统工具
lib/
  roundingsat/          已适配 PBMC 的 RoundingSat 源码
  flow-cutter-pace17/   树分解库
  mpfr/                 MPFR C++ 包装头文件
  mtl/                  MiniSat 风格基础容器
utils/archives/        m4、GMP、GLPK 的源码压缩包
examples/opb/           六个小型 PB 测例，随仓库保存
scripts/                依赖构建与实验脚本
tests/                 回归测试
docs/                  开发说明与实验记录
paper/                 原论文与实现指导
archive/               历史上游覆盖包，不参与构建
AAAI_EDPLLSim/         EDPLLSim 参考项目
build*/                CMake 编译中间文件（自动生成）
bin*/                  可执行程序（自动生成）
.deps/                 本地依赖安装与编译文件（自动生成）
```

核心阅读顺序：`src/core/Main.cc` → `Instance.cc` → `Counter.cc` → `ComponentManager.cc` → `ComponentCache.cc`。递归简化在 `src/core/simplify.cc`，迁移启发式在 `src/core/heuristic.cc`。

**完整源码已随仓库保存，直接修改 `src/` 或 `lib/roundingsat/`，不再同步两份 mod 文件。** 目录迁移、依赖分类和 mode 清理边界见 [整理说明](docs/development/REPOSITORY_LAYOUT_CN.md)。旧开发文档的路径按该说明映射。

## 2. 编译和清理

需要 C++17 编译器、Make、CMake、GMP、MPFR、Boost 和 zlib。Ubuntu/Debian 可安装：

```bash
sudo apt update
sudo apt install build-essential cmake python3 xz-utils libgmp-dev libmpfr-dev \
  libboost-iostreams-dev zlib1g-dev
make
```

编译后运行 `./bin/pbmc`。`make` 支持增量编译，不需要重复 setup。

| 命令 | 用途 / 输出 |
|---|---|
| `make` / `make release` | Release：`bin/pbmc` |
| `make debug` | Debug：`bin-debug/pbmc` |
| `make static` | 静态版本：`bin/pbmc`，需要系统静态依赖 |
| `make release-lp` | 构建本地 GLPK，再输出 `bin-lp/pbmc` |
| `make debug-lp` | LP Debug：`bin-debug-lp/pbmc` |
| `make test` | 运行随仓库保存的双分量测例，预期 9 |
| `make check` | 普通构建完整 CTest 回归 |
| `make test-lp` | LP 构建完整 CTest 回归 |
| `make clean` | 清理各 build/bin 目录，保留源码、数据和 `.deps` |
| `make clean-deps` | 删除本机 `.deps` 依赖安装 |
| `make setup` | 仅检查完整源码，不联网、不覆盖源码 |
| `make doctor` | 配置阶段检查系统依赖，缺失时给出安装提示 |
| `make deps` | 本地构建 m4、GMP/GMPXX、GLPK；包含 GMP 自检 |
| `make reviewer` | 使用本地 GMP：`build-reviewer/pbmc` |
| `make reviewer-lp` | 使用本地 GMP 与 GLPK：`build-reviewer-lp/pbmc` |
| `make check-reviewer` | 本地依赖 LP 构建并运行完整回归 |

`clean-up.sh` 现在也调用普通构建清理。旧版会删除源码的脚本已归档，不能作为日常清理入口。

可通过 `make JOBS=4` 调整编译并行度。Release 与 static 共用 `bin/pbmc`；Debug、LP 使用独立目录。保留 `bin/` 便于同时保有多个版本，也便于清理构建产物；放根目录同样可行，不影响算法性能。

直接使用 CMake：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
./build/pbmc examples/opb/or.opb
```

LP 的 GLPK 4.65 源码包位于 `utils/archives/`，本地构建不联网、无需 sudo：

```bash
make release-lp
./bin-lp/pbmc -mode=0 -simp-cache=residual examples/opb/weighted-terms.opb
```

系统依赖由系统包管理器提供；不要把本机 `/usr/lib` 复制进仓库。外部 GLPK 可用 `-DPBMC_USE_GLPK=ON -DPBMC_GLPK_ROOT=/path/to/glpk` 指定。

### 审稿人复现入口

不要假设审稿人的机器已经安装 GMP。上述 apt 命令给出了 Ubuntu/Debian 的完整基础依赖；没有 sudo 或希望固定 GMP 版本时，可使用随仓库提供的源码包：

```bash
# 先准备 C/C++ 编译器、Make、CMake、tar/xz、sha256sum，以及 MPFR、Boost、zlib 开发包。
make reviewer-lp JOBS=2
./build-reviewer-lp/pbmc -mode=0 -heuristic=legacy -td -vcis=on examples/opb/two-components.opb
make check-reviewer JOBS=2
```

`make reviewer-lp` 从 `utils/archives/` 构建 m4 1.4.19、GMP 6.2.0（含 GMPXX）和 GLPK 4.65，执行 GMP 的 `make check`，再编译 PBMC。依赖构建不联网、不执行 sudo、不修改系统安装。本地 GMP 位于 `.deps/local/`，GLPK 位于 `.deps/glpk-4.65/`。CMake 显示实际 GMP/GMPXX 路径；指定本地 GMP 前缀后缺失文件会直接报错，不会偷偷退回系统 GMP。

MPFR、Boost、zlib、编译工具仍需按上面的 apt 命令准备，**并非零依赖、完全离线环境的一键安装包**。缺失这些依赖时，配置阶段会报错。Python 3 用于完整回归测试。PaToH 不包含在这条默认复现命令中；DHP/DHP-P/SHP 实验需另按第 6 节准备 PaToH。

只需要普通构建时使用 `make reviewer`。程序使用本地动态 GMP，链接器搜索路径由 CMake 写入程序，不需要手动设置 `LD_LIBRARY_PATH`；整个目录移到其他路径后应重新构建。对复现包内容和缺依赖处理的完整说明见 [依赖说明](utils/README.md)。

## 3. 可以直接运行的 PB 测例

以下文件全部随仓库保存，不依赖本地 benchmark 数据集。先在项目根目录执行 `make`，再运行：

```bash
# x1 OR x2：01、10、11，共 3 个满足赋值
./bin/pbmc -mode=0 examples/opb/or.opb

# 三个变量恰好一个取 1：共 3 个
./bin/pbmc -mode=0 examples/opb/exactly-one.opb

# 2*x1 + 3*x2 + x3 >= 3：共 5 个
./bin/pbmc -mode=0 examples/opb/weighted-terms.opb

# 包含取反文字 ~x2 和等式：共 2 个
./bin/pbmc -mode=0 examples/opb/negated.opb

# 两个独立分量，每个 3 个解：3*3 = 9
./bin/pbmc -mode=0 examples/opb/two-components.opb

# 相互矛盾：0 个
./bin/pbmc -mode=0 examples/opb/unsat.opb
```

| 测例 | 预期精确计数 |
|---|---:|
| `or.opb` | 3 |
| `exactly-one.opb` | 3 |
| `weighted-terms.opb` | 5 |
| `negated.opb` | 2 |
| `two-components.opb` | 9 |
| `unsat.opb` | 0 |

`weighted-terms` 中的数字是**约束系数**，运行的仍是普通 MC，不是加权模型计数。

也可以使用 Makefile 运行并传参：

```bash
make run INPUT=examples/opb/two-components.opb ARGS="-mode=0 -td -vcis=on"
./bin/pbmc -mode=0 -simp-cache=residual examples/opb/weighted-terms.opb
```

默认输出为简洁的人类可读摘要。计数看 `Number of solutions: N`，例如 `Number of solutions: 9` 表示精确模型数为 9；不可满足时显示 `Status: UNSATISFIABLE` 和计数 0。未完成或错误不会作为计数零报告。

### 简化技术统一消融

普通精确 MC 默认开启所有可用简化技术，不再需要 `-inprocess`，也没有 `-lp-full` 或 LP 独立运行模式。只用 `-ablation` 指定关闭哪些技术；不传或传空值则全开。未编译 GLPK 时，三个 LP 技术不可用，详细日志会明确报告后端未启用。

| 编号 | 技术 | 编号 | 技术 |
|---:|---|---:|---|
| 1 | BRS | 7 | RPR |
| 2 | BICP | 8 | RSR |
| 3 | CS | 9 | RUP |
| 4 | SC | 10 | SB-LP |
| 5 | GCD | 11 | SC-LP |
| 6 | Cardinality | 12 | RIR-LP |

```bash
# 默认全开；关闭三个 LP；关闭全部简化
./bin-lp/pbmc examples/opb/weighted-terms.opb
./bin-lp/pbmc -ablation=10:11:12 examples/opb/weighted-terms.opb
./bin-lp/pbmc -ablation=1:2:3:4:5:6:7:8:9:10:11:12 examples/opb/weighted-terms.opb
```

重复编号会去重，未知编号报错。简化技术不设候选数、配对数、work、64 变量门槛或局部求解时限；启用后完整遍历适用候选，发现有效进展仍立即回到传播再继续。精确数值、证明、Reason、Undo 与缓存安全检查保留。`-simp-cache` 只是缓存对照配置，不控制技术启停：默认 `auto` 在有简化时使用 residual，在全部消融或非 MC/d-DNNF 原生路径使用 legacy；也可显式指定 legacy/bypass/residual。legacy 下的结构改写仍仅作 proposal，不是不受限制的正式配置。

预算移除范围、完整扫描与复杂度说明见[指导文档第 17.19 节](paper/PBMC_Recursive_Simplification_Codex_Implementation_Guide_v1.2_CN.md)。旧 `-inprocess`、`-no-inprocess`、`-lp-full`、`-no-lp-full` 均按未知选项拒绝，不保留隐藏兼容开关。RootK 也完整计算，不做采样或部分和回退；大 m 输入可能非常昂贵。用户指定的进程级资源上限和全局中断仍有效，分支启发式自身的资源设置不在此次简化技术修改范围内。

OPB 文件头声明变量数和约束数，文字使用 `x1`、`~x1`，约束以分号结束：

```opb
* #variable= 3 #constraint= 1
+2 x1 +3 x2 +1 x3 >= 3 ;
```

当前解析器支持 `>=`、`<=`、`=` 和负系数；变量编号必须在头部声明范围内。

### 输出档位和字段

输出风格参考整理后的 `AAAI_EDPLLSim-main`，默认摘要不带 `s`、`c s`、`c o` 前缀：

```bash
./bin/pbmc examples/opb/two-components.opb           # 默认 -verb=1：约 22 行摘要
./bin/pbmc -verb=0 examples/opb/two-components.opb   # 只打印状态、类型和计数三行
./bin/pbmc -verb=2 examples/opb/two-components.opb   # 旧格式详细日志，用于调试和专项实验
```

最简输出：

```text
Status: SATISFIABLE
Counting mode: mc
Number of solutions: 9
```

默认输出分为两个区域，与整理后的 EDPLLSim 一致：运行配置使用 `[INFO]` 前缀写到 stderr，位于星号分隔线之前；输入文件名、最终结果、搜索/缓存统计、时间和峰值 RSS 写到 stdout，放在两条星号分隔线之间。输入规模、计数模式、启发式与 VCIS/相位设置、TD 实际状态、简化和 LP 后端可用性、禁用规则及缓存模式/大小设置均属于 `[INFO]` 配置区。开启简化时，结果区另显示简化耗时和占比。普通配置合计约 25 行以内。

直接在终端运行可看到两个区域。保存完整日志使用 `./bin/pbmc input.opb > run.log 2>&1`；只保存结果摘要使用 `./bin/pbmc input.opb > result.txt`，配置仍显示在终端。`-verb=0` 继续只打印状态、计数模式和计数三行，不打印 `[INFO]` 或分隔线。

- TD 状态明确区分 `used`、`skipped`、`ignored`、`off`、外部评分绕过，以及预处理求解后未运行。参数 `-td` 不等于实际使用了 TD 评分。
- `Run time (s)` 和默认的 `Simplification time (s)` 使用单调墙钟计时；占比由这两项计算。`CPU time (s)` 单独报告用户态 CPU 时间。
- `Peak RSS (MB)` 来自 `getrusage().ru_maxrss`，表示进程峰值物理内存，按 1024×1024 字节换算；不使用 Linux `VmPeak` 虚拟内存峰值。
- 缓存摘要包含查询、命中、未命中、命中率、活跃条目峰值。峰值统计包含待完成的分量快照，排除占位记录；`bypass` 模式报告 0。无查询时命中率显示 `N/A`。
- 输入结构特征、Root K 诊断、逐规则扫描/work 统计/验证、模板与 Overlay 细节仅在 `-verb=2` 输出。work 只计量操作，不再控制额度；Root K 仍是诊断，未改变简化阶段选择。
- 详细日志保留原有 `c o ... = ...`、`c s exact arb int ...` 格式和分项 CPU 计时口径，便于读取旧日志；删除了 PB 主路径不递增的 `SAT starts` 字段。
- WMC/PMC/WPMC 使用对应的加权或投影结果名称；不会把加权值标成普通精确整数解数。

批量实验脚本已显式请求 `-verb=2` 获取完整统计。`scripts/pbmc_output.py` 同时解析默认摘要和历史详细日志，精确计数始终以整数字符串保存，不转成浮点数。`-verb=0` 也可用于自己的批处理。若是超时、内存不足或错误，仍须同时检查退出状态与结果是否完整。

## 4. 论文中的 VCIS 与树分解

论文实验使用原有的两种启发式设置：

| 设置 | 额外变量评分（`-heuristic=legacy -vs=1`） |
|---|---|
| GPMC-heu 基线 | 树分解评分，然后用出现频率、activity 打破平局 |
| VCIS-heu | `(树分解评分 + VCIS 系数影响评分) / 2`，然后用相同规则打破平局 |

VCIS 是对 GPMC 原有变量启发式的增强。[论文 §3.2、§4.3 / Table 2](https://drops.dagstuhl.de/entities/document/10.4230/LIPIcs.SAT.2025.31) 的两条曲线均使用 PBMC，比较原有启发式与加入 VCIS 后的启发式。

本仓库沿用该组合，不提供人为选择“关闭 TD、单独启用 VCIS”的模式。`-no-td -vcis=on` 会报错。比较入口为：

```bash
# 原有 GPMC 启发式框架：保留 TD，关闭 VCIS 评分及系数相位
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=off examples/opb/weighted-terms.opb

# 同一框架加入 VCIS（默认行为）
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=on examples/opb/weighted-terms.opb
```

`-vcis=auto` 是默认值，用于兼容原实现；它在 TD 框架内加入 VCIS，并保留原系数相位。`-vcis=off` 同时关闭系数评分与系数相位拷贝。论文原实验版本的相位设置仍需单独核实，因此上述命令是当前代码的受控对照入口。

已有的 `-no-td` 保留，用于调试或迁移启发式实验；默认 legacy 此时按出现频率、activity 选变量，不加入 TD/VCIS 排序分数，系数相位仍沿用原行为。它不代表论文中的 GPMC-heu 基线。

TD 的原有自动退化也保留：变量少、图太密或树宽不合适时会 `skip td` / `ignore td`，这时 TD 分数为零，VCIS 增强版本仍按原代码合分。这与新增一个独立 VCIS 模式不同。强制构建 TD 可用 `-alwtd`；布尔参数是 `-td` / `-no-td`，不是 `-td=false`。`-varscore` 外部评分优先。

小测例只验证参数和计数，不用于性能结论。本次保留原评分公式；已有的公式实现差异记在 [实现核查](docs/development/REPOSITORY_LAYOUT_CN.md#vcis-实现核查)，未在目录整理中修改。

新增动态模式仍绑定同一个 TD 框架，统一使用 `(TD-only 分数 + 动态 PB 分数) / 2`，不同时叠加旧静态 VCIS。可选 `-vcis=gap|gap-tight|gap-p|gap-tight-p`，分别使用当前 gap 和乘以紧度 T 后的动态评分；保留原系数初始相位。要求 exact MC、`-heuristic=legacy -td -vs=1`、无外部 varscore、无 d-DNNF。

```bash
./build/pbmc -mode=0 -heuristic=legacy -td -vs=1 -vcis=gap input.opb
./build/pbmc -mode=0 -heuristic=legacy -td -vs=1 -vcis=gap-tight input.opb
./build/pbmc -mode=0 -heuristic=legacy -td -vs=1 -vcis=gap-p -vcis-pool-size=16 input.opb
./build/pbmc -mode=0 -heuristic=legacy -td -vs=1 -vcis=gap-tight-p -vcis-pool-size=16 input.opb
```

非 P 模式每次决策重算，不维护候选池。P 模式按最终综合排序保存 Top-K（包括当前立即选择的变量）；池大小 1 不保留池，应与非 P 逐次选择一致。命中继承池时跳过数值行构建和评分。`-verb=2` 输出动态选择数、重算数、命中/跳过数及视图/评分时间，默认 `[INFO]` 行会显示具体动态模式名。完整定义和源码对照见 [启发式设计指南 v2](paper/PBMC_启发式设计_Codex实现指南_v2.md)。

## 5. 其他 mode 暂保留

| 参数 | 功能 |
|---|---|
| `-mode=0` | 无权精确模型计数 MC（默认，当前开发重点） |
| `-mode=1` | 加权模型计数 WMC |
| `-mode=2` | 投影模型计数 PMC |
| `-mode=3` | 加权投影模型计数 WPMC |

其他 mode 可以后续移除，但与数值模板、投影变量编号、权重、缓存和 d-DNNF 有共享代码。本次保留实现与参数，日常使用显式写 `-mode=0` 即可。建议最后单独清理，先建立 MC 基线，再逐项验证和删除。

## 6. EDPLLSim 启发式与实验

可选 `-heuristic=legacy|dom|random|bc|dhp|wdeg|domwdeg|bc-p|dhp-p|domwdeg-p|shp`。默认 `legacy` 使用原 `-vs=0/1` 行为；迁移策略当前要求 `-mode=0` 且不启用 d-DNNF。

```bash
./bin/pbmc -mode=0 -no-td -heuristic=bc examples/opb/two-components.opb
./bin/pbmc -mode=0 -no-td -heuristic=domwdeg-p \
  -simp-cache=residual examples/opb/weighted-terms.opb
```

DHP、DHP-P、SHP 需要 PaToH，默认关闭。外部安装可指定 `PBMC_PATOH_ROOT`，也可放到本地 `lib/patoh/include/patoh.h`、`lib/patoh/lib/libpatoh.a`；CMake 仍兼容查找 `AAAI_EDPLLSim/` 中现有头文件和库。

```bash
cmake -S . -B build-patoh -DCMAKE_BUILD_TYPE=Release \
  -DPBMC_USE_PATOH=ON -DPBMC_PATOH_ROOT=/path/to/patoh
cmake --build build-patoh -j2
./build-patoh/pbmc -mode=0 -no-td -heuristic=dhp examples/opb/two-components.opb
```

`-heuristic-fallback=legacy|dom` 控制评分失败时的回退，默认 legacy；种子使用 `-heuristic-seed=1`。P 策略继承候选队列；SHP 在根部构建静态顺序。设计见 [迁移指导](paper/EDPLLSim_to_PBMC_Heuristic_Migration_Guide_CN.md)，批量比较见 [实验说明](docs/heuristics/README.md) 和 `scripts/compare_heuristics.py`。

本地大型实例位于 `benchmarks/opb/{auction,knapsack,graph}/`、`benchmarks/cost-graph/`；这些数据不随 Git 分发。`benchmarks/cnf/` 是编码后的 CNF 数据，不是这里的原生 OPB 输入。

### 真实 benchmark 快速运行

下面四个输入来自本机已解压的 benchmark 数据，覆盖四个数据族。先在项目根目录执行 `make`，然后复制运行：

```bash
# Auction
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=on -ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  benchmarks/opb/auction/auction-bench-781-20-2-0.33.opb

# 多维背包
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=on -ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  benchmarks/opb/knapsack/k-dim-knapsack-bench-474-22-4.opb

# Sensor placement
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=on -ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  benchmarks/opb/graph/random-er-graph-28.mtx.opb

# Cost-aware sensor placement
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=on -ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  benchmarks/cost-graph/cost-random-er-graph-28.mtx.opb
```

| 数据族 | 变量 / 约束（文件头） | 本机复跑计数 |
|---|---:|---:|
| Auction | 20 / 2 | 228496 |
| Knapsack | 22 / 4 | 527 |
| Graph | 20 / 159 | 286157 |
| CostGraph | 20 / 159 | 2566 |

上述计数已用 VCIS 开启、关闭及 LP 构建开启递归简化的配置交叉复跑一致；这是运行回归记录，不是独立穷举证明。它们适合验证流程，不代表整个数据族的性能。这四例本次均自动 `skip td`，不能用来说明树分解带来的收益。

在同一个实例上比较原有启发式与 VCIS 增强：

```bash
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=off -ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  benchmarks/opb/knapsack/k-dim-knapsack-bench-474-22-4.opb
./bin/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=on -ablation=1:2:3:4:5:6:7:8:9:10:11:12 \
  benchmarks/opb/knapsack/k-dim-knapsack-bench-474-22-4.opb
```

使用本地 GMP/GLPK 的复现构建，开启递归简化：

```bash
make reviewer-lp
./build-reviewer-lp/pbmc -mode=0 -heuristic=legacy -vs=1 -td -vcis=on \
  -simp-cache=residual \
  benchmarks/opb/knapsack/k-dim-knapsack-bench-474-22-4.opb
```

较大实例可以在命令前加 `timeout 60s` 限制墙钟时间；若超时且未得到完整计数结果，应记录为超时，不能记作零。为便于查阅日志，可在命令后加 `> run.log 2>&1`。

## 7. 开发资料

- [目录整理、mod 与依赖说明](docs/development/REPOSITORY_LAYOUT_CN.md)
- [当前代码架构](docs/development/PBMC_CURRENT_ARCHITECTURE_CN.md)
- [代码与改进模块指南](docs/development/PBMC_CODE.md)
- [简化技术与冲突学习](docs/development/PBMC_SIMPLIFICATION.md)
- [历史文件逐项说明](docs/development/PBMC_FILE_AND_DIRECTORY_GUIDE_CN.md)
- [递归简化 v1.2 指导](paper/PBMC_Recursive_Simplification_Codex_Implementation_Guide_v1.2_CN.md)

PBMC 与上游组件各自保留原有许可证和来源说明，见根目录 `LICENSE` 及各依赖目录。
