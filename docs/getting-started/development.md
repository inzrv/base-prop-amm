# Development environment

Use this setup to run the engine against live Binance quotes and a local
Base fork. For a self-contained test with simulated quotes, use the
[quick start](quick-start.md).

## Start the containers

Install Docker with Compose. Run Compose commands on the host from the
repository root.

```sh
docker compose up -d --build --wait dev anvil
docker compose exec dev bash
```

The `dev` service runs Debian as user `dev` with GCC, CMake, Ninja, Boost,
OpenSSL, spdlog, GoogleTest, Python 3 and Foundry. The `anvil` service starts a
fork and deploys [PriceFeed](../contracts/price-feed.md) and a funded
[local pool](../contracts/fixed-price-pool.md#local-anvil-configuration).
The deployment files are visible inside `dev` under `build/anvil/`.

In VS Code, install the Dev Containers extension and select **Dev Containers:
Reopen in Container**. After a Dockerfile change, select **Dev Containers:
Rebuild Container**. Both services start with the workspace and stop when
you close the container window. The [documentation site](documentation.md)
has its own Compose profile.

## Run the market maker

Inside `dev`, build the engine and check connectivity before launching it.

```sh
./scripts/dev/check-anvil.sh
./scripts/dev/build-market-maker.sh
./build/market-maker/market-maker
```

The RPC check uses `curl` and `jq` to print the local block number. It exits
with status 0 on success and 1 on failure. The request times out after ten
seconds.

The engine starts in observation mode. See [market maker configuration](../engine/overview.md#configuration)
for endpoints and logs or [price publication](../engine/publication.md) to
enable local transactions.

## Local Base fork

Anvil forks the latest Base mainnet block by default. Local transactions
and contract deployments affect only this fork. Restarting Anvil discards
changes to the local chain.

| Client | RPC URL |
| --- | --- |
| Inside `dev` | `http://anvil:8545` via `ANVIL_RPC_URL` |
| Host | `http://127.0.0.1:8545` |

Copy `.env.example` to `.env` to override the Compose defaults.

| Variable | Default | Purpose |
| --- | --- | --- |
| `BASE_RPC_URL` | `https://mainnet.base.org` | Upstream RPC for the fork. The public endpoint is rate-limited. |
| `BASE_FORK_BLOCK` | Empty | Pin a decimal block number. The provider must serve state at that height. |
| `BASE_HARDFORK` | `base:Denim` | Match the hardfork to the selected block. See [Base Anvil](https://docs.base.org/sdks/base-anvil). |
| `ANVIL_PORT` | `8545` | Host port. Containers still use `anvil:8545`. |
| `DOCS_PORT` | `3000` | Host port for the optional documentation site. |

After changing fork settings, apply them from the host and inspect startup logs.

```sh
docker compose up -d --wait anvil
docker compose logs --tail 50 anvil
```

Compose runs `scripts/anvil/start.sh` automatically. The script starts Anvil,
deploys the contract and writes the deployment metadata before the service
becomes healthy. When running this script directly on the host for isolated
checks, `ANVIL_LISTEN_PORT` can override its local listening port.

## Storage

| Container path | Storage |
| --- | --- |
| `/workspace/base-prop-amm` | Host repository mounted in `dev`. Edits are visible on both sides. |
| `/workspace/base-prop-amm/build` | `dev-build` volume, separate from the host's `build/` directory. |
| `/workspace/base-prop-amm/build/anvil` | `anvil-build` volume, writable in `anvil` and read-only in `dev`. |
| `/home/dev/.cache` | `dev-cache` volume for tools using `XDG_CACHE_HOME`. |

`docker compose down` removes the development containers and preserves named
volumes. Adding `--volumes` deletes the volumes. Files outside mounts disappear
when containers are recreated.

## Image configuration

The `dev` and `anvil` targets in `Dockerfile` share Foundry v1.10.0. The build
verifies the official Linux ARM64 or AMD64 archive's SHA-256 checksum and
checks the versions of Forge, Cast and Anvil.

Add development tools to `Dockerfile` and rebuild. Allow any new `COPY` inputs
in `.dockerignore`. Define services and ports in `compose.yaml` and validate
changes with `docker compose --profile docs config --quiet`.

The default development UID and GID are both 1000. On Linux, set `DEV_UID`
and `DEV_GID` in `.env` to your host IDs (`id -u` and `id -g`) before the
first build if they differ.
