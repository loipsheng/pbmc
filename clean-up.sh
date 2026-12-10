#!/bin/sh
# Compatibility entry point: source directories are maintained, never generated.
set -eu
cd "$(dirname "$0")"
exec ./clean.sh
