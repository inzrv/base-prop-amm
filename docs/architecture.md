# Preliminary architecture

Status: initial project structure. The responsibilities below are tentative;
specific interfaces and technologies have not been selected yet.

## Components

| Component | Proposed responsibility |
| --- | --- |
| Contracts | Hold and account for funds, execute swaps, and enforce limits |
| Off-chain code | Ingest external data, calculate prices and parameters, and submit updates |
| Research | Evaluate quoting models, inventory behavior, and strategy performance |
| Integration tests | Verify the complete flow from parameter updates to swaps |

## Open questions

- Which trading pair and reference price source should the first prototype use?
- How are quotes, spreads, and inventory adjustments calculated?
- Which calculations run in contracts and which run off-chain?
- How are quoting parameters delivered to contracts, and how is their freshness checked?
- Which limits apply when prices are stale, updates fail, or inventory is depleted?
- Which languages and tools are needed for implementation and testing?

Record decisions here as they are made, including the reasons for each choice.
