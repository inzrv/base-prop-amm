# Fixed-price swaps

Run the scenario from the repository root inside `dev`.

```sh
./tests/integration/fixed-price-pool/run.sh
```

The test deploys mock WETH, mock USDC and a [fixed-price pool](../contracts/fixed-price-pool.md)
on a private Anvil node. The publisher deposits liquidity. A second account
trades against the engine's signed ETH/USDC quotes.

| Update ID | Check |
| --- | --- |
| 100 | Two buys execute at the same ask. A sale executes at the bid and uses the rest of the 1 WETH limit. A further buy reverts. |
| 101 | The new quote resets the limit. A buy succeeds one second before expiry and reverts at the deadline. |
| 102 | The publication itself arrives too late. Its transaction reverts and the stored quote stays unchanged. |
| 103 | The engine publishes a fresh quote at the next nonce without restarting. |

The test checks both accounts' balances and remaining volume after each trade.
Inspect `attempts`, `transactions`, `swaps` and `expired_submission` in the run's `result.json`.
See [test options and results](overview.md#options-and-results) for artifact paths.
