# Roadmap

The prototype connects Binance Spot quotes to a single-provider WETH/USDC
pool on Anvil. The default configuration observes live quotes and block
headers without submitting transactions.

## Current implementation

- [x] Asynchronous C++20 networking with Boost.Asio and Beast
- [x] Binance Spot WebSocket market data
- [x] Base block subscriptions and JSON-RPC
- [x] EIP-1559 transaction signing
- [x] Transaction replacement and receipt tracking
- [x] On-chain price publication to `PriceFeed`
- [x] Fixed-price WETH/USDC swaps with a shared volume limit and on-chain expiry
- [x] Isolated Anvil integration tests
- [ ] Inventory-aware pricing
- [ ] Historical market replay
- [ ] PnL and adverse selection analysis

## Known limitations

- The [pool](../contracts/fixed-price-pool.md) uses mock tokens on Anvil.
  The spread and volume limit are fixed. Successive quotes can exhaust one reserve.
- Each pool update has a deadline. The separate `PriceFeed` stores a reference
  price indefinitely.
- While an RPC request is in flight, the engine keeps only the newest block for the next decision.
- Pending transactions are tracked in memory. Restart recovery, reorg handling
  and confirmation depth are still open.
- The engine checks receipt status and inclusion. The integration tests also
  verify contract events. The running engine does not track swaps or gas costs.

See [open decisions](../architecture.md#open-decisions) and
[experiments and results](experiments.md).
