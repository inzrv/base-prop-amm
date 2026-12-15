# TLS test fixtures

:::warning Local tests only

The certificates and private key in `offchain/market-maker/tests/fixtures/tls/`
are public. Never use them outside local tests.

:::

The HTTP and WebSocket client tests use these certificates, valid from 2020
through 2120, to check trust and hostname verification independently.

| File | Role |
| --- | --- |
| `ca.pem` | Trusted certificate authority that signs both server certificates. |
| `server.pem` | Valid server certificate for `localhost` and `127.0.0.1`. |
| `wrong-host.pem` | Trusted certificate for `wrong.invalid` that must fail hostname verification on loopback. |
| `server-key.pem` | Private key shared by both test server certificates. |
| `untrusted-ca.pem` | Unrelated certificate authority used to check rejection of an untrusted server. |

The same [loopback tests](test-support.md#loopback-servers) exercise handshake
timeouts, cancellation, reconnection and truncated TLS messages.
