# Price publication

The default `"publication": null` keeps the engine in observation mode.
When signing is enabled, both contract targets use the same transaction
lifecycle.

- Set `publication.pool` to publish an executable ETH/USDC bid and ask to
  [FixedPricePool](../contracts/fixed-price-pool.md#local-anvil-configuration).
  The pool checks volume and expiry on-chain.
- Omit `pool` from the publication object to publish the midpoint through
  [`PriceFeed.updatePrice(uint256)`](../contracts/price-feed.md). The engine
  uses exact decimal arithmetic and rounds down to eight decimal places.

```text
scaled_price = floor((bid + ask) / 2 * 10^8)
```

For ETH/USDT, a bid of 2,999 and an ask of 3,001 produce a midpoint of 3,000
USDT per ETH. The contract stores `300000000000`. The engine uses the configured
Binance pair directly without currency conversion.

## Local Anvil configuration

To try `PriceFeed`, start the [local fork](../getting-started/development.md)
and copy `offchain/market-maker/config.json` inside `dev`.

```sh
cp offchain/market-maker/config.json build/local-publication.json
jq -r '.deployedTo' build/anvil/price-feed.json
cast chain-id --rpc-url http://anvil:8545
```

Replace the `publication` value in the copy with the following object. Use
the deployed contract address and decimal chain ID printed above in place
of the example values.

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

Each nonce starts at the configured fees in wei per gas. Both must be positive,
and the priority fee must not exceed the max fee. The gas limit stays fixed.
Two optional settings bound replacements.

- `max_replacements` defaults to 3 per nonce. Set it to 0 to wait for inclusion
  without replacing.
- `replacement_fee_cap_per_gas` limits the bumped max fee. It must be at least
  `max_fee_per_gas`. Omitting it leaves only the attempt limit and the uint64 bound.

## Run the publisher

:::warning Local Anvil only

The key below is Anvil's public first-account key. Use it only with the local
node. Run one sender per account and resolve any outstanding transactions
before starting.

:::

After [building the engine](overview.md#build-and-run), run the following
inside `dev` from the repository root.

```sh
MM_PRIVATE_KEY=0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80 \
  ./build/market-maker/market-maker --config build/local-publication.json
```

The engine derives the signer address from the key. If you set
`base.account_address`, it must match the signer. You can leave it `null`.
Before the first submission, the engine verifies the chain ID, `publisher()`
and `DECIMALS()`. For a pool it also reads `quote()` to skip IDs already
published on-chain.

An idle Anvil node produces no periodic blocks. Once a quote arrives, mine
a block from another shell inside `dev` or enable interval mining.

```sh
cast rpc --rpc-url http://anvil:8545 anvil_mine 0x1
```

Each [integration test](../testing/overview.md) mines blocks on its own Anvil
instance.

## Transaction lifecycle

1. **Submit** a fresh quote when no update is outstanding. The engine reads
   the account nonce at the processed block and compares it with `pending`.
   If they disagree, the engine waits for a new head and rechecks the
   contract before signing. This avoids queuing a second update behind an
   untracked transaction.
2. **Replace** a pending transaction at most once per later block if the
   block nonce still matches and the quote update ID has increased. The
   engine keeps the nonce and increases both EIP-1559 fee fields independently
   to `ceil(previous * 110 / 100)` wei. At either limit it waits for inclusion.
3. **Confirm** the winning update after the block nonce advances. The engine
   checks receipts from newest attempt to oldest, even if Binance is
   disconnected. Missing receipts defer confirmation. A successful receipt
   records the winning update ID and permits the next nonce.

The [price publication test](../testing/price-publication.md) checks fee
increases and the replacement limit. The
[price replacement test](../testing/price-replacement.md) covers an original
transaction winning after the node accepted its replacement.

## Failure handling

The engine records the transaction hash and quote ID before submitting. A lost
response leaves the outcome uncertain, so the engine keeps all attempts
eligible for confirmation. It does the same for `nonce too low` or
`replacement transaction underpriced` during replacement. Every submitted
replacement counts toward the limit. Other node rejections and invalid
responses stop the engine.

A reverted transaction stops the engine unless it was a pool update included
at or after its deadline. In that case the engine remembers the expired
update ID even if a later read of the pool returns an older ID. It waits
for a newer quote. If the receipt arrives late, the engine checks the
timestamp of the actual inclusion block.

`max_quote_age_ms` applies at submission. An older attempt can still be mined.
If all attempts disappear from the pool after the limit, the engine keeps waiting.

If the server closes HTTP after a complete response, the next RPC opens a
new connection. The client never automatically replays a failed RPC.

Pending state exists only in memory. The engine has no reorg recovery or
confirmation depth. Reconcile outstanding transactions before restarting.

## Reading the logs

At `info` level, look for `submitting`, `accepted` and `included`. Node
acceptance alone does not establish inclusion or finality.

| Field | Interval |
| --- | --- |
| `quote_age_us` | Local quote receipt to submission start, in microseconds. |
| `elapsed_ms` | Submission start to receipt observation, in milliseconds. |
