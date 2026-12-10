# PBMC 目录整理与实现核查

本次以完整源码为唯一开发入口，按 EDPLLSim 的 `src/`、`lib/` 思路分组；保留 PBMC 内部子目录，避免把相互配合的模块压成一个难查找的平面目录。其他 mode 与 d-DNNF 实现暂不删除。

## 路径迁移

| 原路径 | 当前路径 | 用途 |
|---|---|---|
| `core/` | `src/core/` | PBMC 计数主程序与算法 |
| `preprocessor/` | `src/preprocessor/` | 与 PBMC 类型耦合的预处理和 TD 接口 |
| `ddnnf/` | `src/ddnnf/` | 共享 d-DNNF 支持，后续单独清理 |
| `utils/` | `src/utils/` | 参数和系统工具 |
| `roundingsat/` | `lib/roundingsat/` | 适配过的 PB 求解器，允许继续修改 |
| `flow-cutter-pace17/` | `lib/flow-cutter-pace17/` | FlowCutter 源码 |
| `mpfr/` | `lib/mpfr/` | `mpreal.h` 包装头文件，不是 MPFR 底层库 |
| `mtl/` | `lib/mtl/` | 基础容器头文件 |
| `pbmc-mod/` | `archive/upstream-overlays/pbmc-mod/` | 历史 GPMC 覆盖包 |
| `roundingsat-mod/` | `archive/upstream-overlays/roundingsat-mod/` | 历史 RoundingSat 覆盖包 |
| 根目录四份 `PBMC_*.md` | `docs/development/` | 历史架构与技术说明 |
| EDPLLSim 中的 GLPK 压缩包 | 另随附 `utils/archives/glpk-4.65.tar.gz` | PBMC 独立构建 LP，原参考项目保持可用 |

源码 `#include "core/..."` 等写法保留，CMake 用 `src/` 和 `lib/` 作为头文件搜索根。这样历史文档中的符号、模块名仍可直接检索。旧的文档描述旧布局和旧 TD/VCIS 耦合时，以本文及当前 README 为准。

`AAAI_EDPLLSim/` 仅是参考项目；普通 PBMC 和本地依赖构建已不依赖它。PaToH 可选构建仍保留该参考项目的兼容查找路径。

## mod 是什么

`mod` 是 modifications（修改文件）的缩写，跟 `-mode` 没有关系。原发布方式只提供对上游 GPMC/RoundingSat 的改动，setup 下载固定版本并用覆盖包拼成完整工程：

- GPMC 固定提交：`6eea7d6a39edbfd530f2db2cafe1993b924ea298`。
- RoundingSat 固定提交：`c548e1098a81d1f57dfc31560208034253d174c1`。

当前仓库已经跟踪完整源码，不需要日常维护两套文件。归档的覆盖包不参与 CMake、不自动同步，也不保证与当前源码一致。旧拼装脚本保存在同一归档目录用于追溯；**不要从项目根目录执行旧脚本**，其中的覆盖操作会回退代码，旧清理脚本还会删除目录。

根目录 `setup-complete-code.sh` 现在仅检查完整源码，`clean-up.sh` 改为调用普通构建清理，不再删除源码。已有的 `temp-source-clones/` 是本机忽略的历史下载缓存，没有删除。

## lib 放什么

| 类型 | 位置和处理方式 |
|---|---|
| 随工程构建的第三方源码/头文件 | `lib/roundingsat`、`lib/flow-cutter-pace17`、`lib/mpfr`、`lib/mtl` |
| 依赖的源码分发包 | `utils/archives/`：m4、GMP、GLPK；保留各包原许可 |
| 本地 m4、GMP/GMPXX | `.deps/local/`，由 `make deps-gmp` 从源码安装并执行 GMP 自检 |
| 本机编译安装的 GLPK | `.deps/glpk-4.65/{include,lib}`，不进 Git |
| 可选外部 PaToH | `PBMC_PATOH_ROOT` 指定前缀，或本地 `lib/patoh/{include,lib}` |
| MPFR、Boost、zlib 与默认构建的 GMP | 按 README 安装；审稿人构建显式使用本地 GMP，不复制本机 `/usr/lib` |

