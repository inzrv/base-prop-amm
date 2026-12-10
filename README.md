# base-prop-amm

Proprietary AMM research and development on Base.

Status: scaffolds, development container, and a local Base fork via Anvil.
The market maker uses C++20. Solidity contracts use Foundry; Anvil deploys a
minimal `PriceFeed` at startup. The quoting model is undecided.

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
