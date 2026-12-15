# Price replacement

This test checks how the market maker (MM) recovers when Anvil accepts a
replacement but the original transaction wins.

Run from the repository root inside `dev` with `PriceFeed` deployed on Anvil.
Keep the transaction pool empty, disable interval mining and stop other writers.
The test supplies Binance quotes over a local WebSocket.

```sh
./tests/integration/price-replacement/run.sh
```

Use `--skip-build` first to reuse the existing binary. Run with `--help` for
RPC, deployment, timeout and output options.

| Step | Expected result |
| --- | --- |
| Send quote 3000 and mine a block | MM submits 3000 at nonce N. |
| Withhold the transaction for one block with no new quote | The same hash stays pending. |
| Send 3005 and 3010, then withhold the original for one more block | MM replaces the transaction once at nonce N with price 3010. Both `maxFeePerGas` and `maxPriorityFeePerGas` rise by 10%, rounded up in wei. |
| Mine the original transaction | MM confirms 3000 and resubmits 3010 at nonce N + 1 with the initial fees, even without another quote. |
| Mine the next transaction | `PriceFeed` stores 3010 and MM sends no duplicate. |

To withhold a transaction, the test pauses its MM process and mines a block
with the transaction removed from Anvil's pool. It restores the signed bytes
before resuming MM. To force the original to win, the test drops the accepted
replacement and mines the original. It checks receipts, `PriceUpdated` events,
stored prices and the account nonce.

Cleanup stops MM, drops pending test transactions, reverts the Anvil snapshot
and restores automining. Each run saves `config.json`, `market-maker.log` and
`result.json` under `build/test-results/price-replacement/run-*/`.
