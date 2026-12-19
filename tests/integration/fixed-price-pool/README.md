# Fixed-price pool

Run from the repository root inside `dev`.

```sh
./tests/integration/fixed-price-pool/run.sh
```

The test deploys mock WETH and USDC and funds a fresh pool on a private Anvil
node. MM receives simulated ETH/USDC quotes and publishes a 10 bps total spread.
Two buys and one sale share a 1 WETH limit. The next quote resets that limit.
The same buy succeeds one second before expiry and reverts at the deadline.

The test checks both accounts' balances after every swap. The run's
`result.json` records quote and swap transaction hashes.

A late publication reverts. MM recovers with a fresh quote at the next nonce.
See the [scenario details](../../../docs/testing/fixed-price-pool.md).
