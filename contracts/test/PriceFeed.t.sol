// SPDX-License-Identifier: UNLICENSED
pragma solidity 0.8.30;

import {PriceFeed} from "../src/PriceFeed.sol";

interface Vm {
    function expectEmit(bool, bool, bool, bool, address) external;
    function expectRevert(bytes4) external;
    function prank(address) external;
}

contract PriceFeedTest {
    Vm private constant vm = Vm(address(uint160(uint256(keccak256("hevm cheat code")))));
    PriceFeed private feed;

    event PriceUpdated(uint256 previousPrice, uint256 newPrice);

    function setUp() public {
        feed = new PriceFeed();
    }

    function testFuzzUpdatesStorePriceAndEmitPreviousValue(uint256 first, uint256 second) public {
        vm.expectEmit(false, false, false, true, address(feed));
        emit PriceUpdated(0, first);
        feed.updatePrice(first);
        require(feed.price() == first, "First price was not stored");

        vm.expectEmit(false, false, false, true, address(feed));
        emit PriceUpdated(first, second);
        feed.updatePrice(second);
        require(feed.price() == second, "Second price was not stored");
    }

    function testUnauthorizedUpdatePreservesPrice() public {
        feed.updatePrice(345612000000);

        vm.expectRevert(PriceFeed.UnauthorizedPublisher.selector);
        vm.prank(address(0xBEEF));
        feed.updatePrice(1);

        require(feed.price() == 345612000000, "Unauthorized update changed the price");
    }
}
