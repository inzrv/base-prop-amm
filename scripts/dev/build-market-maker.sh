#!/bin/sh
set -eu

for tool in cmake ninja c++; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        printf 'Missing %s. Rebuild the dev container.\n' "$tool" >&2
        exit 1
    fi
done

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
build_dir="$repo_root/build/market-maker"

cmake -S "$repo_root/offchain/market-maker" -B "$build_dir" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build "$build_dir" --parallel
