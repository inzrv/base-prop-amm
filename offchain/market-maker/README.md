# Market maker

C++20 service for off-chain pricing and on-chain quote updates.
Currently connects to a WebSocket and prints incoming messages to stdout.

Set the endpoint in `src/config.hpp` (default: Binance ETHUSDT).

## Build and run

Inside `dev`, from the repository root:

```sh
./scripts/dev/build-market-maker.sh
./build/market-maker/market-maker
```

## Tests

Tests use GoogleTest and run locally without an exchange connection.

```sh
ctest --test-dir build/market-maker --output-on-failure
```
