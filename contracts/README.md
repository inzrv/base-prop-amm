# Contracts

Solidity contracts built and tested with Foundry.

`PriceFeed` stores one pair's price as an integer with 8 decimal places:
`3456.12` is `345612000000`. The initial value is zero.
Only its deployer can call `updatePrice(uint256)`; every successful call emits
`PriceUpdated(uint256 previousPrice, uint256 newPrice)`.

## Local deployment

The Anvil startup script compiles and deploys `PriceFeed` using Anvil's first
unlocked account, `0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266`.
The service becomes healthy after deployment. Each restart creates a fresh fork
and deploys again; the address depends on the deployer's nonce in that fork.

From the host, apply the Compose changes and inspect the deployment:

```sh
docker compose up -d --build --wait
docker compose exec anvil cat /workspace/base-prop-amm/build/anvil/price-feed.json
```

The JSON contains `deployer`, `deployedTo`, and `transactionHash`.
Inside `dev`, the same file is available at `build/anvil/price-feed.json` through
the shared `anvil-build` volume, mounted read-only in `dev`.
Compiler artifacts are in `build/anvil/contracts/`.
The Anvil image installs checksum-pinned Foundry release binaries for ARM64/AMD64.
The first compilation downloads the pinned Solidity compiler if it is missing.
After changing contract sources, use `docker compose restart anvil` to redeploy.

## Tests

From the host:

```sh
docker compose exec anvil forge test --root /workspace/base-prop-amm/contracts
docker compose exec anvil forge fmt --root /workspace/base-prop-amm/contracts --check
```

With Foundry installed locally, use `forge test --root contracts` and
`forge fmt --root contracts --check` from the repository root.
