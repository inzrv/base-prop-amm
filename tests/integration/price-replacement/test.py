#!/usr/bin/env python3
"""Check that MM recognizes an original transaction mined after a replacement was accepted."""

from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from support.publication import INITIAL_FEES, PublicationTest, main


def scenario(test: PublicationTest):
    nonce = test.initial_nonce
    test.quote(100, 2999, 3001)
    test.mine()
    original = test.expect_pending(nonce, 3000 * 10**8)

    # A head without a new quote must not spend a replacement.
    raw = test.mine_without(original)
    number = int(test.rpc.call("eth_blockNumber"), 16)
    pending = f"Publication pending: block={number} nonce={nonce} tx={original}"
    test.mm.wait("original still pending", lambda: pending in test.mm.logs())
    test.check_submissions()

    # Two updates in the same block should produce one replacement for the latest.
    test.quote(101, 3004, 3006)
    test.quote(102, 3009, 3011)
    test.mine_without(original)
    bumped = tuple((fee * 110 + 99) // 100 for fee in INITIAL_FEES)
    replacement = test.expect_pending(nonce, 3010 * 10**8, bumped)

    # Model a builder that already selected the original. Only the test controls
    # the pool. MM sees a successful replacement response and the next real head.
    test.drop(replacement)
    test.restore(original, raw)
    test.mine()
    test.expect_included(original, update=100)
    if test.rpc.call("eth_getTransactionReceipt", [replacement]) is not None:
        raise RuntimeError("Both attempts for the same nonce have receipts")

    # No new quote is sent. Update 102 is still owed at the initial fees.
    retry = test.expect_pending(nonce + 1, 3010 * 10**8)
    test.mine()
    test.expect_included(retry, update=102)
    test.expect_idle()
    return ("MM replaced the price with both fees raised by 10%, confirmed the original "
            "and published the latest quote once at the next nonce with the initial fees")


if __name__ == "__main__":
    sys.exit(main(HERE.name, __doc__, scenario))
