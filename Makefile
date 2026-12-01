SHELL := /bin/bash

.DEFAULT_GOAL := all

INPUT ?=
ARGS ?=
SMOKE_INPUT ?= benchmarks/opb/knapsack/k-dim-knapsack-bench-1-104-4.opb
GLPK_PREFIX ?= $(CURDIR)/.deps/glpk-4.65
JOBS ?= 2

.PHONY: all release debug static release-lp debug-lp deps-glpk test-lp \
	clean clean-deps rebuild setup run test help

all: release

release:
	./build.sh r

debug:
	./build.sh d

static:
	./build.sh rs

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
	@echo '  make deps-glpk       从仓库内 GLPK 4.65 压缩包安装到 .deps（无 sudo/网络）'
	@echo '  make release-lp      编译启用 SB-LP/SC-LP/RIR-LP 的版本到 bin-lp/pbmc'
	@echo '  make debug-lp        编译启用 LP 技术的 Debug 版本到 bin-debug-lp/pbmc'
	@echo '  make test-lp         编译 LP 版本并运行完整 CTest'
	@echo '  make clean           删除 build/bin 和 build-debug/bin-debug'
	@echo '  make clean-deps      删除本地 .deps 依赖构建（普通 clean 不删除）'
	@echo '  make rebuild         清理后重新编译 Release 版本'
	@echo '  make setup           首次下载并拼装 GPMC/RoundingSat 完整源码'
	@echo '  make run INPUT=...   编译后运行一个 OPB 文件，可通过 ARGS 传参数'
	@echo '  make test            编译并运行一个背包实例作为冒烟测试'
	@echo '  make help            显示本帮助'
	@echo
	@echo '注意：make clean 不会运行 clean-up.sh，也不会删除源码或数据集。'
