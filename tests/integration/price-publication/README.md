# Price publication

Run inside `dev`, with Anvil running, its startup deployment complete, and no other
MM, pending transactions, interval mining, or process changing the chain:

```sh
./tests/integration/price-publication/run.sh
```

Use `--skip-build` as the first argument to reuse the binary. `--help` lists RPC,
binary, config, deployment metadata, timeout, and artifact options.

The test checks the deployment and empty transaction pool, snapshots Anvil and
disables automining. It runs MM with a local Binance WebSocket fixture and the
public first-account key in the child process environment.

1. Submit one price and replace it three times with the same nonce. Verify each
   signed transaction's calldata and both fee fields, rounded up by 10% in wei.
   Exactly one transaction must remain in the pool.
2. Mine three more blocks with newer quotes. At the replacement limit, MM must
   keep the last hash and nonce pending. The contract price must stay unchanged.
3. Mine the winning attempt, then the latest quote at the next nonce with the
   original fees. Check receipts, `PriceUpdated` events, stored prices and
   suppression of duplicate updates.

To delay inclusion, the test removes the pending transaction, pauses only its MM
child, mines one block and restores the signed bytes before resuming MM. This
ensures that each replacement competes with the previous transaction in Anvil.

Cleanup stops MM with SIGINT, drops outstanding test transactions, reverts the
snapshot and restores automining. It verifies the original height, price and nonce.
Each run saves the config, log and `result.json` with attempts, waiting blocks
and receipts under `build/test-results/price-publication/run-*/`.
