# Price publication

Run inside `dev`, with Anvil running, its startup deployment complete, and no other
MM, pending transactions, interval mining, or process changing the chain:

```sh
./tests/integration/price-publication/run.sh
```

Use `--skip-build` as the first argument to reuse the binary. `--help` lists RPC,
binary, config, deployment metadata, timeout, and artifact options.

The test uses the real Application and a local Binance WebSocket fixture. It:

- Verifies deployed bytecode, publisher, and contract precision.
- Requires an empty transaction pool (`txpool_status`, both `pending` and `queued`).
  Generated Base system transactions in the pending block do not count as pool entries.
- Sends known quotes and mines blocks manually.
- Mines three linked blocks without the first transaction, with a new quote before
  each block. Waits for MM to check each head and verifies the same pending hash and
  nonce, no additional submissions, and unchanged contract price and account nonce.
- Checks two EIP-1559 transactions from the Anvil deployer, successive nonces,
  successful receipts, exact `PriceUpdated` logs, and stored prices.
- Confirms that quotes arriving while a transaction is pending coalesce to the
  latest update and that the same update is not sent again.
- Checks clean MM shutdown on SIGINT.

No live Binance access is needed. The test uses Anvil's public first-account key
only in the child's environment. Generated config contains the environment name.

The test snapshots Anvil, disables automining, sends two updates, and mines six
blocks. To delay inclusion, it retains the first transaction's signed bytes,
removes it from the local pool, mines three blocks, and resubmits those same bytes.
The original transaction must then succeed before MM sends the latest quote.
Cleanup stops MM, drops any submitted transactions still pending, reverts
the snapshot, and restores the original automining setting. It verifies the old
block height, price, and account nonce. Run this scenario separately from others.

Artifacts: `build/test-results/price-publication/run-*/{config.json,market-maker.log,result.json}`.
`result.json` includes each waiting block and its pending hash, nonce, and quote update ID.
