# Anvil + market maker

```sh
./tests/integration/anvil-market-maker/run.sh
./tests/integration/anvil-market-maker/run.sh --skip-build --blocks 3 --timeout 20
```

The test starts a private Anvil and MM with Binance disconnected and publication
disabled. After the `newHeads` subscription succeeds, it mines one block at a time
and checks the number, hash and parent hash logged by MM. Each HTTP nonce query
must match an independent RPC read at the same block before the next block is mined.
MM must stop cleanly on SIGINT.

`--blocks` defaults to two. `--address` selects the account, defaulting to Anvil's
first account. The test sends no transactions. See [shared options and results](../../README.md#options-and-results).
