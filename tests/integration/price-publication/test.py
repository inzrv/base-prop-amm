#!/usr/bin/env python3
"""Check replacement fees, the attempt limit and the latest quote after inclusion."""

from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from support.publication import INITIAL_FEES, PublicationTest, main


def scenario(test: PublicationTest):
    nonce = test.initial_nonce
    test.quote(97, 70, 72)
    test.mine()
    hashes = [test.expect_pending(nonce, 71 * 10**8)]
    fees = INITIAL_FEES
    for update, bid in ((98, 80), (99, 90), (100, 100)):
        test.quote(update, bid, bid + 2)
        test.mine_without(hashes[-1])
        fees = tuple((fee * 110 + 99) // 100 for fee in fees)
        hashes.append(test.expect_pending(nonce, (bid + 1) * 10**8, fees))

    # The replacement budget is spent. The last attempt must stay pending.
    winner = hashes[-1]
    test.result["withheld_transaction_hash"] = winner
    waiting = test.result["waiting_blocks"] = []
    previous = test.rpc.call("eth_getBlockByNumber", ["latest", False])
    for update, bid in ((101, 150), (102, 175), (103, 200)):
        test.quote(update, bid, bid + 2)
        test.mine_without(winner)
        block = test.rpc.call("eth_getBlockByNumber", ["latest", False])
        number = int(block["number"], 16)
        if (number != int(previous["number"], 16) + 1 or block["parentHash"] != previous["hash"]):
            raise RuntimeError("Anvil advanced outside the test during delayed inclusion")
        pending = f"Publication pending: block={number} nonce={nonce} tx={winner}"

        # Wait after each head so coalescing cannot hide an unprocessed block.
        def at_limit():
            logs = test.mm.logs()
            return pending in logs and logs.count("reason=replacement limit") == len(waiting) + 1

        test.mm.wait(f"pending publication at block {number}", at_limit)
        test.check_submissions()
        if "Publication included:" in test.mm.logs():
            raise RuntimeError("MM confirmed a transaction before inclusion")
        waiting.append({"number": number, "hash": block["hash"], "pending_nonce": nonce,
                        "pending_hash": winner, "quote_update": update})
        previous = block

    test.mine()
    test.expect_included(winner, update=100)
    if any(test.rpc.call("eth_getTransactionReceipt", [tx]) is not None for tx in hashes[:-1]):
        raise RuntimeError("A superseded transaction has a receipt")
    second = test.expect_pending(nonce + 1, 201 * 10**8)
    test.mine()
    test.expect_included(second, update=103)
    test.expect_idle()
    return ("MM replaced one nonce 3 times with 10% fee bumps, waited 3 blocks at the "
            "limit, confirmed the winning price and published the latest quote at the next nonce")


if __name__ == "__main__":
    sys.exit(main(HERE.name, __doc__, scenario))
