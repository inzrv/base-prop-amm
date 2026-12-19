# System architecture

Binance supplies the best bid and ask. New Base blocks set the pace of
publication. The market maker can receive many quotes between two blocks
and submit just the latest one.

```mermaid
flowchart TB
    subgraph Offchain["Off-chain"]
        Binance["Binance Spot"]:::exchange
        Trader["Trader"]:::exchange
        MM["C++20 market maker"]:::engine
        Node["Base RPC node"]:::rpc

        Binance -->|"WS · Best bid and ask"| MM
        MM -->|"HTTP · Signed transaction"| Node
        Node -->|"WS · New block headers"| MM
        Node -->|"HTTP · Nonce and receipts"| MM
        Trader -->|"HTTP · Swap transaction"| Node
    end

    subgraph Onchain["On-chain · Base"]
        Pool["FixedPricePool"]:::contract
        Tokens["WETH and USDC"]:::event
        Feed["PriceFeed"]:::contract
        Pool -->|"Token transfers"| Tokens
    end

    Node -->|"Update quote or swap"| Pool
    Node -->|"Store midpoint"| Feed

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

For example, an ETH/USDC bid of 2,999 and an ask of 3,001 give a midpoint of
**3,000 USDC per ETH**. With a total spread of 10 basis points, the engine
quotes 2,998.50 to buy WETH and 3,001.50 to sell it.

## Transaction execution

The engine uses JSON-RPC over HTTP to check the publisher's nonce, submit
signed transactions and read receipts. A successful RPC response means the
node accepted the transaction. The engine checks subsequent blocks to learn
which update reached the contract.

Anvil plays the role of the Base node in local development. Each engine
instance publishes to one contract or runs in observation mode.

| Target | On-chain behavior |
| --- | --- |
| [FixedPricePool](contracts/fixed-price-pool.md) | Stores both prices, a shared WETH limit and an expiry. Traders submit swaps directly to the pool. |
| [PriceFeed](contracts/price-feed.md) | Stores the midpoint and emits `PriceUpdated` for publication experiments. |

See the [event loop](engine/architecture.md) for scheduling and the
[transaction lifecycle](engine/publication.md#transaction-lifecycle) for
replacement and confirmation rules.

## Open decisions

- How should the spread and trade limits change as inventory shifts?
- How much quote lifetime is useful once inclusion delay and gas costs are measured?
