# Market maker

C++20 service for off-chain pricing and on-chain quote updates.
Connects to a WebSocket or sends an HTTP JSON-RPC request and prints the response.

Set endpoints in `src/config.hpp` (defaults: Binance ETHUSDT and Anvil at `http://anvil:8545`).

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
