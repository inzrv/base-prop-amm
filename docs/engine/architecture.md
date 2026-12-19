# Engine architecture

One thread runs a Boost.Asio `io_context`. While a coroutine waits for I/O,
that thread can run another ready handler. Synchronous work delays the whole loop.

## Event loop

`Application::start()` launches the two gateways. It starts a third coroutine
when an account is configured for nonce monitoring or signing.

| Coroutine | Input | Responsibility |
| --- | --- | --- |
| `BinanceGateway::run()` | WebSocket book ticker | Deliver the best bid and ask. |
| `BaseGateway::run()` | WebSocket `newHeads` | Subscribe and deliver block headers. |
| `Application::run_publication()` | Block notification, then HTTP responses | Process one block at a time and drive the publisher. |

Both gateways use `WsFeed` to connect, read text frames and reconnect after
transport loss. Each gateway parses its own messages. `BaseGateway` emits
`connected` only after the node confirms the subscription.

## From market data to publication

Blue nodes are coroutines, green nodes are synchronous callbacks, yellow
nodes hold state and the purple node is a timer.

```mermaid
flowchart TD
    subgraph Binance["Binance quotes"]
        BG["BinanceGateway::run()"]:::coro -->|callback| PQ["process_quote()"]:::sync
        PQ -->|replace| Q[("latest_quote")]:::value
    end
    subgraph Base["Base newHeads"]
        BASE["BaseGateway::run()"]:::coro -->|callback| PB["process_block()"]:::sync
        PB -->|replace| LB[("latest_block")]:::value
        PB -->|set| F[("block_pending")]:::value
        PB -->|cancel| W{{"wakeup"}}:::timer
    end
    W -.->|resume via Asio| RP["run_publication()"]:::coro
    F -->|consume| RP
    LB -->|snapshot| RP
    RP -.->|wait when idle| W
    RP --> PP["process_publication()"]:::coro
    PP -->|check nonce and receipts| R["Publisher::prepare()"]:::coro
    R -->|if the head is still current| S["Publisher::submit()"]:::coro
    Q -->|read after RPC waits| S

    classDef coro fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef sync fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef value fill:#fef3c7,stroke:#d97706,color:#78350f
    classDef timer fill:#f3e8ff,stroke:#9333ea,color:#581c87
```

A quote updates `latest_quote` without waking the loop. A repeated or older
update ID for the same symbol cannot refresh the quote's age while connected.
A Binance disconnect clears the quote.

A new header replaces `latest_block` and sets `block_pending`. Cancelling the
timer schedules the waiting coroutine to resume after the callback returns.
The loop clears the flag and takes a snapshot before its first RPC wait.
A duplicate header does nothing. A Base disconnect clears the header and flag.

## What happens during a slow request?

Suppose the engine is checking block 103 when headers 104 and 105 arrive.
The in-flight operation still has its copy of 103. The shared header now holds
105 and the flag is set. The engine can finish checking an earlier transaction,
skips signing for 103 and processes 105 next. It reads the latest quote only
after those RPC checks.

See the [transaction lifecycle](publication.md#transaction-lifecycle) for how
the publisher handles replacements, expiry and delayed receipts.
