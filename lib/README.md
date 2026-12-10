# PBMC 随附依赖

- `roundingsat/`：固定上游版本及 PBMC 适配；属于实际编译源码。
- `flow-cutter-pace17/`：FlowCutter 树分解实现，保留其 LICENSE。
- `mpfr/`：MPFR C++ 包装，仍需系统 MPFR/GMP。
- `mtl/`：MiniSat 风格基础容器。

依赖源码压缩包统一位于 `../utils/archives/`，包括 m4、GMP、GLPK；本地安装位于 `.deps/`，见 [依赖说明](../utils/README.md)。

可选本地 PaToH 安装可放在 `patoh/include/patoh.h` 和 `patoh/lib/libpatoh.a`，或通过 `PBMC_PATOH_ROOT` 指定。预编译库不自动随 Git 分发。普通构建默认不使用 GLPK、PaToH。

来源版本与目录分类见 [开发说明](../docs/development/REPOSITORY_LAYOUT_CN.md)。各组件保留原许可，根目录 LICENSE 不替代依赖自身的许可。
