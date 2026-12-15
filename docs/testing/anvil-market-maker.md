# Block delivery

This scenario checks that each Base block header received over WebSocket
triggers an HTTP nonce query at the same block height. The market maker
runs with Binance disconnected and publication disabled. It sends no
transactions.

## Run

From the repository root inside `dev`, run the default two-block scenario.

```sh
./tests/integration/anvil-market-maker/run.sh
```

To check three blocks with a 20-second timeout per operation, reuse the build.

```sh
./tests/integration/anvil-market-maker/run.sh --skip-build --blocks 3 --timeout 20
```

Use `--address` to check a different account. The default is Anvil's first account.

## What the test checks

1. Wait for the market maker to subscribe to `newHeads` on its private Anvil.
2. Mine one block and compare the logged number, hash and parent hash with
   the node's response. The parent must match the preceding block.
3. Read the account nonce independently with `eth_getTransactionCount` at that
   block number. Verify the logged block hash, address and nonce before mining
   the next block.
4. After the requested number of blocks, send SIGINT and verify a clean shutdown.

The [run artifacts](overview.md#options-and-results) include `expected_blocks`
and `nonce_checks` in `result.json`.
