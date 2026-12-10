# Test helpers

Shared by client, gateway, and Application tests through `market-maker-test-support`.
Keep protocol scenarios and assertions about application behavior in the test files.

| Header | Purpose |
| --- | --- |
| `loopback.hpp` | `LoopbackTest` opens an ephemeral loopback listener. `WithServer` and `WithPeer` join the server thread and report exceptions from both sides. |
| `io.hpp` | `run_operation` stops the context on coroutine completion, allowing open WebSockets. `run_until_idle` also drains queued handlers and requires no persistent work. |
| `network.hpp` | Read one HTTP request, check peer closure, and verify WebSocket ping/pong. |

`expect_peer_closed` requires the next read to return EOF/reset.
`drain_until_peer_closed` allows pending bytes first, including TLS records or close frames.
`read_request` owns a temporary buffer; pipelined scenarios must retain their own buffer.

Loopback tests skip only when the environment forbids listening sockets.
Run through CTest: its per-case timeout bounds blocked server I/O.
