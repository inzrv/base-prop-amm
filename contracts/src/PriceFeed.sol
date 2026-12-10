// SPDX-License-Identifier: UNLICENSED
pragma solidity 0.8.30;

/// @notice Stores a price for one pair, scaled by 10 ** DECIMALS.
contract PriceFeed {
    uint8 public constant DECIMALS = 8;
    address public immutable publisher;
    uint256 public price;

    error UnauthorizedPublisher();

    event PriceUpdated(uint256 previousPrice, uint256 newPrice);

    constructor() {
        publisher = msg.sender;
    }

    function updatePrice(uint256 newPrice) external {
        if (msg.sender != publisher) revert UnauthorizedPublisher();

        uint256 previousPrice = price;
        price = newPrice;
        emit PriceUpdated(previousPrice, newPrice);
    }
}
