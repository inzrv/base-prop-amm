#!/usr/bin/env python3
"""Check executable MM quotes, token settlement, shared volume and expiry on Anvil."""

from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from support import environment
from support.anvil import ADDRESS
from support.contracts import deploy
from support.publication import WETH, publication_session


USDC = 10**6
BUY = "buyWeth(uint128,uint256,uint64)"
SELL = "sellWeth(uint128,uint256,uint64)"


def publish(test, update, midpoint):
    tx = test.submit(update, midpoint)
    test.rpc.mine()
    return test.expect_included(tx)["valid_until"]


def scenario(env):
    rpc = env.rpc
    trader = rpc.call("eth_accounts")[1]
    weth = deploy(rpc, "MockToken", 18)
    usdc = deploy(rpc, "MockToken", 6)
    pool = deploy(rpc, "FixedPricePool", weth.address, usdc.address)
    for token, amount in ((weth, 2 * WETH), (usdc, 6000 * USDC)):
        for account in (ADDRESS, trader):
            token.send("mint(address,uint256)", account, amount)
            token.send("approve(address,uint256)", pool.address, amount, sender=account)
    pool.send("deposit(uint256,uint256)", 2 * WETH, 6000 * USDC)

    def balances():
        return tuple(token.read("balanceOf(address)", account)[0]
                     for account in (pool.address, trader) for token in (weth, usdc))

    def trade(method, amount, value, update, remaining, *, revert=False):
        before = balances()
        receipt = pool.send(method, amount, value, update, sender=trader, revert=revert)
        direction = 0 if revert else (1 if method == BUY else -1)
        changes = (-amount * direction, value * direction, amount * direction, -value * direction)
        expected = tuple(start + delta for start, delta in zip(before, changes))
        actual = balances()
        quote = pool.read("quote()")
        if actual != expected or quote[0] != update or quote[4] != remaining:
            raise RuntimeError(f"Unexpected settlement: {actual}, expected {expected}, "
                               f"quote={quote}, expected remaining={remaining}")
        env.result.setdefault("swaps", []).append({
            "tx": receipt["transactionHash"], "method": method, "reverted": revert,
            "weth_wei": amount, "usdc_units": value, "remaining_volume_wei": remaining})

    with publication_session(env, pool) as test:
        expiry = publish(test, 100, 3000)
        # Different buy sizes execute at the same ask. A sale uses the rest of the same cap.
        trade(BUY, WETH // 4, 750_375_000, 100, 3 * WETH // 4)
        trade(BUY, 35 * WETH // 100, 1_050_525_000, 100, 4 * WETH // 10)
        trade(SELL, 4 * WETH // 10, 1_199_400_000, 100, 0)
        trade(BUY, WETH // 10, 300_150_000, 100, 0, revert=True)
        if rpc.latest()["timestamp"] >= expiry:
            raise RuntimeError("The quote expired before testing volume exhaustion")

        test.expect_idle()
        expiry = publish(test, 101, 3100)
        rpc.call("evm_setNextBlockTimestamp", [expiry - 1])
        trade(BUY, WETH // 10, 310_155_000, 101, 9 * WETH // 10)
        rpc.call("evm_setNextBlockTimestamp", [expiry])
        trade(BUY, WETH // 10, 310_155_000, 101, 9 * WETH // 10, revert=True)
        if rpc.latest()["timestamp"] != expiry:
            raise RuntimeError("Expiry check did not run at the deadline")

        # A late update consumes a nonce, but cannot refresh an expired quote.
        test.expect_idle()
        previous = pool.read("quote()")
        tx = test.submit(102, 3150)
        attempt = test.result["attempts"][-1]
        rpc.call("evm_setNextBlockTimestamp", [attempt["valid_until"]])
        test.rpc.mine()
        receipt = rpc.call("eth_getTransactionReceipt", [tx])
        if not receipt or receipt["status"] != "0x0" or pool.read("quote()") != previous:
            raise RuntimeError(f"Late publication did not revert cleanly: {receipt}")
        block = int(receipt["blockNumber"], 16)
        test.mm.wait_for_log(f"Publication reverted after expiry: block={block} "
                             f"nonce={attempt['nonce']} tx={tx} update=102")
        env.result["expired_submission"] = tx
        test.expect_idle()
        publish(test, 103, 3200)
        test.expect_idle()
    return "Swaps respected bid/ask, volume and expiry. MM recovered after a late update"


if __name__ == "__main__":
    args = environment.arguments(__doc__)
    sys.exit(environment.run(HERE.name, args, scenario, with_contracts=True))
