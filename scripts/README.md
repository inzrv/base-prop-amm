# Scripts

Scripts are grouped by the container in which they run.

| Script | Runs in | Purpose |
| --- | --- | --- |
| [`anvil/start.sh`](anvil/start.sh) | `anvil`, automatically through Compose | Start the Base fork and deploy `PriceFeed` |
| [`dev/check-anvil.sh`](dev/check-anvil.sh) | `dev` | Check the Anvil RPC |
| [`dev/build-market-maker.sh`](dev/build-market-maker.sh) | `dev` | Configure and build the C++ market maker |

From the repository root inside `dev`:

```sh
./scripts/dev/check-anvil.sh
```

The check uses `ANVIL_RPC_URL` (default `http://anvil:8545`) and requires `curl`
and `jq`, included in the `dev` image. It prints the local block number and exits
with `0` on success or `1` on failure. The request times out after 10 seconds.

Compose supplies the Anvil startup settings; see [`.env.example`](../.env.example).
Deployment details and contract test commands are in [contracts](../contracts/README.md).
`ANVIL_LISTEN_PORT` can override the startup script's local listen port for isolated
host tests; Compose always uses the internal port `8545`.
Run Compose commands on the host, as described in [development](../docs/development.md).
For C++ build and run commands, see the [market maker](../offchain/market-maker/README.md).
