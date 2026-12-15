# Tests

## Integration tests

Run from the repository root inside `dev`. Rebuild the dev container once to
install Foundry v1.10.0. The first contract build may download Solidity 0.8.30.

```sh
./tests/run-all.sh
./tests/integration/price-publication/run.sh --skip-build
```

The suite builds MM and the contracts once, runs each scenario in a separate
process, and reports all failures. Individual launchers can run concurrently.

| Scenario | Checks |
| --- | --- |
| [anvil-market-maker](integration/anvil-market-maker/README.md) | Linked block headers, HTTP nonce queries and shutdown |
| [price-publication](integration/price-publication/README.md) | Fee increases, replacement limit, receipts, events and stored prices |
| [price-replacement](integration/price-replacement/README.md) | Recovery when the original transaction wins after a replacement |

## Isolation

Each scenario starts its own Anvil and market maker (MM) inside `dev`.
The OS assigns loopback ports. Price tests deploy a fresh `PriceFeed` and
serve quotes over a local WebSocket. The block test keeps Binance disconnected.
The Compose `anvil` service can be running or stopped.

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
```

By default, Anvil starts at block zero with Base Denim rules, chain ID
`31337` and manual mining. Tests ignore `ANVIL_RPC_URL`, `BASE_RPC_URL` and
the Compose deployment file. To fork Base at a specific block, pass both
options explicitly. All writes still go to the private node.

```sh
./tests/run-all.sh --skip-build --fork-url "$BASE_RPC_URL" --fork-block "$BASE_FORK_BLOCK"
```

Use a block compatible with Denim and an upstream that serves its state.
The test chain ID stays `31337` in fork mode.

## Options and results

- `--skip-build` reuses MM and existing contract bytecode. A price test builds
  missing bytecode on demand. Omit the flag after changing C++ or Solidity.
- `--binary` and `--config` select the MM executable and configuration template.
  Each run writes a separate config with local endpoints and debug logging.
- `--timeout` sets the limit for each startup, RPC, wait and shutdown (15 seconds).
- `--output-dir` overrides the results directory. Use `--help` for scenario options.

On success, failure, timeout or Ctrl+C, the runner stops its children, closes
sockets and removes temporary node data. It keeps `config.json`,
`market-maker.log` and `result.json` in `build/test-results/<scenario>/run-*/`
when available. Compiled contract artifacts live in `build/integration/contracts/`.

## Adding a scenario

Create `integration/<name>/` with an executable `run.sh`, a `test.py` and a short
`README.md`. The suite discovers launchers automatically. Use
[environment.run](integration/support/environment.py) for the private node
and `with env.market_maker(...)` for each MM launch. Use the
[publication helpers](integration/support/publication.py) for price scenarios.
Add the scenario to the table above.

## Component tests

Run [GoogleTest](../offchain/market-maker/tests) and
[Foundry tests](../contracts/README.md#tests) inside `dev`.

```sh
ctest --test-dir build/market-maker --output-on-failure
forge test --root contracts --out "$PWD/build/integration/contracts/out" \
  --cache-path "$PWD/build/integration/contracts/cache"
```
