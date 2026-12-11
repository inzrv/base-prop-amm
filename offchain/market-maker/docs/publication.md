# Price publication

`Application` publishes `floor((bid + ask) / 2 * 10^8)` through
`PriceFeed.updatePrice(uint256)`. Decimal arithmetic is exact; fractions below the
contract's precision are rounded down. The pair is the configured Binance symbol
(for example, ETH/USDT); no currency conversion is performed.

## Local Anvil configuration

The default `publication: null` keeps MM in observation mode. To enable publishing,
replace it with this object, using `deployedTo` from `build/anvil/price-feed.json`
and the chain ID returned by `eth_chainId` (expressed as a decimal integer):

```json
{
  "contract_address": "0x1111111111111111111111111111111111111111",
  "chain_id": 8453,
  "private_key_env": "MM_PRIVATE_KEY",
  "symbol": "ETHUSDT",
  "gas_limit": 100000,
  "max_fee_per_gas": 2000000000,
  "max_priority_fee_per_gas": 1000000,
  "max_quote_age_ms": 5000
}
```

The contract address above is a placeholder. Fee values are wei per gas, both
positive, with priority fee no greater than max fee. Fees and gas are fixed;
there is no automatic fee estimation. The key is read from the named environment
variable, never from JSON. For the default local Anvil deployer:

```sh
export MM_PRIVATE_KEY=0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80
./build/market-maker/market-maker
```

This is Anvil's public development key. MM derives its address and checks chain ID,
`publisher()` and `DECIMALS()` before sending. `base.account_address` may remain
`null`; if supplied, it must match the key. Use one MM instance and an account with
no outstanding transactions; do not share that account with another sender.
Publication needs new heads. Idle Anvil does not produce periodic blocks; mine a
block after a quote arrives, or enable interval mining. The integration test
controls block production itself.

## Transaction lifecycle

- A new head wakes the publication coroutine. It checks the pending receipt before
  preparing another update, even if Binance is disconnected.
- After RPC waits, it takes the latest quote, checks its symbol and age, and signs
  an EIP-1559 call using the node's `pending` nonce. An unchanged quote update ID
  is not published again after successful inclusion.
- Signed bytes and their hash are retained in memory before submission. A lost
  transport response leaves the transaction pending; later heads trigger receipt
  queries for that hash. There is no automatic resubmission or replacement.
- A successful receipt permits the next update. A reverted receipt, node rejection,
  invalid response, or other RPC failure stops MM. A pending transaction without a
  receipt continues to block publication.

Info logs include `submitting`, `accepted`, and `included`. `quote_age_us` measures
local quote receipt to submission start; `elapsed_ms` measures submission start to
receipt observation. Node acceptance does not imply inclusion or finality.

Pending state is not persisted across restarts. Reorg recovery and confirmation
depth are not implemented. Reconcile outstanding transactions before restarting;
this first version is intended for the local Anvil workflow.

The [integration test](../../../tests/integration/price-publication/README.md)
checks signed transactions, ordered nonces, events, and contract state.
