SHELL := /bin/bash

.DEFAULT_GOAL := all

INPUT ?=
ARGS ?=
SMOKE_INPUT ?= examples/opb/two-components.opb
GLPK_PREFIX ?= $(CURDIR)/.deps/glpk-4.65
JOBS ?= 2
PBMC_DEPS_ROOT ?= $(CURDIR)/.deps/local

.PHONY: all release debug static release-lp debug-lp deps-glpk test-lp \
	clean clean-deps rebuild setup run test check help deps-gmp deps doctor reviewer reviewer-lp check-reviewer

all: release

release:
	./build.sh r

debug:
	./build.sh d

static:
	./build.sh rs

deps-gmp:
	PBMC_DEPS_ROOT="$(PBMC_DEPS_ROOT)" JOBS="$(JOBS)" sh scripts/build_gmp.sh

deps: deps-gmp deps-glpk

doctor:
	cmake -S . -B build-doctor -DBUILD_TESTING=OFF

reviewer: deps-gmp
	cmake -S . -B build-reviewer -DCMAKE_BUILD_TYPE=Release -DPBMC_GMP_ROOT="$(PBMC_DEPS_ROOT)" -DPBMC_USE_GLPK=OFF -DPBMC_USE_PATOH=OFF -DPBMC_STATIC_BUILD=OFF
	cmake --build build-reviewer -j$(JOBS)

reviewer-lp: deps
	cmake -S . -B build-reviewer-lp -DCMAKE_BUILD_TYPE=Release -DPBMC_GMP_ROOT="$(PBMC_DEPS_ROOT)" -DPBMC_USE_GLPK=ON -DPBMC_GLPK_ROOT="$(GLPK_PREFIX)" -DPBMC_USE_PATOH=OFF -DPBMC_STATIC_BUILD=OFF
	cmake --build build-reviewer-lp -j$(JOBS)

check-reviewer: reviewer-lp
	ctest --test-dir build-reviewer-lp --output-on-failure -j$(JOBS)

deps-glpk:
	GLPK_PREFIX="$(GLPK_PREFIX)" JOBS="$(JOBS)" sh scripts/build_glpk.sh

release-lp: deps-glpk
	PBMC_GLPK_ROOT="$(GLPK_PREFIX)" ./build.sh rlp

debug-lp: deps-glpk
	PBMC_GLPK_ROOT="$(GLPK_PREFIX)" ./build.sh dlp

test-lp: release-lp
	ctest --test-dir build-lp --output-on-failure -j$(JOBS)

clean:
	./clean.sh

clean-deps:
	rm -rf "$(CURDIR)/.deps"

rebuild: clean release

setup:
	./setup-complete-code.sh

run: release
	@if [[ -z "$(INPUT)" ]]; then \
		echo '用法: make run INPUT=path/to/input.opb ARGS="可选参数"'; \
		exit 2; \
	fi
	./bin/pbmc $(ARGS) "$(INPUT)"

check: release
	ctest --test-dir build --output-on-failure -j$(JOBS)

test: release
	@if [[ ! -f "$(SMOKE_INPUT)" ]]; then \
		echo "找不到冒烟测试输入: $(SMOKE_INPUT)"; \
		exit 2; \
	fi
	./bin/pbmc "$(SMOKE_INPUT)"

help:
	@echo 'PBMC 构建命令:'
	@echo '  make                 编译 Release 动态链接版本（等价于 make release）'
	@echo '  make release         编译 Release 动态链接版本到 bin/pbmc'
	@echo '  make debug           编译 Debug 版本到 bin-debug/pbmc'
	@echo '  make static          编译 Release 静态链接版本到 bin/pbmc'
	@echo '  make doctor          检查系统 GMP/MPFR/Boost/zlib 与编译环境'
	@echo '  make deps-gmp        从随附源码构建 m4、GMP/GMPXX，并运行 GMP 自检'
	@echo '  make deps            本地安装 m4、GMP/GMPXX 与 GLPK，无 sudo/网络'
	@echo '  make reviewer        用本地 GMP 构建到 build-reviewer/pbmc'
	@echo '  make reviewer-lp     用本地 GMP、GLPK 构建到 build-reviewer-lp/pbmc'
	@echo '  make check-reviewer  本地依赖 LP 构建及完整 CTest 回归'
	@echo '  make deps-glpk       从仓库内 GLPK 4.65 压缩包安装到 .deps（无 sudo/网络）'
	@echo '  make release-lp      编译启用 SB-LP/SC-LP/RIR-LP 的版本到 bin-lp/pbmc'
	@echo '  make debug-lp        编译启用 LP 技术的 Debug 版本到 bin-debug-lp/pbmc'
	@echo '  make test-lp         编译 LP 版本并运行完整 CTest'
	@echo '  make clean           删除普通、Debug 与 LP 版本的 build/bin 目录'
	@echo '  make clean-deps      删除本地 .deps 依赖构建（普通 clean 不删除）'
	@echo '  make rebuild         清理后重新编译 Release 版本'
	@echo '  make setup           检查仓库随附的完整源码（不下载、不覆盖）'
	@echo '  make run INPUT=...   编译后运行一个 OPB 文件，可通过 ARGS 传参数'
	@echo '  make test            编译并运行随仓库提供的小型 OPB 测例'
	@echo '  make check           编译并运行完整 CTest 回归'
	@echo '  make help            显示本帮助'
	@echo
	@echo '注意：make clean 及 clean-up.sh 都只清理编译产物，不删除源码或数据集。'
