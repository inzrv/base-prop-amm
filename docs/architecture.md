# Architecture

Proposed boundaries; interfaces and stack are undecided.

| Component | Proposed responsibility |
| --- | --- |
| Contracts | Custody, balance accounting, swap execution, limits |
| Off-chain code | Market data, quote calculation, parameter updates |

## Open decisions

- Initial token pair, reference price source, inventory limits.
- Quote model, spread, inventory adjustment.
- On-chain versus off-chain calculations; parameter delivery and freshness checks.
- Behavior under stale prices, failed updates, or depleted inventory.
- Languages, frameworks, testing tools.
