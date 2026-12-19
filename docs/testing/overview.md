# Testing overview

The integration suite runs the C++ market maker against real Anvil nodes.
It controls block production and exchange data, so you can test transaction
ordering without a live exchange or an external RPC endpoint.

## Run the suite

Run from the repository root in the [dev container](../getting-started/development.md).
Rebuild older dev images to install Foundry v1.10.0. The first contract build
may download Solidity 0.8.30.

```sh
./tests/run-all.sh
```

The runner builds the market maker and contracts once, runs the scenarios
sequentially in separate processes and reports any failures. A successful
run ends with `Passed 4/4 integration scenarios`.

| Scenario | What it verifies |
| --- | --- |
| [Block delivery](anvil-market-maker.md) | Linked block headers, HTTP nonce queries and clean shutdown |
| [Price publication](price-publication.md) | Fee increases, replacement limit, receipts, events and stored prices |
| [Price replacement](price-replacement.md) | Pool quote, expiry and volume when the original transaction wins |
| [Fixed-price swaps](fixed-price-pool.md) | Token balances, bid and ask, shared volume, expiry and recovery after a late publication |

To rerun one scenario with the existing build, use its launcher.

```sh
./tests/integration/price-publication/run.sh --skip-build
```

## Isolation

Each scenario starts its own Anvil node and market maker (MM). The operating
system assigns loopback ports to Anvil and the mock exchange, so individual
launchers can run concurrently. The Compose `anvil` service can be running or
stopped.

```mermaid
flowchart TB
    subgraph Dev["Dev container"]
        subgraph Publication["Price publication"]
            T1["Test 1"] --> M1["MM 1"]
            T1 --> A1["Anvil 1"]
            T1 --> B1["Binance mock 1"]
            M1 --> A1
            M1 --> B1
        end
        subgraph Replacement["Price replacement"]
            T2["Test 2"] --> M2["MM 2"]
            T2 --> A2["Anvil 2"]
            T2 --> B2["Binance mock 2"]
            M2 --> A2
            M2 --> B2
        end
    end
    subgraph Manual["Anvil container"]
        A["Anvil for manual development"]
    end

    classDef engine fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef anvil fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef exchange fill:#fef3c7,stroke:#d97706,color:#78350f
    class M1,M2 engine
    class A1,A2 anvil
    class B1,B2 exchange
```

The delayed inclusion test uses [PriceFeed](../contracts/price-feed.md).
The replacement race uses a funded local pool. The swap test deploys
[FixedPricePool](../contracts/fixed-price-pool.md) and funds it through
`deposit`. All three receive quotes from a local WebSocket server. The block
delivery test keeps Binance disconnected and disables publication.

## Fork a specific block

By default, Anvil starts at block zero with Base Denim rules, chain ID
`31337` and manual mining. The runner ignores `ANVIL_RPC_URL`, `BASE_RPC_URL`
and the Compose deployment file.

For a fork, set `BASE_RPC_URL` and `BASE_FORK_BLOCK` in your shell and pass
both values explicitly. Choose a block compatible with Denim and an upstream
that serves state at that height.

```sh
./tests/run-all.sh --skip-build --fork-url "$BASE_RPC_URL" --fork-block "$BASE_FORK_BLOCK"
```

The fork keeps chain ID `31337`. All writes go to the private Anvil instance.

## Options and results

| Option | Behavior |
| --- | --- |
| `--skip-build` | Reuse the market maker and existing bytecode. Price tests build missing bytecode on demand. Omit this flag after changing C++ or Solidity. |
| `--binary` | Select a market maker executable. |
| `--config` | Select a configuration template. The runner copies it and sets local endpoints and debug logging. |
| `--timeout` | Limit each startup, RPC, wait and shutdown to the given number of seconds. The default is 15. |
| `--output-dir` | Choose the parent directory for run artifacts. The suite adds a subdirectory per scenario. |
| `--help` | List the options supported by the selected launcher. |

On success, failure, timeout or Ctrl+C, the runner stops its children, closes
sockets and removes temporary node data. The runner prints the artifact path
for each scenario, by default `build/test-results/<scenario>/run-*/`.

- `result.json` records the outcome, duration and scenario checks.
- `market-maker.log` captures the engine's debug output.
- `config.json` shows the exact settings used for that run.

Early failures may only produce `result.json`. Compiled contract artifacts
remain in `build/integration/contracts/`.

## Component tests

After building the market maker, run its GoogleTest suite and the Solidity
tests from the repository root inside `dev`.

```sh
ctest --test-dir build/market-maker --output-on-failure
forge test --root contracts --out "$PWD/build/integration/contracts/out" \
  --cache-path "$PWD/build/integration/contracts/cache"
```

See [C++ test support](../engine/test-support.md) for the local server fixtures.

## Adding a scenario

1. Create `tests/integration/<name>/` with an executable `run.sh`, a `test.py`
   and a short `README.md`. The suite discovers launchers automatically.
2. Use `environment.run` from `tests/integration/support/environment.py` for
   the private node and `with env.market_maker(...)` for each engine launch.
   Price scenarios can reuse `tests/integration/support/publication.py`.
3. Document the scenario in `docs/testing/`, link to it from the scenario
   README and add it to the table above. Add the page to the **Testing**
   category in the `sidebar` array in `docs.config.js`.
