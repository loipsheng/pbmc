# PBMC 依赖与审稿人复现

`archives/` 是依赖源码的安装材料；`src/utils/` 是 PBMC 自己的代码；`lib/` 保存实际随工程使用的依赖源码/库。编译安装文件保存在 `.deps/`，不修改系统安装。

| 源码包 | 用途 | 安装位置 |
|---|---|---|
| m4 1.4.19 | 构建 GMP 使用的工具 | `.deps/local/bin/m4` |
| GMP 6.2.0 | 精确整数计算，包含 C++ GMPXX | `.deps/local/{include,lib}` |
| GLPK 4.65 | SB-LP、SC-LP、RIR-LP 的 LP 求解器 | `.deps/glpk-4.65/{include,lib}` |

这些源码包与 EDPLLSim 参考项目随附版本一致，原项目保留原文件。各包原许可证均位于压缩包内。构建脚本在解压前核对 SHA256：

```text
63aede5c6d33b6d9b13511cd0be2cac046f2e70fd0a07aa9573a04a82783af96  m4-1.4.19.tar.xz
258e6cd51b3fbdfc185c716d55f82c08aff57df0c6fbd143cf6ed561267a1526  gmp-6.2.0.tar.xz
4281e29b628864dfe48d393a7bedd781e5b475387c20d8b0158f329994721a10  glpk-4.65.tar.gz
```

## Ubuntu/Debian 基础环境

在审稿人的机器上明确安装依赖，不能把开发机已有库视为复现条件：

```bash
sudo apt update
sudo apt install build-essential cmake python3 xz-utils libgmp-dev libmpfr-dev \
  libboost-iostreams-dev zlib1g-dev
```

使用系统依赖时可运行 `make doctor` 提前检查，再运行 `make check`。本地依赖构建同样需要编译器、Make、CMake、tar/xz 和 sha256sum；MPFR、Boost、zlib 的开发文件仍需由环境提供。Python 3 用于完整 CTest 的 Python 回归部分。

`lib/mpfr/mpreal.h` 只是 C++ 包装，不能替代 `libmpfr-dev`。PaToH 仅是 DHP、DHP-P、SHP 的额外依赖，另见根 README。

## 使用固定版本的本地 GMP

```bash
make deps             # m4 → GMP/GMPXX（含 make check），并安装 GLPK
make reviewer         # 基础 PBMC，使用本地 GMP
make reviewer-lp      # 支持 LP 的 PBMC，使用本地 GMP + GLPK
make check-reviewer   # LP 配置完整回归
```

上述依赖构建本身不联网、无需 sudo。构建 GMP 时显式使用本地 m4 并开启 `--enable-cxx`；只有通过 GMP `make check` 后才记录完成标记。再次执行支持复用已安装版本。

审稿人程序位于 `build-reviewer/pbmc` 或 `build-reviewer-lp/pbmc`。CMake 会打印实际 GMP/GMPXX 路径，并为构建程序记录本地库搜索路径。Linux 可用 `ldd build-reviewer-lp/pbmc` 核对运行时的 GMP 来源。整个仓库移动路径后应重新构建。

自定义依赖前缀可使用 `make reviewer-lp PBMC_DEPS_ROOT=/absolute/local-prefix GLPK_PREFIX=/absolute/glpk-prefix`。直接使用 CMake 时传入 `-DPBMC_GMP_ROOT=/absolute/local-prefix`；显式指定后不允许退回系统 GMP。

依赖缺失时先根据配置错误安装相应开发包，或用上述本地源码入口准备 GMP/GLPK。编译器、MPFR、Boost、zlib 尚未全部打包，不能将本仓库描述为任意空白系统都能完全离线构建。
