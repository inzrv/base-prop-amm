# Test helpers

Client, gateway and application tests share the `market-maker-test-support`
library. Its headers live in `offchain/market-maker/tests/support/`. Keep
protocol scenarios and assertions about application behavior in the tests.

## Loopback servers

`loopback.hpp` provides `LoopbackTest`, which listens on an ephemeral loopback
port. `WithServer` and `WithPeer` join the server thread and report exceptions
from both sides. See [TLS fixtures](tls-fixtures.md) for certificate tests.

Loopback tests skip only when the environment forbids listening sockets.
Use [CTest](overview.md#component-tests) to enforce the ten-second timeout
for each case, including blocked server I/O.

Configuration and logging tests use `TempDirectory` from `temp_directory.hpp`.
Each instance removes its directory when it goes out of scope.

## Coroutine execution

Choose a helper from `io.hpp` based on what should remain after the operation.

| Helper | Completion behavior |
| --- | --- |
| `run_operation` | Stops the context as soon as the coroutine completes. Useful when an open WebSocket still owns an idle timer. |
| `run_until_idle` | Drains queued handlers, including cancelled timers. The operation must leave no persistent work in the context. |

## Network checks

`network.hpp` provides WebSocket ping/pong checks and the following helpers.

- `read_request` reads one HTTP request into a temporary buffer. Pipelined tests must retain their own buffer.
- `expect_peer_closed` requires the next read to return EOF or a connection reset.
- `drain_until_peer_closed` allows pending data, including TLS records or close frames, before closure.
