#!/bin/sh
set -eu

cd "$(dirname -- "$0")/.."
exec python3 -B tests/integration/run_all.py "$@"
