# Market maker

C++20 service for off-chain pricing and on-chain quote updates.
Prints Binance Spot best bid/ask quotes or an HTTP JSON-RPC response.

Set endpoints in `src/config.hpp` (defaults: Binance ETHUSDT and Anvil at `http://anvil:8545`).

`BinanceGateway` owns the WebSocket client. Its raw `/ws/<symbol>@bookTicker` URL
selects the subscription. `run()` delivers owning `QuoteUpdate` and `ConnectionEvent`
values directly to the callback on the I/O thread; callbacks may call `stop()`.
Keep the gateway alive until `run()` completes. Prices and quantities retain their
exact decimal strings. `received_at` is local monotonic time.

Connection loss reconnects with capped backoff. Invalid messages, rejected
handshakes, and callback exceptions terminate `run()`. `connected` describes the
transport; wait for a quote before using prices, and invalidate them on
`disconnected` or `stopped`. Observe `run()` failures as well.

## Build and run

Inside `dev`, from the repository root:

```sh
./scripts/dev/build-market-maker.sh
./build/market-maker/market-maker
```

To request `eth_blockNumber` from Anvil:

```sh
./build/market-maker/market-maker --rpc
```

The build script checks formatting, builds the project, and runs `clang-tidy`.
Formatting violations fail the build; `clang-tidy` warnings are nonfatal.

## Tests

Tests use GoogleTest and local HTTP/WebSocket servers, including TLS.

```sh
ctest --test-dir build/market-maker --output-on-failure
```

## Code style

To apply formatting, run from the repository root inside `dev`:

```sh
rg --files -0 -g '*.cpp' -g '*.hpp' offchain/market-maker | xargs -0 clang-format -i
```
