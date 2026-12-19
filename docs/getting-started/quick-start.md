# Quick start

Run the market maker on a local blockchain. The tests supply quotes, mine
blocks and verify price updates and WETH/USDC swaps with mock tokens.

## Prerequisites

**Docker with Compose** is the
only software you need on the host.

## Run the integration suite

From the repository root on the host, run the following command.

```sh
docker compose run --rm --build dev ./tests/run-all.sh
```

The runner builds the C++ engine and contracts once inside `dev`, then starts
a fresh Anvil node and market maker for each scenario.

## Check the result

Look for this line at the end of the output.

```text
Passed 4/4 integration scenarios
```

The [block delivery test](../testing/anvil-market-maker.md) checks that the
engine receives linked headers. The two price tests verify what happens when
a transaction [waits for inclusion](../testing/price-publication.md) or
[beats its own replacement](../testing/price-replacement.md).
The [swap test](../testing/fixed-price-pool.md) checks fixed prices, volume
limits and recovery from an expired publication.

## Inspect a run

The runner prints the path to each run's artifacts. They persist in the
`dev-build` volume after the container exits. For example, open a shell and
inspect the most recent price replacement run.

```sh
docker compose run --rm dev bash
```

Inside the container, read the engine log and the test result.

```sh
run=$(ls -td build/test-results/price-replacement/run-* | head -1)
cat "$run/market-maker.log"
jq . "$run/result.json"
```

Compare the transaction hashes in the log with the receipts in `result.json`.
A replacement can be accepted while the original still wins.

To connect to live Binance quotes and a local Base fork, set up the
[development environment](development.md).

## Technology stack

The `dev` container provides the tools below. Forge downloads the pinned
Solidity compiler on the first contract build.

| Technology | Role in the project |
| --- | --- |
| **C++20** | The market maker uses coroutines to process quotes and blocks on one thread. |
| **Boost.Asio and Boost.Beast** | Handle asynchronous WebSocket streams and HTTP requests. |
| **OpenSSL and libsecp256k1** | OpenSSL provides TLS. libsecp256k1 signs Ethereum transactions. |
| **Solidity 0.8.30** | Implements `FixedPricePool` and `PriceFeed`. |
| **Foundry · Anvil** | Runs a local blockchain where each test controls block production. |
| **Foundry · Forge and Cast** | Forge builds and tests contracts. Cast queries the node and reads contract state. |
| **GCC, CMake and Ninja** | Compile and link the engine and its tests. |
| **GoogleTest and Python 3** | GoogleTest runs C++ component tests. Python coordinates the integration scenarios. |
| **spdlog** | Records quotes, block headers and transaction timings. |
