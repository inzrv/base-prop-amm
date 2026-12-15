# Price publication

This scenario checks the [replacement policy](../engine/publication.md) when
a price update remains pending through multiple blocks. The market maker must
respect the replacement limit and publish the latest quote after inclusion.

## Run

From the repository root inside `dev`, run the scenario.

```sh
./tests/integration/price-publication/run.sh
```

The test deploys a fresh [PriceFeed](../contracts/price-feed.md) on its own
Anvil. It starts the market maker with a local Binance WebSocket feed and
the first Anvil account.

## What the test checks

| Stage | Expected behavior |
| --- | --- |
| Submit the first price | The market maker submits a price of 71 at nonce `N`. |
| Send three newer quotes | Prices 81, 91 and 101 replace the pending transaction at nonce `N`. Each replacement raises both fee fields by 10%, rounded up in wei. |
| Withhold the last attempt for three more blocks | Quotes with midpoints 151, 176 and 201 arrive. The pending hash and nonce stay the same and the stored price remains zero. |
| Mine the winning attempt | The contract stores 101. The market maker submits 201 at nonce `N + 1` with the initial fees. |
| Mine the next transaction | The contract stores 201. The market maker sends no duplicate. |

For each submission the test checks calldata, fees and the single pending
transaction. For each inclusion it checks the receipt, `PriceUpdated` event,
stored price and publisher nonce.

## How inclusion is delayed

The test temporarily removes the pending transaction from Anvil's pool,
pauses its market maker, mines a block and restores the signed bytes.
When the market maker resumes, the previous attempt is back in the pool
and competes with any replacement.

The [run artifacts](overview.md#options-and-results) include `attempts`,
`waiting_blocks` and confirmed `transactions` with receipts in `result.json`.
