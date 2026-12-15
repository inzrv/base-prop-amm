# Tests

## Integration tests

Run inside `dev`, with the Compose `anvil` service running and idle.
Python 3.9+ is required; it is included in the dev image.

Run each scenario separately through its `run.sh`. Use `--skip-build` for an
existing build and `--help` for options. Shared Anvil state and MM lifecycle
between scenarios still need to be defined.

| Test | Checks | Run individually |
| --- | --- | --- |
| [Anvil + market maker](integration/anvil-market-maker/README.md) | Block delivery over WebSocket, Application HTTP nonce queries, and graceful shutdown | `./tests/integration/anvil-market-maker/run.sh` |
| [Price publication](integration/price-publication/README.md) | Same-nonce replacements, 10% fee bumps, three blocks at the limit, receipts, events and stored prices | `./tests/integration/price-publication/run.sh` |
| [Price replacement](integration/price-replacement/README.md) | The original transaction wins after Anvil accepts a replacement. MM publishes the latest quote at the next nonce | `./tests/integration/price-replacement/run.sh` |

Both price tests use [support/publication.py](integration/support/publication.py)
for the local quote feed, Anvil snapshots and MM startup and shutdown.

## Adding a test

Create `integration/<name>/` with these three files:

- `run.sh`: executable launcher; resolve the repository root independently of
  the working directory, support `--help` and `--skip-build`, then `exec` Python.
- `test.py`: test logic, timeouts, process cleanup, and a nonzero exit on failure.
- `README.md`: required initial state, checks, chain changes, process cleanup,
  options, and artifact paths.

Add the test to the table above.
Keep generated files under `build/test-results/<name>/`.

## C++ component tests

[GoogleTest tests](../offchain/market-maker/tests) stay with the market maker.
They use local servers:

```sh
ctest --test-dir build/market-maker --output-on-failure
```

## Contract tests

[Foundry tests](../contracts/README.md#tests) check price updates, events, and publisher access.
From the host, with the Anvil container running:

```sh
docker compose exec anvil forge test --root /workspace/base-prop-amm/contracts
```
