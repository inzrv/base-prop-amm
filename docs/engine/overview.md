# Market maker

The C++20 market maker receives Binance Spot quotes and Base block headers.
It can observe both feeds, check an account nonce on each processed block,
or publish signed updates to [FixedPricePool](../contracts/fixed-price-pool.md)
or [PriceFeed](../contracts/price-feed.md).

## Build and run

Start the [development environment](../getting-started/development.md), then
run these commands from the repository root inside `dev`.

```sh
./scripts/dev/build-market-maker.sh
./build/market-maker/market-maker
```

The build script checks formatting, builds the project and runs `clang-tidy`.
Formatting errors stop the build. Warnings from `clang-tidy` are nonfatal.

The default configuration connects to the live Binance ETH/USDT feed and
the local Anvil service. Use `debug` logs to see quotes and block headers.
Press Ctrl+C to stop the engine.

## Configuration

The engine reads `offchain/market-maker/config.json` once at startup, relative
to the working directory. To use a different file, pass its path explicitly.

```sh
./build/market-maker/market-maker --config /path/to/config.json
```

| Section | Purpose |
| --- | --- |
| `binance` | WebSocket endpoint for the best bid and ask, plus reconnect settings. |
| `base` | HTTP endpoint for JSON-RPC, WebSocket endpoint for `newHeads` and reconnect settings. Both endpoints default to `anvil:8545`. |
| `logging` | Log level, console output and file rotation. The default file is `logs/market-maker.log`. |
| `publication` | Optional signing and fee settings. The default `null` disables transaction submission. |
| `publication.pool` | Optional full spread, WETH volume limit and quote lifetime. Selects the pool instead of the reference feed. |

With publication disabled, set `base.account_address` to read and log the
account nonce over HTTP at each processed block number. This works even
without Binance quotes. Omit the address or set it to `null` to skip these reads.

See [Engine architecture](architecture.md) for the event loop and
[Price publication](publication.md) to enable signing on local Anvil.

## Component tests

Run the GoogleTest suite from the repository root inside `dev` after building.

```sh
ctest --test-dir build/market-maker --output-on-failure
```

The tests use local HTTP and WebSocket servers, including TLS. See
[Test helpers](test-support.md) for shared fixtures and
[Integration tests](../testing/overview.md) for end-to-end scenarios.

## Code style

Apply the local formatting rules from the repository root inside `dev`.

```sh
rg --files -0 -g '*.cpp' -g '*.hpp' offchain/market-maker | xargs -0 clang-format -i
```
