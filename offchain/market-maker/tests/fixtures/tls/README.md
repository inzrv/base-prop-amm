# TLS test fixtures

These certificates and the private key are public, test-only fixtures. Never use
them outside local tests. Certificates are valid from 2020 through 2120.

`ca.pem` signs `server.pem` (localhost and 127.0.0.1) and `wrong-host.pem`
(wrong.invalid). Both server certificates use `server-key.pem`.
`untrusted-ca.pem` is an unrelated CA used to test certificate rejection.
