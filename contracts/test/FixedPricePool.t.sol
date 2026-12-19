// SPDX-License-Identifier: UNLICENSED
pragma solidity 0.8.30;

import {FixedPricePool} from "../src/FixedPricePool.sol";
import {MockToken} from "./MockToken.sol";

interface PoolVm {
    function expectEmit(bool, bool, bool, bool, address) external;
    function expectRevert(bytes4) external;
    function startPrank(address) external;
    function stopPrank() external;
    function warp(uint256) external;
}

contract TestUsdc is MockToken {
    enum Behavior {
        Normal,
        Underpay,
        Reenter
    }

    Behavior private behavior;

    constructor() MockToken(6) {}

    function setBehavior(Behavior next) external {
        behavior = next;
    }

    function transferFrom(address from, address to, uint256 amount) public override returns (bool) {
        if (behavior == Behavior.Underpay) amount -= 1;
        bool success = super.transferFrom(from, to, amount);
        if (behavior == Behavior.Reenter) {
            FixedPricePool(msg.sender).buyWeth(0.1 ether, 301e6, 10);
        }
        return success;
    }
}

contract FixedPricePoolTest {
    PoolVm private constant vm = PoolVm(address(uint160(uint256(keccak256("hevm cheat code")))));
    address private constant TRADER = address(0xBEEF);
    uint64 private constant BID = 299_850_000_000;
    uint64 private constant ASK = 300_150_000_000;
    uint64 private expiry;
    MockToken private weth;
    TestUsdc private usdc;
    FixedPricePool private pool;

    event QuoteUpdated(
        uint64 indexed id, uint64 bid, uint64 ask, uint128 maxVolume, uint64 validUntil
    );
    event Swap(
        uint64 indexed id,
        address indexed trader,
        bool buyWeth,
        uint128 wethAmount,
        uint256 usdcAmount
    );

    function setUp() public {
        weth = new MockToken(18);
        usdc = new TestUsdc();
        pool = new FixedPricePool(address(weth), address(usdc));
        weth.mint(address(this), 1 ether);
        usdc.mint(address(this), 3000e6);
        weth.approve(address(pool), 1 ether);
        usdc.approve(address(pool), 3000e6);
        pool.deposit(1 ether, 3000e6);

        weth.mint(TRADER, 1 ether);
        usdc.mint(TRADER, 4000e6);
        vm.startPrank(TRADER);
        weth.approve(address(pool), type(uint256).max);
        usdc.approve(address(pool), type(uint256).max);
        vm.stopPrank();
        expiry = uint64(block.timestamp + 60);
    }

    function remaining() private view returns (uint128 volume) {
        (,,,, volume) = pool.quote();
    }

    function testRejectsMissingIdenticalAndReversedTokens() public {
        vm.expectRevert(FixedPricePool.InvalidPair.selector);
        new FixedPricePool(address(0), address(usdc));
        vm.expectRevert(FixedPricePool.InvalidPair.selector);
        new FixedPricePool(address(weth), address(weth));
        vm.expectRevert(FixedPricePool.InvalidPair.selector);
        new FixedPricePool(address(usdc), address(weth));
    }

    function testOnlyPublisherCanQuoteAndManageInventory() public {
        vm.startPrank(TRADER);
        vm.expectRevert(FixedPricePool.Unauthorized.selector);
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        vm.expectRevert(FixedPricePool.Unauthorized.selector);
        pool.deposit(1 ether, 1e6);
        vm.expectRevert(FixedPricePool.Unauthorized.selector);
        pool.withdraw(1 ether, 1e6);
        vm.stopPrank();

        pool.withdraw(1 ether, 3000e6);
        require(weth.balanceOf(address(this)) == 1 ether, "WETH withdrawal");
        require(usdc.balanceOf(address(this)) == 3000e6, "USDC withdrawal");
    }

    function testRejectsInvalidOrAlreadyExpiredQuotes() public {
        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(0, BID, ASK, 1 ether, expiry);
        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(10, 0, ASK, 1 ether, expiry);
        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(10, BID, BID, 1 ether, expiry);
        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(10, ASK, BID, 1 ether, expiry);
        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(10, BID, ASK, 0, expiry);
        vm.warp(expiry);
        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
    }

    function testFixedPricesAndOneGrossLimitAcrossBothDirections() public {
        vm.expectEmit(true, false, false, true, address(pool));
        emit QuoteUpdated(10, BID, ASK, 1 ether, expiry);
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        vm.startPrank(TRADER);
        vm.expectEmit(true, true, false, true, address(pool));
        emit Swap(10, TRADER, true, 0.25 ether, 750_375_000);
        require(pool.buyWeth(0.25 ether, 750_375_000, 10) == 750_375_000, "First fill");
        require(pool.buyWeth(0.25 ether, 750_375_000, 10) == 750_375_000, "Second fill");
        vm.expectRevert(FixedPricePool.VolumeExceeded.selector);
        pool.sellWeth(0.5 ether + 1, 0, 10);
        vm.expectEmit(true, true, false, true, address(pool));
        emit Swap(10, TRADER, false, 0.5 ether, 1_499_250_000);
        require(pool.sellWeth(0.5 ether, 1_499_250_000, 10) == 1_499_250_000, "Reverse fill");
        vm.expectRevert(FixedPricePool.VolumeExceeded.selector);
        pool.previewBuy(1);
        vm.stopPrank();
        require(remaining() == 0, "Round trip must consume the entire limit");
        require(weth.balanceOf(TRADER) == 1 ether, "WETH round trip");
        require(usdc.balanceOf(TRADER) == 3_998_500_000, "Trader paid the spread");
        require(usdc.balanceOf(address(pool)) == 3_001_500_000, "Pool collected the spread");

        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        vm.expectRevert(FixedPricePool.InvalidQuote.selector);
        pool.updateQuote(9, BID, ASK, 1 ether, expiry);
        require(remaining() == 0, "Replay restored volume");
        pool.updateQuote(11, BID, ASK, 0.1 ether, expiry);
        require(remaining() == 0.1 ether, "New quote did not set its own limit");
    }

    function testVolumeIsSharedByAllTraders() public {
        pool.updateQuote(10, BID, ASK, 0.5 ether, expiry);
        vm.startPrank(TRADER);
        pool.buyWeth(0.3 ether, 901e6, 10);
        vm.stopPrank();

        address other = address(0xCAFE);
        weth.mint(other, 1 ether);
        vm.startPrank(other);
        weth.approve(address(pool), 1 ether);
        vm.expectRevert(FixedPricePool.VolumeExceeded.selector);
        pool.sellWeth(0.2 ether + 1, 0, 10);
        pool.sellWeth(0.2 ether, 599_700_000, 10);
        vm.stopPrank();
        require(remaining() == 0, "Both traders must consume the same limit");
    }

    function testNoTradingBeforePublicationOrAtExpiry() public {
        vm.expectRevert(FixedPricePool.StaleQuote.selector);
        pool.previewBuy(0.1 ether);
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        vm.warp(expiry - 1);
        require(pool.previewSell(0.1 ether) == 299_850_000, "Premature expiry");
        vm.warp(expiry);
        vm.startPrank(TRADER);
        vm.expectRevert(FixedPricePool.StaleQuote.selector);
        pool.buyWeth(0.1 ether, 301e6, 10);
        vm.expectRevert(FixedPricePool.StaleQuote.selector);
        pool.sellWeth(0.1 ether, 0, 10);
        vm.stopPrank();
    }

    function testRejectsChangedQuoteSlippageAndDust() public {
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        vm.startPrank(TRADER);
        vm.expectRevert(FixedPricePool.QuoteChanged.selector);
        pool.buyWeth(0.1 ether, 301e6, 9);
        vm.expectRevert(FixedPricePool.QuoteChanged.selector);
        pool.sellWeth(0.1 ether, 0, 9);
        vm.expectRevert(FixedPricePool.Slippage.selector);
        pool.buyWeth(0.1 ether, 300_150_000 - 1, 10);
        vm.expectRevert(FixedPricePool.Slippage.selector);
        pool.sellWeth(0.1 ether, 299_850_000 + 1, 10);
        vm.expectRevert(FixedPricePool.InvalidAmount.selector);
        pool.previewBuy(0);
        vm.expectRevert(FixedPricePool.InvalidAmount.selector);
        pool.previewSell(1);
        require(pool.previewBuy(1) == 1, "WETH dust must never be free");
        vm.stopPrank();
        require(remaining() == 1 ether, "Rejected trades consumed volume");
    }

    function testInventoryCanBindBeforeVolumeLimit() public {
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        pool.withdraw(0.9 ether, 2999e6);
        vm.expectRevert(FixedPricePool.InsufficientLiquidity.selector);
        pool.previewBuy(0.1 ether + 1);
        vm.expectRevert(FixedPricePool.InsufficientLiquidity.selector);
        pool.previewSell(0.1 ether);
        require(pool.previewBuy(0.1 ether) == 300_150_000, "Exact inventory must be available");
    }

    function testUnderpaymentAndReentryRollBackBalancesAndVolume() public {
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        vm.startPrank(TRADER);
        usdc.setBehavior(TestUsdc.Behavior.Underpay);
        vm.expectRevert(FixedPricePool.TransferFailed.selector);
        pool.buyWeth(0.1 ether, 301e6, 10);
        usdc.setBehavior(TestUsdc.Behavior.Reenter);
        vm.expectRevert(FixedPricePool.Reentrancy.selector);
        pool.buyWeth(0.1 ether, 301e6, 10);
        vm.stopPrank();
        require(weth.balanceOf(address(pool)) == 1 ether, "WETH leaked");
        require(usdc.balanceOf(address(pool)) == 3000e6, "USDC changed");
        require(remaining() == 1 ether, "Failed transfer consumed volume");
    }

    function testFuzzRoundingAndPreviewMatchExecution(uint64 seed) public {
        // One gwei always sells for at least one USDC base unit at this bid.
        uint128 amount = 1 gwei + seed % (0.5 ether - 1 gwei);
        pool.updateQuote(10, BID, ASK, 1 ether, expiry);
        uint256 cost = pool.previewBuy(amount);
        uint256 proceeds = pool.previewSell(amount);
        // WETH (18) times price (8) to USDC (6) requires dividing by 10^20.
        uint256 askValue = uint256(amount) * ASK;
        uint256 bidValue = uint256(amount) * BID;
        require((cost - 1) * 1e20 < askValue && askValue <= cost * 1e20, "Ask rounding");
        require(proceeds * 1e20 <= bidValue && bidValue < (proceeds + 1) * 1e20, "Bid rounding");
        vm.startPrank(TRADER);
        require(pool.buyWeth(amount, cost, 10) == cost, "Buy preview");
        require(pool.sellWeth(amount, proceeds, 10) == proceeds, "Sell preview");
        vm.stopPrank();
        require(usdc.balanceOf(TRADER) == 4000e6 - cost + proceeds, "Incorrect settlement");
    }
}
