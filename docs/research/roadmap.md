# Roadmap

The prototype covers price publication from a centralized exchange to a
local Base chain. The default configuration observes live quotes and block
headers without submitting transactions. The next design questions concern
the quote model, pool inventory and swap execution.

## Current implementation

- [x] Asynchronous C++20 networking with Boost.Asio and Beast
- [x] Binance Spot WebSocket market data
- [x] Base block subscriptions and JSON-RPC
- [x] EIP-1559 transaction signing
- [x] Transaction replacement and receipt tracking
- [x] On-chain price publication to `PriceFeed`
- [x] Isolated Anvil integration tests
- [ ] Inventory-aware pricing
- [ ] AMM swap execution
- [ ] Historical market replay
- [ ] PnL and adverse selection analysis

## Known limitations

- The engine tracks one pair and publishes a midpoint without inventory or spread adjustments.
- Quote freshness is checked before submission. A pending update can land late,
  and the stored price has no on-chain expiry.
- While an RPC request is in flight, the engine keeps only the newest block for the next decision.
- Pending transactions are tracked in memory. Restart recovery, reorg handling
  and confirmation depth are still open.

See [open decisions](../architecture.md#open-decisions) and
[experiments and results](experiments.md).
