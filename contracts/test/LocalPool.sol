// SPDX-License-Identifier: UNLICENSED
pragma solidity 0.8.30;

import {FixedPricePool} from "../src/FixedPricePool.sol";
import {MockToken} from "./MockToken.sol";

/// @notice Anvil-only deployment with fresh mock tokens and starting inventory.
contract LocalPool is FixedPricePool {
    constructor() FixedPricePool(address(new MockToken(18)), address(new MockToken(6))) {
        MockToken(address(weth)).mint(address(this), 1 ether);
        MockToken(address(usdc)).mint(address(this), 3000e6);
    }
}
