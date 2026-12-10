#!/bin/sh
# Compatibility entry point: the complete, maintained sources are now bundled.
set -eu
cd "$(dirname "$0")"
for source in src/core/Main.cc src/preprocessor/TreeDecomposition.cc \
  src/utils/Options.cc src/ddnnf/DecisionTree.cc lib/roundingsat/Solver.cpp \
  lib/roundingsat/used_licenses/licenses.cpp lib/flow-cutter-pace17/CMakeLists.txt \
  lib/mpfr/mpreal.h lib/mtl/Vec.h; do
  if [ ! -f "$source" ]; then
    echo "Missing bundled source: $source. Restore it from this repository." >&2
    exit 1
  fi
done
echo 'PBMC sources are complete. Run make; no upstream download or overlay is needed.'
