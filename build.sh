#!/bin/sh

set -eu

mode=${1:-r}
jobs=${JOBS:-2}

if [ "$mode" = "clean" ]; then
  exec ./clean.sh
fi

if [ "$mode" = "d" ]; then
  build_dir=build-debug
  bin_dir=bin-debug
elif [ "$mode" = "rlp" ]; then
  build_dir=build-lp
  bin_dir=bin-lp
elif [ "$mode" = "dlp" ]; then
  build_dir=build-debug-lp
  bin_dir=bin-debug-lp
else
  build_dir=build
  bin_dir=bin
fi

mkdir -p "$build_dir" "$bin_dir"
cd "$build_dir"

if [ "$mode" = "d" ]; then
  echo "Create Makefile for Debug..."
  cmake -DPBMC_GMP_ROOT="${PBMC_GMP_ROOT:-}" -DCMAKE_BUILD_TYPE=Debug -DPBMC_STATIC_BUILD=OFF -DPBMC_USE_GLPK=OFF .. \
  && make -j"$jobs"\
  && cp -p pbmc ../bin-debug/ 

elif [ "$mode" = "r" ]; then
  echo "Create Makefile for Release..."
  cmake -DPBMC_GMP_ROOT="${PBMC_GMP_ROOT:-}" -DCMAKE_BUILD_TYPE=Release -DPBMC_STATIC_BUILD=OFF -DPBMC_USE_GLPK=OFF .. \
  && make -j"$jobs"\
  && cp -p pbmc ../bin/ 

elif [ "$mode" = "rs" ]; then
  echo "Create Makefile for Release Static..."
  cmake -DPBMC_GMP_ROOT="${PBMC_GMP_ROOT:-}" -DCMAKE_BUILD_TYPE=Release -DPBMC_STATIC_BUILD=on -DPBMC_USE_GLPK=OFF .. \
  && make -j"$jobs"\
  && cp -p pbmc ../bin/ 

elif [ "$mode" = "rlp" ]; then
  : "${PBMC_GLPK_ROOT:?PBMC_GLPK_ROOT is required for an LP build}"
  echo "Create Makefile for Release with GLPK..."
  cmake -DPBMC_GMP_ROOT="${PBMC_GMP_ROOT:-}" -DCMAKE_BUILD_TYPE=Release -DPBMC_STATIC_BUILD=OFF -DPBMC_USE_GLPK=ON \
    -DPBMC_GLPK_ROOT="$PBMC_GLPK_ROOT" .. \
  && make -j"$jobs" \
  && cp -p pbmc ../bin-lp/

elif [ "$mode" = "dlp" ]; then
  : "${PBMC_GLPK_ROOT:?PBMC_GLPK_ROOT is required for an LP build}"
  echo "Create Makefile for Debug with GLPK..."
  cmake -DPBMC_GMP_ROOT="${PBMC_GMP_ROOT:-}" -DCMAKE_BUILD_TYPE=Debug -DPBMC_STATIC_BUILD=OFF -DPBMC_USE_GLPK=ON \
    -DPBMC_GLPK_ROOT="$PBMC_GLPK_ROOT" .. \
  && make -j"$jobs" \
  && cp -p pbmc ../bin-debug-lp/

else
  echo "unknown build mode: $mode" >&2
  exit 2
fi
