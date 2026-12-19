# FixedPricePool

A single liquidity provider funds the pool and publishes prices. Anyone can
trade WETH for USDC or USDC for WETH. The price on each side stays fixed
while a quote is active. Only a newer quote can change it.

## Example

The engine takes the midpoint of the Binance ETH/USDC best bid and ask.
With a midpoint of 3,000 USDC and a total spread of 10 basis points (0.10%),
the pool buys WETH at **2,998.50** and sells it at **3,001.50**.

| Trader action | USDC paid or received | Remaining limit |
| --- | ---: | ---: |
| New quote | — | 1.00 WETH |
| Buy 0.25 WETH | Pay 750.375 | 0.75 WETH |
| Buy 0.35 WETH | Pay 1,050.525 | 0.40 WETH |
| Sell 0.40 WETH | Receive 1,199.40 | 0 WETH |

Both directions consume the same limit across all traders. Splitting a trade
cannot bypass it. A trade that exceeds available liquidity or the remaining
limit reverts in full. A new Binance update ID can refill the limit even at
the same price. Repeated updates can therefore deplete one reserve.

## Contract calls

- The deployer is the sole publisher and liquidity provider. It approves the
  pool to spend both tokens before calling `deposit` and can use `withdraw`
  to recover inventory.
- `updateQuote(id, bid, ask, maxVolume, validUntil)` replaces both prices and
  the remaining volume atomically. The ID must increase. Prices use eight
  decimal places. The engine rounds the bid down and the ask up.
- `quote()` returns the ID, bid, ask, expiry timestamp and remaining WETH in
  wei. The pool rejects updates and swaps at or after the expiry timestamp.
- Traders specify exact WETH amounts in wei and approve the input token.
  `previewBuy(amount)` rounds the USDC cost up to the next base unit.
  `previewSell(amount)` rounds proceeds down. USDC has six decimal places.
- `buyWeth(amount, maxCost, expectedId)` and
  `sellWeth(amount, minProceeds, expectedId)` enforce the trader's price limit
  and quote ID. Successful trades emit `Swap`.

The pool assumes standard exact-transfer tokens with 18 and 6 decimals.
It has no inventory adjustment, separate swap fee or automatic rebalancing.

## Local Anvil configuration

The [development environment](../getting-started/development.md) deploys
`LocalPool`, a test instance of `FixedPricePool` with 1 mock WETH and
3,000 mock USDC. Anyone can mint these test tokens. Use this setup only
on local Anvil.

Inside `dev`, create a configuration for the pool. The example uses a
10-second lifetime and a 1 WETH limit per quote. Set `max_volume_weth`
as a decimal string with up to 18 fractional digits. The engine converts
it to wei without rounding.

```sh
pool=$(jq -r '.deployedTo' build/anvil/fixed-price-pool.json)
chain=$(cast chain-id --rpc-url http://anvil:8545)
jq --arg pool "$pool" --argjson chain "$chain" '
  .binance.websocket.target = "/ws/ethusdc@bookTicker" |
  .publication = {
    contract_address: $pool, chain_id: $chain,
    private_key_env: "MM_PRIVATE_KEY", symbol: "ETHUSDC",
    gas_limit: 150000, max_fee_per_gas: 2000000000,
    max_priority_fee_per_gas: 1000000, max_quote_age_ms: 5000,
    pool: {spread_bps: 10, max_volume_weth: "1", ttl_seconds: 10}
  }' offchain/market-maker/config.json > build/local-pool.json
```

[Run the publisher](../engine/publication.md#run-the-publisher) with
`--config build/local-pool.json` and the local test key. Mine a block after
a quote arrives. Read the stored quote in another shell inside `dev`.

```sh
pool=$(jq -r '.deployedTo' build/anvil/fixed-price-pool.json)
cast call --rpc-url http://anvil:8545 "$pool" 'quote()(uint64,uint64,uint64,uint64,uint128)'
```

The deadline is the processed block timestamp plus `ttl_seconds` minus the
quote's local age in whole seconds. Time waiting for inclusion reduces the
remaining lifetime. On startup, the engine reads the stored quote ID to
avoid republishing it. It still needs a fresh Binance update to resume trading
after expiry.

See the [isolated swap test](../testing/fixed-price-pool.md) to try the
complete flow without a live exchange.
