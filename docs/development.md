# Development

Requires Docker with Compose. VS Code integration uses the Dev Containers extension.
The `dev` service runs Debian as user `dev`; language toolchains are not installed.

## Run

From the repository root:

```sh
docker compose up -d --build dev
docker compose exec dev bash
```

- `docker compose down`: remove containers and keep volumes.
- `docker compose config --quiet`: validate configuration.
- VS Code: **Dev Containers: Reopen in Container**; after Dockerfile changes,
  **Dev Containers: Rebuild Container**. Closing the container window stops the service.

## Storage

| Container path | Storage |
| --- | --- |
| `/workspace/base-prop-amm` | Host repository; edits are shared both ways |
| `/workspace/base-prop-amm/build` | `dev-build` volume; contents are absent from the host's `build/` |
| `/home/dev/.cache` | `dev-cache` volume for tools using `XDG_CACHE_HOME` |

Volumes survive container recreation. `docker compose down --volumes` deletes them.
Files outside the mounted paths are lost when the container is recreated.

## Configuration

Add tools to `Dockerfile`, then rebuild. Files used by `COPY` must be allowed in
`.dockerignore`. Define supporting services and ports in `compose.yaml`.

The default UID/GID is `1000`. On Linux, set `DEV_UID` and `DEV_GID` in a local
`.env` to your host IDs (`id -u`, `id -g`) before the first build if they differ.
