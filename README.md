# base-prop-amm

Proprietary AMM research and development on Base.

Status: scaffold, development container, and a local Base fork via Anvil.
The quoting model and implementation stack are undecided.

See [development](docs/development.md) for container commands and storage,
and [architecture](docs/architecture.md) for open design decisions.

## Layout

| Directory | Purpose |
| --- | --- |
| [`contracts/`](contracts/README.md) | On-chain code and tests |
| [`offchain/`](offchain/README.md) | Market data, quoting, inventory controls, contract updates |
| [`research/`](research/README.md) | Models, experiments, findings |
| [`tests/`](tests/README.md) | Cross-component tests |
| [`scripts/`](scripts/README.md) | Development utilities |
| `docs/` | Design and development notes |
