# Engine architecture

A single thread runs one Boost.Asio `io_context`. The [market maker](overview.md)
can receive quotes and block headers while it waits for an HTTP response.
Synchronous work on this thread delays all three activities.

## Event loop

`Application::run()` starts three coroutines with `co_spawn`.

| Coroutine | What it waits for |
| --- | --- |
| `run_binance_gateway()` | The Binance gateway loop, which receives Spot best bids and asks. |
| `run_base_gateway()` | The Base gateway loop, which subscribes to `newHeads`. |
| `run_publication()` | A new block to process or an outstanding RPC response. |

## From market data to publication

Blue rectangles represent coroutines, green rectangles synchronous functions,
yellow cylinders stored values and the purple hexagon the Asio timer.
Dashed arrows show waiting and resumption.

```mermaid
flowchart TD
    subgraph Binance["Binance quotes"]
        BG["BinanceGateway::run()"]:::coro
        ME["on_market_event()"]:::sync
        PQ["process_quote()"]:::sync
        Q[("latest_quote")]:::value

        BG -->|callback| ME
        ME --> PQ
        PQ -->|write| Q
    end

    subgraph Base["Base newHeads"]
        BASE["BaseGateway::run()"]:::coro
        BE["on_base_event()"]:::sync
        PB["process_block()"]:::sync
        LB[("latest_block")]:::value
        NB[("next_block")]:::value
        W{{"wakeup"}}:::timer

        BASE -->|callback| BE
        BE --> PB
        PB -->|write| LB
        PB -->|write if new| NB
        PB -->|cancel if new| W
    end

    RP["run_publication()"]:::coro
    PP["process_publication()"]:::coro

    W -.->|resume via Asio| RP
    NB -->|read and reset| RP
    Q -->|read| RP
    RP -->|co_await| PP
    PP -->|co_return| RP
    RP -.->|async_wait if no block| W

    classDef coro fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef sync fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef value fill:#fef3c7,stroke:#d97706,color:#78350f
    classDef timer fill:#f3e8ff,stroke:#9333ea,color:#581c87
```

`process_quote()` updates the quote without waking the publication loop.
For a new block, `process_block()` replaces `next_block` and calls
`wakeup.cancel()`. If the loop is waiting on this `asio::steady_timer`,
Asio schedules its resumption after the callback returns.

## Why keep two block headers?

| State | Type | Meaning |
| --- | --- | --- |
| `latest_quote` | `std::optional<QuoteUpdate>` | Latest Binance quote. Cleared on disconnect. |
| `latest_block` | `std::optional<evm::BlockHeader>` | Latest Base header observed by the engine. |
| `next_block` | `std::optional<evm::BlockHeader>` | Newest header still waiting for processing. |

The loop takes `next_block` and clears it **before** awaiting
`process_publication()`. The coroutine owns its current block while the
gateways can update the shared state. A Base disconnect clears both stored
headers.

For example, suppose the engine is waiting for the nonce at block 103 when
blocks 104 and 105 arrive. Both stored headers now refer to block 105.
Before signing, `publish_price()` checks the current block hash against
`latest_block` and skips the stale decision for 103. The loop then takes
105 immediately, skipping 104. It reads the latest quote after the RPC waits.

See [Price publication](publication.md#transaction-lifecycle) for how the engine
handles pending transactions and [System architecture](../architecture.md)
for the boundary between the engine and the contract.
