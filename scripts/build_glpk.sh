#!/bin/sh

set -eu

repo_dir=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
archive="$repo_dir/AAAI_EDPLLSim/utils/glpk-4.65.tar.gz"
prefix=${GLPK_PREFIX:-"$repo_dir/.deps/glpk-4.65"}
jobs=${JOBS:-2}
source_dir="$repo_dir/.deps/build/glpk-4.65"
checksum=4281e29b628864dfe48d393a7bedd781e5b475387c20d8b0158f329994721a10

if [ -f "$prefix/include/glpk.h" ] && \
   { [ -f "$prefix/lib/libglpk.a" ] || [ -f "$prefix/lib64/libglpk.a" ]; }; then
  echo "GLPK 4.65 is already available in $prefix"
  exit 0
fi

if [ ! -f "$archive" ]; then
  echo "missing bundled GLPK archive: $archive" >&2
  exit 1
fi

printf '%s  %s\n' "$checksum" "$archive" | sha256sum -c -
mkdir -p "$source_dir" "$prefix"
if [ ! -x "$source_dir/configure" ]; then
  tar -xzf "$archive" -C "$source_dir" --strip-components=1
fi

cd "$source_dir"
./configure --prefix="$prefix" --disable-shared --enable-static
make -j"$jobs"
make install

if [ ! -f "$prefix/include/glpk.h" ]; then
  echo "GLPK header was not installed under $prefix" >&2
  exit 1
fi
if [ ! -f "$prefix/lib/libglpk.a" ] && [ ! -f "$prefix/lib64/libglpk.a" ]; then
  echo "GLPK static library was not installed under $prefix" >&2
  exit 1
fi

echo "GLPK 4.65 installed locally in $prefix"
