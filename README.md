# Base Prop AMM

An experimental proprietary automated market maker for Base, built with C++20
and Solidity. The project explores how to price swaps using live exchange data
while accounting for inventory risk, transaction latency and gas costs.

The prototype turns Binance Spot ETH/USDC quotes into fixed bids and asks
for a [WETH/USDC pool](docs/contracts/fixed-price-pool.md) on Anvil.
Each quote has a shared volume limit and an expiry. In publication mode
the engine signs transactions, replaces pending updates and tracks receipts.
The [default configuration](offchain/market-maker/config.json) only watches
ETH/USDT quotes and block headers.

## Quick start

Run all four integration scenarios with isolated Anvil nodes and simulated quotes.

```sh
docker compose run --rm --build dev ./tests/run-all.sh
```

See the [quick start](docs/getting-started/quick-start.md) for expected results
or the [development guide](docs/getting-started/development.md) to use live
Binance data and a local Base fork.

## Documentation

The local site uses [Docs Kit](https://github.com/inzrv/docs-kit). From the
repository root, initialize the submodule and start the preview.

```sh
git submodule update --init third_party/docs-kit
docker compose up -d --build --wait docs
```

Open [the documentation](http://127.0.0.1:3000/).

- [Overview](docs/index.md)
- [Architecture](docs/architecture.md)
- [Roadmap](docs/research/roadmap.md)
- [Experiments](docs/research/experiments.md)
