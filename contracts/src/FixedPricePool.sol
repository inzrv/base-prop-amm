// SPDX-License-Identifier: UNLICENSED
pragma solidity 0.8.30;

interface IPoolToken {
    function decimals() external view returns (uint8);
    function balanceOf(address account) external view returns (uint256);
    function transfer(address to, uint256 amount) external returns (bool);
    function transferFrom(address from, address to, uint256 amount) external returns (bool);
}

/// @notice Single-LP pool for standard, exact-transfer WETH and USDC tokens.
/// @dev Trades specify an exact amount of WETH in wei. All USDC amounts use six decimals.
contract FixedPricePool {
    uint8 public constant DECIMALS = 8;
    // WETH wei * price in 1e-8 USDC per WETH -> USDC base units.
    uint256 private constant PRICE_DIVISOR = 10 ** (18 + DECIMALS - 6);

    address public immutable publisher;
    IPoolToken public immutable weth;
    IPoolToken public immutable usdc;

    struct Quote {
        uint64 id;
        uint64 bid;
        uint64 ask;
        uint64 validUntil;
        uint128 remainingVolume;
    }

    Quote public quote;
    bool private transient entered;

    error Unauthorized();
    error InvalidPair();
    error InvalidQuote();
    error StaleQuote();
    error QuoteChanged();
    error VolumeExceeded();
    error InvalidAmount();
    error Slippage();
    error InsufficientLiquidity();
    error TransferFailed();
    error Reentrancy();

    event Deposited(uint256 wethAmount, uint256 usdcAmount);
    event Withdrawn(uint256 wethAmount, uint256 usdcAmount);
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

    constructor(address weth_, address usdc_) {
        if (
            weth_ == usdc_ || weth_.code.length == 0 || usdc_.code.length == 0
                || IPoolToken(weth_).decimals() != 18 || IPoolToken(usdc_).decimals() != 6
        ) revert InvalidPair();
        weth = IPoolToken(weth_);
        usdc = IPoolToken(usdc_);
        publisher = msg.sender;
    }

    modifier onlyPublisher() {
        if (msg.sender != publisher) revert Unauthorized();
        _;
    }

    modifier nonReentrant() {
        if (entered) revert Reentrancy();
        entered = true;
        _;
        entered = false;
    }

    function deposit(uint256 wethAmount, uint256 usdcAmount) external nonReentrant onlyPublisher {
        if (wethAmount == 0 && usdcAmount == 0) revert InvalidAmount();
        emit Deposited(wethAmount, usdcAmount);
        if (wethAmount != 0) _collect(weth, wethAmount);
        if (usdcAmount != 0) _collect(usdc, usdcAmount);
    }

    function withdraw(uint256 wethAmount, uint256 usdcAmount) external nonReentrant onlyPublisher {
        if (wethAmount == 0 && usdcAmount == 0) revert InvalidAmount();
        _checkLiquidity(weth, wethAmount);
        _checkLiquidity(usdc, usdcAmount);
        emit Withdrawn(wethAmount, usdcAmount);
        if (wethAmount != 0) _pay(weth, wethAmount);
        if (usdcAmount != 0) _pay(usdc, usdcAmount);
    }

    /// @notice Replace both sides atomically. Replaying a quote cannot refill the budget.
    function updateQuote(uint64 id, uint64 bid, uint64 ask, uint128 maxVolume, uint64 validUntil)
        external
        nonReentrant
        onlyPublisher
    {
        if (
            id <= quote.id || bid == 0 || bid >= ask || maxVolume == 0
                || validUntil <= block.timestamp
        ) revert InvalidQuote();
        quote = Quote(id, bid, ask, validUntil, maxVolume);
        emit QuoteUpdated(id, bid, ask, maxVolume, validUntil);
    }

    function previewBuy(uint128 amount) public view returns (uint256 cost) {
        _checkVolume(amount);
        _checkLiquidity(weth, amount);
        // Round toward the pool. The product of uint128 and uint64 fits in uint256.
        cost = (uint256(amount) * quote.ask + PRICE_DIVISOR - 1) / PRICE_DIVISOR;
    }

    function previewSell(uint128 amount) public view returns (uint256 proceeds) {
        _checkVolume(amount);
        proceeds = uint256(amount) * quote.bid / PRICE_DIVISOR;
        if (proceeds == 0) revert InvalidAmount();
        _checkLiquidity(usdc, proceeds);
    }

    function buyWeth(uint128 amount, uint256 maxCost, uint64 expectedId)
        external
        nonReentrant
        returns (uint256 cost)
    {
        cost = previewBuy(amount);
        if (expectedId != quote.id) revert QuoteChanged();
        if (cost > maxCost) revert Slippage();
        quote.remainingVolume -= amount;
        emit Swap(expectedId, msg.sender, true, amount, cost);
        _collect(usdc, cost);
        _pay(weth, amount);
    }

    function sellWeth(uint128 amount, uint256 minProceeds, uint64 expectedId)
        external
        nonReentrant
        returns (uint256 proceeds)
    {
        proceeds = previewSell(amount);
        if (expectedId != quote.id) revert QuoteChanged();
        if (proceeds < minProceeds) revert Slippage();
        quote.remainingVolume -= amount;
        emit Swap(expectedId, msg.sender, false, amount, proceeds);
        _collect(weth, amount);
        _pay(usdc, proceeds);
    }

    function _checkVolume(uint128 amount) private view {
        if (block.timestamp >= quote.validUntil) revert StaleQuote();
        if (amount == 0) revert InvalidAmount();
        if (amount > quote.remainingVolume) revert VolumeExceeded();
    }

    function _checkLiquidity(IPoolToken token, uint256 amount) private view {
        if (amount != 0 && token.balanceOf(address(this)) < amount) revert InsufficientLiquidity();
    }

    function _collect(IPoolToken token, uint256 amount) private {
        uint256 beforeBalance = token.balanceOf(address(this));
        if (
            !token.transferFrom(msg.sender, address(this), amount)
                || token.balanceOf(address(this)) != beforeBalance + amount
        ) revert TransferFailed();
    }

    function _pay(IPoolToken token, uint256 amount) private {
        uint256 beforeBalance = token.balanceOf(msg.sender);
        if (
            !token.transfer(msg.sender, amount)
                || token.balanceOf(msg.sender) != beforeBalance + amount
        ) revert TransferFailed();
    }
}
