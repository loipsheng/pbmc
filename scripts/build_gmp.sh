#!/bin/sh
# Build the bundled GNU tools without changing the system installation.
set -eu
repo_dir=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
prefix=${PBMC_DEPS_ROOT:-"$repo_dir/.deps/local"}
mkdir -p "$prefix"
prefix=$(CDPATH= cd -- "$prefix" && pwd)
jobs=${JOBS:-2}

for command in cc c++ make tar xz sha256sum; do
  if ! command -v "$command" >/dev/null 2>&1; then
    echo "Missing build tool: $command. On Ubuntu/Debian install build-essential xz-utils." >&2
    exit 1
  fi
done

verify() {
  printf '%s  %s\n' "$2" "$repo_dir/utils/archives/$1" | sha256sum -c -
}
verify m4-1.4.19.tar.xz 63aede5c6d33b6d9b13511cd0be2cac046f2e70fd0a07aa9573a04a82783af96
verify gmp-6.2.0.tar.xz 258e6cd51b3fbdfc185c716d55f82c08aff57df0c6fbd143cf6ed561267a1526

if [ ! -x "$prefix/bin/m4" ]; then
  source_dir="$repo_dir/.deps/build/m4-1.4.19"
  mkdir -p "$source_dir"
  if [ ! -x "$source_dir/configure" ]; then
    tar -xJf "$repo_dir/utils/archives/m4-1.4.19.tar.xz" -C "$source_dir" --strip-components=1
  fi
  # Separate build directories permit a different install prefix later.
  build_dir="$prefix/build/m4-1.4.19"
  mkdir -p "$build_dir"
  (cd "$build_dir"
    "$source_dir/configure" --prefix="$prefix"
    make -j"$jobs"
    make install)
fi
"$prefix/bin/m4" --version | head -n 1

if [ -f "$prefix/.pbmc-gmp-6.2.0.checked" ] && \
   [ -f "$prefix/include/gmpxx.h" ] && [ -f "$prefix/lib/libgmpxx.a" ] && \
   [ -f "$prefix/lib/libgmp.a" ]; then
  echo "Checked GMP 6.2.0 is already available in $prefix"
  exit 0
fi
source_dir="$repo_dir/.deps/build/gmp-6.2.0"
mkdir -p "$source_dir"
if [ ! -x "$source_dir/configure" ]; then
  tar -xJf "$repo_dir/utils/archives/gmp-6.2.0.tar.xz" -C "$source_dir" --strip-components=1
fi
build_dir="$prefix/build/gmp-6.2.0"
mkdir -p "$build_dir"
(cd "$build_dir"
  M4="$prefix/bin/m4" "$source_dir/configure" --prefix="$prefix" \
    --enable-cxx --enable-shared --enable-static
  make -j"$jobs"
  make check -j"$jobs"
  make install)
test -f "$prefix/include/gmp.h"
test -f "$prefix/include/gmpxx.h"
test -f "$prefix/lib/libgmp.a"
test -f "$prefix/lib/libgmpxx.a"
touch "$prefix/.pbmc-gmp-6.2.0.checked"
echo "GMP 6.2.0 (including C++ support) built and checked in $prefix"
