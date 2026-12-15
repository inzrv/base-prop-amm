# Price replacement

Anvil can accept a replacement while a block builder has already selected
the original transaction. This scenario simulates that outcome and checks
how the market maker [tracks both attempts](../engine/publication.md).

## Run

From the repository root inside `dev`, run the scenario.

```sh
./tests/integration/price-replacement/run.sh
```

The test deploys a fresh [PriceFeed](../contracts/price-feed.md) on its own
Anvil and starts the market maker with a local Binance WebSocket feed.

## What the test checks

| Step | Expected behavior |
| --- | --- |
| Send a quote with midpoint 3,000 and mine a block | The market maker submits 3,000 at nonce `N`. |
| Withhold the transaction for a block with no new quote | The same hash stays pending. |
| Send quotes at 3,005 and 3,010, then withhold the original for another block | The market maker replaces the transaction once at nonce `N` with price 3,010. Both fee fields rise by 10%, rounded up in wei. |
| Drop the replacement, restore the original and mine it | The market maker confirms 3,000 and resubmits 3,010 at nonce `N + 1` with the initial fees, even without another quote. |
| Mine the next transaction | The contract stores 3,010 and the market maker sends no duplicate. |

Only the test runner manipulates the transaction pool. The market maker sees
an accepted replacement and a subsequent block containing the original.
The test checks that the replacement has no receipt. For the two successful
transactions it verifies receipts, `PriceUpdated` events, prices and the
publisher nonce.

Compare `attempts` and `transactions` in the
[run artifacts](overview.md#options-and-results) to see which hashes landed.