`lib/` 只是组织目录，不意味着把所有库都改为预编译二进制。预编译库还涉及平台和编译器兼容性。特别注意 `lib/mpfr/mpreal.h` 是 C++ 包装，构建仍需要系统 MPFR/GMP。

## 可执行文件为什么保留 bin

根目录 `./pbmc` 与 `./bin/pbmc` 对算法性能没有区别。PBMC 有 Release、Debug、LP、LP Debug 多种构建，继续用 `bin/`、`bin-debug/`、`bin-lp/`、`bin-debug-lp/` 便于辨认和清理，也兼容已有实验脚本。直接 CMake 构建时程序仍输出到对应的 build 目录。

## 其他 mode 的清理边界

本次保留 `MC/WMC/PMC/WPMC`、d-DNNF 和相关库依赖。后续若收敛为 MC，不能只删 `Config.cc` 中的选项或 `Main.cc` 的入口：

- 权重和 MPFR 数值类型贯穿 `Counter`、`ComponentManager`、缓存、实例解析和 d-DNNF。
- 投影集合影响变量重编号、投影/非投影分量、缓存与分支选择。
- 某些 d-DNNF 类型和辅助方法也被 MC 模板引用。

建议先固定现有 MC 的精确计数及性能基线，再单独移除 mode 入口、专用分支、模板实例化和不再需要的依赖，每一步运行精确计数回归。目录整理本身不承诺加速。

## VCIS 实现核查

依据：[论文 §3.2、§4.3 / Table 2](https://drops.dagstuhl.de/entities/document/10.4230/LIPIcs.SAT.2025.31)，本地 PDF 位于 `paper/`。

当前保留原有的两种比较设置：GPMC 原有 TD/频率/activity 启发式，以及在同一框架内加入 VCIS 的增强设置。`-vs=1` 按额外评分排序，再比较出现频率和 activity；比较中须固定 `-vs`。论文两条曲线均使用 PBMC。

`Counter.cc::setExtraVarScore` 保持原来的 `else if (doTD)` 控制流，VCIS 合分仅发生在该框架内。显式独立 VCIS 组合 `-no-td -vcis=on` 被配置校验拒绝。

- `-td -vcis=on`：原有启发式加入 VCIS，保留系数相位。
- `-td -vcis=off`：保留原有启发式，关闭 VCIS 评分与系数相位拷贝。
- 默认 `-vcis=auto`：兼容原实现，评分跟随 TD 框架，系数相位照旧。

原有 `-no-td` 保留以兼容实验脚本，排序回到频率/activity；它不是论文基线。原有 TD 自动 `skip/ignore` 路径也保留：在 TD 框架中尝试后得到零 TD 分时，增强版本仍合入 VCIS。外部 `-varscore` 保留原优先级。

关闭 VCIS 时仍会计算系数信息，但不应用于排序和初始相位；这不等同于移除所有计算。原论文实验的基线相位仍需核对，不能仅凭参数命令承诺逐项复现。

**尚未修改的论文/实现差异：** `src/core/Instance.cc::computeVarCoeffScore` 构造了每个变量的出现列表，但当前 `avg` 除以 `varCoeffScoreVec.size()`（总变量数），论文公式除以该变量的约束出现次数 `|Ωx|`。除数不同可能改变相对排序；实现另有截断到 1、归一化和缩放。不能仅凭新增开关宣称完整复现论文。本次保留旧计算公式；若要严格复现，下一步需核对作者实验版本、评分公式和基线相位，再单独修订算法并重跑实验。

## 验证入口

```bash
make setup
make test
make check
make test-lp
```

`examples_exact_mc` 用独立穷举验证六个 README 测例在默认设置和 TD/VCIS 组合下的精确计数。`heuristic_unit` 直接检查关闭 TD 时不合入系数评分、原有 TD 自动跳过路径以及系数相位开关，避免“计数正确但开关无效”漏检。

审稿人依赖入口：`make reviewer`、`make reviewer-lp`、`make check-reviewer`。源码包位于 `utils/archives/`；配置阶段检查所需依赖，详细边界见 [依赖说明](../../utils/README.md)。
