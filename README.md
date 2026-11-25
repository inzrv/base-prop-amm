# base-prop-amm

Research and development of a proprietary AMM on Base.

The repository currently contains the initial project structure. The quoting
model, contract architecture, and off-chain stack have not been selected yet.
There is no executable code or build workflow at this stage.

## Structure

| Directory | Purpose |
| --- | --- |
| [`contracts/`](contracts/README.md) | Smart contracts and their local tests |
| [`offchain/`](offchain/README.md) | Market data ingestion, quote calculation, and contract interaction |
| [`research/`](research/README.md) | Mathematical models, experiments, and research findings |
| [`tests/`](tests/README.md) | Integration scenarios across components |
| [`scripts/`](scripts/README.md) | Development and operational utilities |
| [`docs/`](docs/architecture.md) | System documentation and design decisions |

## Getting started

1. Define the first trading scenario: token pair, price source, and inventory limits.
2. Choose a quoting model and define the boundary between on-chain and off-chain logic.
3. Select development tools and implement a minimal end-to-end scenario with tests.

See [`docs/architecture.md`](docs/architecture.md) for preliminary component
boundaries and open questions.
