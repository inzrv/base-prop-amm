# Experiments and results

The following scenarios use controlled block production on Anvil.

| Scenario | Verified behavior |
| --- | --- |
| [Block delivery](../testing/anvil-market-maker.md) | The engine receives linked block headers and reads the correct account nonce at each tested block. |
| [Delayed inclusion](../testing/price-publication.md) | The engine replaces a pending transaction three times, raising both fee fields by 10% each time. It then waits three blocks without another replacement. |
| [Original transaction wins](../testing/price-replacement.md) | If the original update lands after a replacement was accepted, the engine republishes the latest bid and ask at the next nonce. The pool stores the winning quote and emits `QuoteUpdated`. |
| [Fixed-price swaps](../testing/fixed-price-pool.md) | Two buys and a sale consume a shared 1 WETH limit. Expired swaps and updates revert. A fresh quote restores trading. |

## Timing measurements

With [publication enabled](../engine/publication.md), the engine writes two
timing measurements to its log.

| Field | Interval |
| --- | --- |
| `quote_age_us` | Local quote receipt to transaction submission start, in microseconds |
| `elapsed_ms` | Transaction submission start to receipt observation, in milliseconds |

The integration suite controls block production. These measurements include
time spent waiting for the test to mine a block. Live Base latency, execution
costs and strategy PnL remain unmeasured.

## Recording an experiment

Keep experiment code and conclusions under `research/`. Record the question,
data source and period, parameters, command and result. Keep raw datasets in
`research/data/` and generated results in `research/output/`. Git ignores both
directories.
