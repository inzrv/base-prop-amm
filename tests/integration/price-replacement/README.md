# Price replacement

Run from the repository root inside `dev`.

```sh
./tests/integration/price-replacement/run.sh
```

The test deploys the same `LocalPool` as the development container. Anvil
accepts a replacement, then mines the original. The test verifies both quotes,
their deadlines and the publisher's next nonce. See the
[scenario details](../../../docs/testing/price-replacement.md).
