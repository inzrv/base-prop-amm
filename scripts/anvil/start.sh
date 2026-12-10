#!/bin/sh
# Run by Compose inside the anvil container.
set -eu

: "${BASE_RPC_URL:?BASE_RPC_URL must be set}"

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
deployment_dir="$repo_root/build/anvil"
deployment_file="$deployment_dir/price-feed.json"
rpc_port="${ANVIL_LISTEN_PORT:-8545}"
rpc_url="http://127.0.0.1:$rpc_port"
# Anvil's first unlocked development account; no private key is needed.
publisher=0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266

set -- --host 0.0.0.0 --port "$rpc_port" \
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

mkdir -p "$deployment_dir"
# A previous process's deployment must not mark the new fork as ready.
rm -f "$deployment_file" "$deployment_file.tmp"

anvil_pid=
deploy_pid=
cleanup() {
    trap - EXIT INT TERM
    if [ -n "$deploy_pid" ]; then
        kill "$deploy_pid" 2>/dev/null || true
        wait "$deploy_pid" 2>/dev/null || true
    fi
    if [ -n "$anvil_pid" ]; then
        kill "$anvil_pid" 2>/dev/null || true
        wait "$anvil_pid" 2>/dev/null || true
    fi
    rm -f "$deployment_file.tmp"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

anvil "$@" &
anvil_pid=$!

attempt=0
until cast block-number --rpc-url "$rpc_url" --rpc-timeout 1 >/dev/null 2>&1; do
    if ! kill -0 "$anvil_pid" 2>/dev/null; then
        echo "Anvil exited before its RPC became ready" >&2
        exit 1
    fi
    attempt=$((attempt + 1))
    if [ "$attempt" -ge 60 ]; then
        echo "Timed out waiting for Anvil RPC" >&2
        exit 1
    fi
    sleep 1
done

printf 'Deploying PriceFeed to local Anvil...\n'
forge create --root "$repo_root/contracts" src/PriceFeed.sol:PriceFeed \
    --rpc-url "$rpc_url" --unlocked --from "$publisher" \
    --broadcast --timeout 60 --json > "$deployment_file.tmp" &
deploy_pid=$!
if wait "$deploy_pid"; then
    deploy_pid=
else
    deploy_status=$?
    deploy_pid=
    printf 'PriceFeed deployment failed (exit %s):\n' "$deploy_status" >&2
    # Forge writes JSON errors to stdout as well as deployment results.
    cat "$deployment_file.tmp" >&2
    exit "$deploy_status"
fi
if [ ! -s "$deployment_file.tmp" ]; then
    echo "Forge completed without deployment metadata" >&2
    exit 1
fi
mv "$deployment_file.tmp" "$deployment_file"
printf 'PriceFeed deployment: %s\n' "$deployment_file"
cat "$deployment_file"
printf '\n'

wait "$anvil_pid"
