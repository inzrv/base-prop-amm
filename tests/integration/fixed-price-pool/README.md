# Fixed-price pool

Run from the repository root inside `dev`.

```sh
./tests/integration/fixed-price-pool/run.sh
```

Two buys and one sale share a 1 WETH limit. The test checks token balances,
expiry and recovery after a late publication. See the
[scenario details](../../../docs/testing/fixed-price-pool.md).
