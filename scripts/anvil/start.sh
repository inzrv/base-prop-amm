#!/bin/sh
# Run by Compose inside the anvil container.
set -eu

: "${BASE_RPC_URL:?BASE_RPC_URL must be set}"

set -- --host 0.0.0.0 --port 8545 \
    --fork-url "$BASE_RPC_URL" \
    --hardfork "${BASE_HARDFORK:-base:Denim}"

if [ -n "${BASE_FORK_BLOCK:-}" ]; then
    case "$BASE_FORK_BLOCK" in
        *[!0-9]*)
            echo "BASE_FORK_BLOCK must be a non-negative decimal block number" >&2
            exit 1
            ;;
    esac
    set -- "$@" --fork-block-number "$BASE_FORK_BLOCK"
fi

exec anvil "$@"
