# Contracts

[FixedPricePool](../docs/contracts/fixed-price-pool.md) settles WETH/USDC
swaps against a time-limited bid and ask. Anvil deploys a local instance
with mock tokens and initial liquidity.

[PriceFeed](../docs/contracts/price-feed.md) stores a reference price with
eight decimal places. See [local deployment](../docs/contracts/price-feed.md#local-deployment)
and [Foundry tests](../docs/contracts/price-feed.md#tests).
