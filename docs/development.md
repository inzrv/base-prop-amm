# Development

Requires Docker with Compose. VS Code integration uses the Dev Containers extension.
The `dev` service runs Debian as user `dev` and includes GCC, CMake, Ninja,
Boost headers, OpenSSL, spdlog, GoogleTest, Python 3 and Foundry.

## Run

Run Compose commands on the host, from the repository root:

```sh
docker compose up -d --build --wait
docker compose exec dev bash
```

- `docker compose down`: remove containers and keep volumes.
- `docker compose config --quiet`: validate configuration.
- VS Code: **Dev Containers: Reopen in Container**; after Dockerfile changes,
  **Dev Containers: Rebuild Container**. Both services start; closing the container
  window stops them.

## Market maker

From the repository root inside `dev`:

```sh
./scripts/dev/build-market-maker.sh
./build/market-maker/market-maker
```

## Integration tests

Run `./tests/run-all.sh` inside `dev`. Each [scenario](../tests/README.md)
starts a private Anvil and MM. To run just the tests from the host, use
`docker compose run --rm --build dev ./tests/run-all.sh`.

## Local Base fork

The `dev` and `anvil` targets in `Dockerfile` share Foundry v1.10.0. The build
checks the official ARM64 or AMD64 archive's SHA-256 and all three tool versions.
The Compose `anvil` service forks the latest Base
mainnet block at startup through `https://mainnet.base.org`. Transactions and
deployed contracts affect only the local fork. Restarting Anvil discards local changes.

Compose runs `scripts/anvil/start.sh` inside `anvil` and supplies `BASE_RPC_URL`.
It also compiles and deploys `PriceFeed`; health checks require successful deployment.
The address and transaction hash are saved in `build/anvil/price-feed.json`, shared
with `dev`. See [contracts](../contracts/README.md) for the interface and test commands.

| Client | RPC URL |
| --- | --- |
| `dev` container | `http://anvil:8545` (`ANVIL_RPC_URL`) |
| Host | `http://127.0.0.1:8545` |

Copy `.env.example` to `.env` to override the upstream `BASE_RPC_URL`, pin
`BASE_FORK_BLOCK`, or change the host `ANVIL_PORT`. The public RPC is rate-limited;
historical forks need an endpoint with access to the selected block's state.
`BASE_HARDFORK` defaults to `base:Denim`; match it to the block for historical forks
([Base Anvil documentation](https://docs.base.org/sdks/base-anvil)).
After changing `.env`, apply it with `docker compose up -d --wait`.

Check RPC access from the repository root inside `dev`:

```sh
./scripts/dev/check-anvil.sh
```

Check startup logs from the host:

```sh
docker compose logs --tail 50 anvil
```

## Storage

| Container path | Storage |
| --- | --- |
| `/workspace/base-prop-amm` | Host repository; edits are shared both ways |
| `/workspace/base-prop-amm/build` | `dev-build` volume; contents are absent from the host's `build/` |
| `/workspace/base-prop-amm/build/anvil` | `anvil-build` volume; writable in `anvil`, read-only in `dev` |
| `/home/dev/.cache` | `dev-cache` volume for tools using `XDG_CACHE_HOME` |

Volumes survive container recreation. `docker compose down --volumes` deletes them.
Files outside the mounted paths are lost when the container is recreated.

## Configuration

Add tools to `Dockerfile`, then rebuild. Files used by `COPY` must be allowed in
`.dockerignore`. Define supporting services and ports in `compose.yaml`.

The default UID/GID is `1000`. On Linux, set `DEV_UID` and `DEV_GID` in a local
`.env` to your host IDs (`id -u`, `id -g`) before the first build if they differ.
