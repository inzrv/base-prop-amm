# System architecture

Binance supplies the best bid and ask. New Base blocks set the pace of
publication. The market maker can receive many quotes between two blocks
and submit just the latest one.

```mermaid
flowchart TB
    subgraph Offchain["Off-chain"]
        Binance["Binance Spot · ETH/USDT"]:::exchange
        MM["C++20 market maker"]:::engine
        Node["Base RPC node"]:::rpc

        Binance -->|"WS · Best bid and ask"| MM
        MM -->|"HTTP · Signed transaction"| Node
        Node -->|"WS · New block headers"| MM
        Node -->|"HTTP · Nonce and receipts"| MM
    end

    subgraph Onchain["On-chain · Base"]
        Feed["PriceFeed contract"]:::contract
        Event(["PriceUpdated event"]):::event
        Feed -->|"Emits"| Event
    end

    Node -->|"Transaction execution"| Feed

    classDef exchange fill:#fff3cd,stroke:#d69e2e,color:#713f12
    classDef engine fill:#233f99,stroke:#1e3a8a,color:#ffffff
    classDef rpc fill:#dbeafe,stroke:#3b82f6,color:#1e3a8a
    classDef contract fill:#a7f3d0,stroke:#059669,color:#064e3b
    classDef event fill:#ecfdf5,stroke:#10b981,color:#065f46
    style Offchain fill:#3b82f6,fill-opacity:0.08,stroke:#739de5
    style Onchain fill:#10b981,fill-opacity:0.08,stroke:#34b592
```

## Off-chain pricing

The [C++20 market maker](engine/overview.md) receives Binance Spot quotes and Base
block headers over two WebSocket connections. Each new quote replaces the
previous one. The engine computes the midpoint of the latest fresh quote it
chooses to publish.

For example, a bid of 2,999 USDT and an ask of 3,001 USDT give a midpoint of
**3,000 USDT per ETH**. With eight decimal places, the integer sent to the
contract is `300000000000`.

## Transaction execution

The engine uses JSON-RPC over HTTP to check the publisher's nonce, submit
signed transactions and read receipts. A successful RPC response means the
node accepted the transaction. The engine checks subsequent blocks to learn
which update reached the contract.

When an update executes successfully, [PriceFeed](contracts/price-feed.md)
stores the new price and emits `PriceUpdated` with the previous and new prices.
In local development Anvil plays the role of the Base node.

See the [event loop](engine/architecture.md) for scheduling and the
[transaction lifecycle](engine/publication.md#transaction-lifecycle) for
replacement and confirmation rules.

## Proposed AMM design

The current contract only stores a price. The following responsibilities
describe the proposed swap system.

| Component | Proposed responsibility |
| --- | --- |
| Contracts | Custody, balance accounting, swap execution, limits |
| Market maker | Market data, pool state, pricing, publication decisions, transaction management |

## Open decisions

- Production token pair, reference price source and inventory limits.
- Quote model, spread, inventory adjustment.
- On-chain versus off-chain calculations, parameter delivery and freshness checks.
- Behavior under stale prices, failed updates, or depleted inventory.
