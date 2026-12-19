# Price replacement

This test simulates a block builder choosing the original transaction even
though the RPC node accepted a replacement. It uses the same funded
`LocalPool` as [local development](../contracts/fixed-price-pool.md#local-anvil-configuration).

Run from the repository root inside `dev`.

```sh
./tests/integration/price-replacement/run.sh
```

## What the test checks

| Step | Expected behavior |
| --- | --- |
| Publish update 100 at midpoint 3,000 | The engine quotes 2,998.50 / 3,001.50 at nonce `N`. |
| Mine a block without a new quote | The original transaction stays pending. |
| Send updates 101 and 102 | Only 102 replaces the original. Both fees rise by 10%, rounded up in wei. |
| Restore and mine the original | Update 100 wins. The replacement has no receipt. |
| Mine the next transaction | The engine has resubmitted 102 at nonce `N + 1` with initial fees. The pool quotes 3,008.495 / 3,011.505. |

The runner checks signed calldata, receipts, `QuoteUpdated` events, stored
prices, expiry and volume. Compare `attempts` with `transactions` in the
[run artifacts](overview.md#options-and-results) to see which hashes landed.
