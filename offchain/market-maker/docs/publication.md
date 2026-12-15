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
  "max_replacements": 3,
  "replacement_fee_cap_per_gas": 3000000000,
  "max_quote_age_ms": 5000
}
```

The contract address above is a placeholder. Each nonce starts at the configured
fees in wei per gas. Both must be positive, with priority fee no greater than max fee.
The gas limit is fixed. Two optional settings bound replacements.

- `max_replacements` defaults to 3 per nonce. Set it to 0 to wait for inclusion
  without replacing.
- `replacement_fee_cap_per_gas` limits the bumped max fee. It must be at least
  `max_fee_per_gas`. Omitting it leaves only the attempt limit and the uint64 bound.

MM reads the private key from the named environment variable. For local Anvil:

```sh
export MM_PRIVATE_KEY=0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80
./build/market-maker/market-maker
```

This is Anvil's public development key. MM derives its address and checks chain ID,
`publisher()` and `DECIMALS()` before sending. `base.account_address` may remain
`null`; if supplied, it must match the key. Use one MM instance and an account with
no outstanding transactions; do not share that account with another sender.
Publication needs new heads. Idle Anvil does not produce periodic blocks; mine a
block after a quote arrives, or enable interval mining. Each
[integration test](../../../tests/README.md) mines blocks on its own Anvil instance.

## Transaction lifecycle

1. On a new head, MM reads the account nonce at that block. With no outstanding
   publication, it signs the latest fresh quote using the node's `pending` nonce.
2. While the block nonce still matches the outstanding nonce, a higher quote
   update ID can trigger one replacement per later block. MM signs the new price
   with the same nonce. Both EIP-1559 fee fields increase independently to
   `ceil(previous * 110 / 100)` wei. At either limit MM waits for inclusion.
3. Once the block nonce advances, MM checks receipts from newest attempt to oldest,
   even if Binance is disconnected. It waits if receipts are missing. Only a
   successful receipt permits the next nonce. The winning update ID is recorded.

MM retains signed bytes and hashes before each submission. A lost response,
`nonce too low` or `replacement transaction underpriced` during replacement leaves
earlier attempts eligible for confirmation. Each submitted replacement counts
towards the limit. Other node rejections, reverted receipts and invalid responses
stop MM.

`max_quote_age_ms` applies at submission. An older attempt can still be mined.
If all attempts disappear from the pool after the limit, MM keeps waiting.

Info logs include `submitting`, `accepted`, and `included`. `quote_age_us` measures
local quote receipt to submission start; `elapsed_ms` measures submission start to
receipt observation. Node acceptance does not imply inclusion or finality.

Pending state is not persisted across restarts. Reorg recovery and confirmation
depth are not implemented. Reconcile outstanding transactions before restarting;
this first version is intended for the local Anvil workflow.

The [price publication test](../../../tests/integration/price-publication/README.md)
checks fee increases and the replacement limit. The
[price replacement test](../../../tests/integration/price-replacement/README.md)
checks recovery when the original transaction wins after a replacement was accepted.
