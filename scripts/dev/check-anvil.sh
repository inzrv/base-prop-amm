#!/bin/sh
set -eu

for tool in curl jq; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        printf 'Missing %s. Rebuild the dev container.\n' "$tool" >&2
        exit 1
    fi
done

rpc_url="${ANVIL_RPC_URL:-http://anvil:8545}"

if ! response=$(curl --silent --show-error --fail \
    --connect-timeout 3 --max-time 10 \
    --header 'Content-Type: application/json' \
    --data '{"jsonrpc":"2.0","method":"eth_blockNumber","params":[],"id":1}' \
    "$rpc_url"); then
    echo "Anvil RPC request failed. Check the anvil service on the host." >&2
    exit 1
fi

if ! block_number=$(printf '%s\n' "$response" | jq --exit-status --raw-output --slurp '
    select(length == 1) | .[0]
    | select(type == "object")
    | select(.jsonrpc == "2.0" and .id == 1 and (has("error") | not))
    | .result
    | select(type == "string")
    | select(test("^0x[0-9a-fA-F]+$"))
' 2>/dev/null); then
    echo "Anvil RPC did not return a valid block number." >&2
    exit 1
fi

printf 'Anvil RPC is reachable (block %s).\n' "$block_number"
