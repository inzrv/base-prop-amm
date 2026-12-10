# Architecture

The off-chain market maker uses C++20. Contracts use Solidity and Foundry.
`PriceFeed` stores a price and emits update events; the AMM interface and quote
model are undecided.

| Component | Proposed responsibility |
| --- | --- |
| Contracts | Custody, balance accounting, swap execution, limits |
| Market maker | Market data, pool state, pricing, publication decisions, transaction management |

## Open decisions

- Initial token pair, reference price source, inventory limits.
- Quote model, spread, inventory adjustment.
- On-chain versus off-chain calculations; parameter delivery and freshness checks.
- Behavior under stale prices, failed updates, or depleted inventory.
