# Market maker

C++20 service for off-chain pricing and on-chain quote updates.
Receives Binance Spot best bid/ask quotes and Base block headers via `newHeads`.
Quote and block details are logged at `debug` level.
New heads wake a single publication coroutine; queued heads are coalesced to the latest.
When `base.account_address` is set, the publication step reads and logs that account's
nonce over HTTP at the processed block number, even without Binance quotes.
Omitting the address or setting it to `null` disables nonce queries. RPC failure stops
the application; automatic retry is not implemented. Transaction preparation,
signing, and transaction lifecycle management are not connected to this loop yet.

## Build and run

Inside `dev`, from the repository root:

```sh
./scripts/dev/build-market-maker.sh
./build/market-maker/market-maker
```

Connection settings are loaded once at startup from `offchain/market-maker/config.json`,
relative to the working directory. To use another file:

```sh
./build/market-maker/market-maker --config /path/to/config.json
```

The config requires `binance`, `base` (`http`, `websocket`, `reconnect`), and `logging` sections.
The supplied Base endpoints use Anvil at `anvil:8545` for both HTTP and WebSocket.

The build script checks formatting, builds the project, and runs `clang-tidy`.
Formatting violations fail the build; `clang-tidy` warnings are nonfatal.

## Tests

Tests use GoogleTest and local HTTP/WebSocket servers, including TLS.
Shared server and coroutine helpers live in [`tests/support`](tests/support/README.md).

```sh
ctest --test-dir build/market-maker --output-on-failure
```

## Code style

To apply formatting, run from the repository root inside `dev`:

```sh
rg --files -0 -g '*.cpp' -g '*.hpp' offchain/market-maker | xargs -0 clang-format -i
```
