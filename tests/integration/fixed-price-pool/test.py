#!/usr/bin/env python3
"""Check executable MM quotes, token settlement, shared volume and expiry on Anvil."""

from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from support import environment
from support.anvil import ADDRESS
from support.contracts import deploy
from support.publication import publication_session


WETH = 10**18
USDC = 10**6
BUY = "buyWeth(uint128,uint256,uint64)"
SELL = "sellWeth(uint128,uint256,uint64)"
OPTIONS = {"spread_bps": 10, "max_volume_weth": "1", "ttl_seconds": 60}


def timestamp(rpc):
    return int(rpc.call("eth_getBlockByNumber", ["latest", False])["timestamp"], 16)


def wait_for_last_head(test):
    # Finish processing the previous swap before offering a new quote.
    last = test.rpc.latest()["number"]
    skipped = f"Publication skipped: block={last} reason=quote already processed"
    test.mm.wait("last processed head", lambda: skipped in test.mm.logs())


def submit(test, update, midpoint):
    nonce = int(test.rpc.call("eth_getTransactionCount", [ADDRESS, "latest"]), 16)
    test.quote(update, midpoint - 1, midpoint + 1)
    test.mine()
    tx = test.wait_for_acceptance(nonce - test.initial_nonce)
    return tx, nonce, timestamp(test.rpc)


def publish(test, pool, update, midpoint, bid, ask):
    quotes = test.result.setdefault("quotes", [])
    tx, nonce, head_time = submit(test, update, midpoint)
    test.mine()
    test.wait_for_confirmation(tx, nonce, update)
    quote = pool.read("quote()")
    expiry = quote[3]
    if quote != (update, bid, ask, expiry, WETH):
        raise RuntimeError(f"Incorrect fixed-price quote: {quote}")
    if not timestamp(test.rpc) < expiry <= head_time + OPTIONS["ttl_seconds"]:
        raise RuntimeError(f"Unexpected expiry: {expiry} for submission head {head_time}")
    quotes.append({"tx": tx, "id": update, "bid": bid, "ask": ask, "valid_until": expiry})
    return expiry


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

    with publication_session(env, pool.address, symbol="ETHUSDC", pool=OPTIONS) as test:
        expiry = publish(test, pool, 100, 3000, 299_850_000_000, 300_150_000_000)
        # Different buy sizes execute at the same ask. A sale uses the rest of the same cap.
        trade(BUY, WETH // 4, 750_375_000, 100, 3 * WETH // 4)
        trade(BUY, 35 * WETH // 100, 1_050_525_000, 100, 4 * WETH // 10)
        trade(SELL, 4 * WETH // 10, 1_199_400_000, 100, 0)
        trade(BUY, WETH // 10, 300_150_000, 100, 0, revert=True)
        if timestamp(rpc) >= expiry:
            raise RuntimeError("The quote expired before testing volume exhaustion")

        wait_for_last_head(test)
        expiry = publish(test, pool, 101, 3100, 309_845_000_000, 310_155_000_000)
        rpc.call("evm_setNextBlockTimestamp", [expiry - 1])
        trade(BUY, WETH // 10, 310_155_000, 101, 9 * WETH // 10)
        rpc.call("evm_setNextBlockTimestamp", [expiry])
        trade(BUY, WETH // 10, 310_155_000, 101, 9 * WETH // 10, revert=True)
        if timestamp(rpc) != expiry:
            raise RuntimeError("Expiry check did not run at the deadline")

        # A late update consumes a nonce, but cannot refresh an expired quote.
        wait_for_last_head(test)
        previous = pool.read("quote()")
        tx, nonce, head_time = submit(test, 102, 3150)
        rpc.call("evm_setNextBlockTimestamp", [head_time + OPTIONS["ttl_seconds"]])
        test.mine()
        receipt = rpc.call("eth_getTransactionReceipt", [tx])
        if not receipt or receipt["status"] != "0x0" or pool.read("quote()") != previous:
            raise RuntimeError(f"Late publication did not revert cleanly: {receipt}")
        block = int(receipt["blockNumber"], 16)
        message = f"Publication reverted after expiry: block={block} nonce={nonce} tx={tx} update=102"
        test.mm.wait("expired publication", lambda: message in test.mm.logs())
        env.result["expired_submission"] = tx
        wait_for_last_head(test)
        publish(test, pool, 103, 3200, 319_840_000_000, 320_160_000_000)
    return "Fixed-price swaps respected bid/ask, volume and expiry. MM recovered after a late update"


if __name__ == "__main__":
    args = environment.arguments(__doc__)
    sys.exit(environment.run(HERE.name, args, scenario, with_contracts=True))
