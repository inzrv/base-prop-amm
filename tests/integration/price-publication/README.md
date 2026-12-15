# Price publication

```sh
./tests/integration/price-publication/run.sh
```

The test deploys a fresh `PriceFeed` on its own Anvil and starts MM with a local
Binance WebSocket feed and the first Anvil account.

1. Publish one price and replace it three times at the same nonce. Check the
   calldata, both fee fields raised by 10% and rounded up in wei, and the single
   pending transaction.
2. Mine three more blocks with newer quotes. At the replacement limit, MM must
   keep the last hash and nonce pending. The stored price must stay unchanged.
3. Mine the winning attempt, then the latest quote at the next nonce with the
   original fees. Check receipts, `PriceUpdated` events, prices and duplicate suppression.

To delay inclusion, the test removes the pending transaction, pauses its MM,
mines a block and restores the signed bytes before resuming MM. Each replacement
therefore competes with the previous transaction in Anvil.

See [shared options and results](../../README.md#options-and-results).
`result.json` records attempts, waiting blocks and receipts.
