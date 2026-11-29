#!/bin/sh
set -eu

for tool in cmake ninja c++ clang-format clang-tidy run-clang-tidy; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        printf 'Missing %s. Rebuild the dev container.\n' "$tool" >&2
        exit 1
    fi
done

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
source_dir="$repo_root/offchain/market-maker"
build_dir="$repo_root/build/market-maker"

printf 'Checking C++ formatting...\n'
find "$source_dir/src" "$source_dir/tests" -type f \
    \( -name '*.cpp' -o -name '*.hpp' \) \
    -exec clang-format --dry-run --Werror {} +

cmake -S "$source_dir" -B "$build_dir" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build "$build_dir" --parallel

printf 'Running clang-tidy...\n'
run-clang-tidy -p "$build_dir"
