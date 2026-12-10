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
./bin-lp/pbmc -mode=0 -inprocess -simp-cache=residual examples/opb/weighted-terms.opb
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
./bin/pbmc -mode=0 -inprocess -simp-cache=residual examples/opb/weighted-terms.opb
```

计数看输出中的 `c s exact arb int N`。例如 `c s exact arb int 9` 表示精确模型数为 9；不可满足时为 0。`log10-estimate` 只是数量级展示。

OPB 文件头声明变量数和约束数，文字使用 `x1`、`~x1`，约束以分号结束：

```opb
* #variable= 3 #constraint= 1
+2 x1 +3 x2 +1 x3 >= 3 ;
```

当前解析器支持 `>=`、`<=`、`=` 和负系数；变量编号必须在头部声明范围内。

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
./bin/pbmc -mode=0 -no-td -heuristic=domwdeg-p -inprocess \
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

## 7. 开发资料

- [目录整理、mod 与依赖说明](docs/development/REPOSITORY_LAYOUT_CN.md)
- [当前代码架构](docs/development/PBMC_CURRENT_ARCHITECTURE_CN.md)
- [代码与改进模块指南](docs/development/PBMC_CODE.md)
- [简化技术与冲突学习](docs/development/PBMC_SIMPLIFICATION.md)
- [历史文件逐项说明](docs/development/PBMC_FILE_AND_DIRECTORY_GUIDE_CN.md)
- [递归简化 v1.2 指导](paper/PBMC_Recursive_Simplification_Codex_Implementation_Guide_v1.2_CN.md)

PBMC 与上游组件各自保留原有许可证和来源说明，见根目录 `LICENSE` 及各依赖目录。
