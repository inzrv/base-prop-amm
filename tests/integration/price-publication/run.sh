#!/bin/sh
# Run inside dev with its Anvil service running and idle.
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
cd "$repo_root"

case "${1:-}" in
    --skip-build) shift ;;
    --help|-h)
        printf 'Launcher option: --skip-build (first argument) uses an existing binary.\n\n'
        exec python3 tests/integration/price-publication/test.py --help
        ;;
    *) ./scripts/dev/build-market-maker.sh ;;
esac

exec python3 tests/integration/price-publication/test.py "$@"
