SHELL := /bin/bash

.DEFAULT_GOAL := all

INPUT ?=
ARGS ?=
SMOKE_INPUT ?= tests/examples/two-components.opb
GLPK_PREFIX ?= $(CURDIR)/.deps/glpk-4.65
JOBS ?= 2
PBMC_USE_PATOH ?= ON
PBMC_DEPS_ROOT ?= $(CURDIR)/.deps/local

.PHONY: all release pbsim sim debug static deps-glpk \
	clean clean-deps rebuild setup run test check help deps-gmp deps doctor reviewer check-reviewer

all: release

define build_pbcsim
cmake -S . -B "$(1)" -DCMAKE_BUILD_TYPE="$(2)" \
	-DPBMC_STATIC_BUILD="$(3)" -DPBMC_GMP_ROOT="$(4)" -DPBMC_GLPK_ROOT="$(GLPK_PREFIX)" \
	-DPBMC_USE_PATOH="$(PBMC_USE_PATOH)" -DPBMC_PATOH_ROOT="$(PBMC_PATOH_ROOT)"
cmake --build "$(1)" -j"$(JOBS)" $(if $(5),--target $(5))
@set -e; for program in $(or $(5),PBCSim PBSim); do \
	candidate=$$(mktemp "$(1)/$$program.XXXXXX"); \
	trap 'rm -f -- "$$candidate"' EXIT; \
	cp -p "$(1)/$$program" "$$candidate"; test ! -d "./$$program"; \
	mv -f -- "$$candidate" "./$$program"; \
done
endef

release: deps-glpk
	$(call build_pbcsim,build,Release,OFF,$(PBMC_GMP_ROOT))

sim: pbsim

pbsim: deps-glpk
	$(call build_pbcsim,build,Release,OFF,$(PBMC_GMP_ROOT),PBSim)

debug: deps-glpk
	$(call build_pbcsim,build/debug,Debug,OFF,$(PBMC_GMP_ROOT))

static: deps-glpk
	$(call build_pbcsim,build/static,Release,ON,$(PBMC_GMP_ROOT))

deps-gmp:
	PBMC_DEPS_ROOT="$(PBMC_DEPS_ROOT)" JOBS="$(JOBS)" sh scripts/build_gmp.sh

deps: deps-gmp deps-glpk

doctor:
	@probe_dir=$$(mktemp -d) && \
	trap 'rm -rf -- "$$probe_dir"' EXIT && \
	cmake -S . -B "$$probe_dir" -DBUILD_TESTING=OFF \
		-DPBMC_GMP_ROOT="$(PBMC_GMP_ROOT)" -DPBMC_GLPK_ROOT="$(GLPK_PREFIX)" \
		-DPBMC_USE_PATOH="$(PBMC_USE_PATOH)" -DPBMC_PATOH_ROOT="$(PBMC_PATOH_ROOT)"

reviewer: deps
	$(call build_pbcsim,build/reviewer,Release,OFF,$(PBMC_DEPS_ROOT))

check-reviewer: reviewer
	ctest --test-dir build/reviewer --output-on-failure -j$(JOBS)

deps-glpk:
	GLPK_PREFIX="$(GLPK_PREFIX)" JOBS="$(JOBS)" sh scripts/build_glpk.sh


clean:
	rm -rf -- build
	rm -f -- PBCSim PBSim

clean-deps:
	rm -rf "$(CURDIR)/.deps"

rebuild: clean
	$(MAKE) release

setup:
	@for source in src/core/Main.cc src/preprocessor/TreeDecomposition.cc \
		src/utils/Options.cc lib/roundingsat/Solver.cpp \
		lib/roundingsat/used_licenses/licenses.cpp lib/flow-cutter-pace17/CMakeLists.txt lib/mtl/Vec.h; do \
		if [ ! -f "$$source" ]; then echo "Missing bundled source: $$source" >&2; exit 1; fi; \
	done
	@echo 'PBCSim sources are complete. Run make.'

run: release
	@if [[ -z "$(INPUT)" ]]; then \
		echo '用法: make run INPUT=path/to/input.opb ARGS="可选参数"'; \
		exit 2; \
	fi
	./PBCSim $(ARGS) "$(INPUT)"

check: release
	ctest --test-dir build --output-on-failure -j$(JOBS)

test: release
	@if [[ ! -f "$(SMOKE_INPUT)" ]]; then \
		echo "找不到冒烟测试输入: $(SMOKE_INPUT)"; \
		exit 2; \
	fi
	./PBCSim "$(SMOKE_INPUT)"

help:
	@echo 'PBCSim 构建命令:'
	@echo '  make                 编译 Release 动态链接版本（等价于 make release）'
	@echo '  make release         编译 Release 动态链接版本到 ./PBCSim 和 ./PBSim'
	@echo '  make pbsim           只构建外置预处理器 ./PBSim（兼容 make sim）'
	@echo '  make debug           编译 Debug 版本到 ./PBCSim 和 ./PBSim'
	@echo '  make static          编译 Release 静态链接版本到 ./PBCSim 和 ./PBSim'
	@echo '  make doctor          检查 GMP、Boost、GLPK、PaToH 与编译环境'
	@echo '  make deps-gmp        从随附源码构建 m4、GMP/GMPXX，并运行 GMP 自检'
	@echo '  make deps            本地安装 m4、GMP/GMPXX 与 GLPK，无 sudo/网络'
	@echo '  make reviewer        使用本地 GMP、GLPK，输出 ./PBCSim 和 ./PBSim'
	@echo '  make check-reviewer  本地依赖构建及完整 CTest 回归'
	@echo '  make deps-glpk       从仓库内 GLPK 4.65 压缩包安装到 .deps（无 sudo/网络）'
	@echo '  make clean           清理 build/、./PBCSim 和 ./PBSim，保留 .deps/'
	@echo '  make clean-deps      删除本地 .deps 依赖构建（普通 clean 不删除）'
	@echo '  make rebuild         清理后重新编译 Release 版本'
	@echo '  make setup           检查仓库随附的完整源码（不下载、不覆盖）'
	@echo '  make run INPUT=...   编译后运行一个 OPB 文件，可通过 ARGS 传参数'
	@echo '  make test            编译并运行随仓库提供的小型 OPB 测例'
	@echo '  make check           编译并运行完整 CTest 回归'
	@echo '  make help            显示本帮助'
