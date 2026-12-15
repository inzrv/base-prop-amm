# Price replacement

```sh
./tests/integration/price-replacement/run.sh
```

The test deploys a fresh `PriceFeed` on its own Anvil and starts MM with a local
Binance WebSocket feed. It checks recovery when the original transaction wins
after Anvil accepts a replacement.

| Step | Expected result |
| --- | --- |
| Send quote 3000 and mine a block | MM submits 3000 at nonce N. |
| Withhold it for a block with no new quote | The same hash stays pending. |
| Send 3005 and 3010, then withhold the original for another block | MM replaces the transaction once at nonce N with price 3010. Both fee fields rise by 10%, rounded up in wei. |
| Drop the replacement and mine the original | MM confirms 3000 and resubmits 3010 at nonce N + 1 with the initial fees, even without another quote. |
| Mine the next transaction | `PriceFeed` stores 3010 and MM sends no duplicate. |

The test verifies receipts, `PriceUpdated` events, prices and the publisher nonce.
See [shared options and results](../../README.md#options-and-results).
