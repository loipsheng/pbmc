# PBCSim 随附依赖

- `roundingsat/`：固定上游版本及 PBMC 适配；属于实际编译源码。
- `flow-cutter-pace17/`：FlowCutter 树分解实现，保留其 LICENSE。
- `mtl/`：MiniSat 风格基础容器。

依赖源码压缩包统一位于 `../utils/archives/`，包括 m4、GMP、GLPK；本地安装位于 `.deps/`，见 [依赖说明](../utils/README.md)。

默认 DHP-P 使用 PaToH，可将安装文件放在 `patoh/include/patoh.h` 和 `patoh/lib/libpatoh.a`，或通过 `PBMC_PATOH_ROOT` 指定。预编译库不自动随 Git 分发。普通构建使用 GLPK 和 PaToH。

来源版本与目录分类见 [开发说明](../docs/development/REPOSITORY_LAYOUT_CN.md)。各组件保留原许可，根目录 LICENSE 不替代依赖自身的许可。
