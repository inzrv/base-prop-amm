#!/usr/bin/env python3
"""Check replacement fees, the attempt limit and the latest quote after inclusion."""

from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from support.publication import INITIAL_FEES, PublicationTest, bumped_fees, main


def scenario(test: PublicationTest):
    nonce = test.initial_nonce
    hashes = [test.submit(97, 71)]
    fees = INITIAL_FEES
    for update, midpoint in ((98, 81), (99, 91), (100, 101)):
        test.quote(update, midpoint)
        test.mine_without(hashes[-1])
        fees = bumped_fees(fees)
        hashes.append(test.expect_pending(nonce, update, fees))

    # The replacement budget is spent. The last attempt must stay pending.
    winner = hashes[-1]
    test.result["withheld_transaction_hash"] = winner
    waiting = test.result["waiting_blocks"] = []
    previous = test.rpc.latest()
    for update, midpoint in ((101, 151), (102, 176), (103, 201)):
        test.quote(update, midpoint)
        test.mine_without(winner)
        block = test.rpc.latest(previous)
        number = block["number"]
        pending = f"Publication pending: block={number} nonce={nonce} tx={winner}"

        # Wait after each head so coalescing cannot hide an unprocessed block.
        def at_limit():
            logs = test.mm.logs()
            return pending in logs and logs.count("reason=replacement limit") == len(waiting) + 1

        test.mm.wait(f"pending publication at block {number}", at_limit)
        test.check_submissions()
        if "Publication included:" in test.mm.logs() or test.contract.read("price()") != (0,):
            raise RuntimeError("MM confirmed a transaction before inclusion")
        waiting.append({"number": number, "hash": block["hash"], "pending_nonce": nonce,
                        "pending_hash": winner, "quote_update": update})
        previous = block

    test.rpc.mine()
    test.expect_included(winner)
    if any(test.rpc.call("eth_getTransactionReceipt", [tx]) is not None for tx in hashes[:-1]):
        raise RuntimeError("A superseded transaction has a receipt")
    second = test.expect_pending(nonce + 1, 103)
    test.rpc.mine()
    test.expect_included(second)
    test.expect_idle()
    return ("MM replaced one nonce 3 times with 10% fee bumps, waited 3 blocks at the "
            "limit, confirmed the winning price and published the latest quote at the next nonce")


if __name__ == "__main__":
    sys.exit(main(HERE.name, __doc__, scenario, "PriceFeed"))
