# Market maker

C++20 service for off-chain pricing and on-chain quote updates.
Currently prints Binance Spot best bid/ask quotes.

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

The config requires `binance` and `base.http` sections. The supplied Base endpoint
points to Anvil at `http://anvil:8545`.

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
