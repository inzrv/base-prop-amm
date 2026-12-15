# PriceFeed

`contracts/src/PriceFeed.sol` stores the reference price of one trading pair.
The market maker publishes an unsigned integer with eight decimal places.
For example, the contract represents a price of 3,456.12 as `345612000000`.

## Contract interface

| Member | Behavior |
| --- | --- |
| `publisher()` | Returns the deployer's address. Only this address can update the price. |
| `DECIMALS()` | Returns the fixed precision of 8. |
| `price()` | Returns the last stored price, initially zero. |
| `updatePrice(uint256 newPrice)` | Stores the new value and emits an event. Other senders trigger `UnauthorizedPublisher()`. |

Every successful update emits the previous and new prices.

```solidity
event PriceUpdated(uint256 previousPrice, uint256 newPrice);
```

The contract stores no timestamp or expiry. The [off-chain publisher](../engine/publication.md)
checks quote age before submitting a transaction.

## Local deployment

The [Anvil startup script](../getting-started/development.md#local-base-fork)
compiles and deploys `PriceFeed` with the first unlocked local account,
`0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266`. The first compilation
downloads Solidity 0.8.30 if it is missing.

Start the service and inspect the deployment from the host.

```sh
docker compose up -d --build --wait anvil
docker compose exec anvil cat /workspace/base-prop-amm/build/anvil/price-feed.json
```

The JSON contains `deployer`, `deployedTo` and `transactionHash`. Inside `dev`,
the same file is available at `build/anvil/price-feed.json` through the
read-only `anvil-build` volume. Compiler artifacts live in `build/anvil/contracts/`.

From inside `dev`, check the deployed code and read the stored price.

```sh
feed=$(jq -r '.deployedTo' build/anvil/price-feed.json)
cast code "$feed" --rpc-url http://anvil:8545
cast call "$feed" 'price()(uint256)' --rpc-url http://anvil:8545
```

After changing contract sources, run `docker compose restart anvil` from the
host. Each restart creates a fresh fork and redeploys the contract. Read the
new metadata before publishing because the address depends on the deployer's
nonce at the fork block.

## Tests

With the Anvil service running, execute the Foundry tests and formatting
checks from the host.

```sh
docker compose exec anvil forge test --root /workspace/base-prop-amm/contracts
docker compose exec anvil forge fmt --root /workspace/base-prop-amm/contracts --check
```

With Foundry installed on the host, use `forge test --root contracts` and
`forge fmt --root contracts --check` from the repository root. Inside `dev`,
use the [component test commands](../testing/overview.md#component-tests)
to direct build output to a writable volume.
