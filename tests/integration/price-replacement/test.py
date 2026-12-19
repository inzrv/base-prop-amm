#!/usr/bin/env python3
"""Check that MM recognizes an original transaction mined after a replacement was accepted."""

from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from support.publication import INITIAL_FEES, PublicationTest, bumped_fees, main


def scenario(test: PublicationTest):
    nonce = test.initial_nonce
    original = test.submit(100, 3000)

    # A head without a new quote must not spend a replacement.
    raw = test.mine_without(original)
    number = test.rpc.latest()["number"]
    test.mm.wait_for_log(f"Publication pending: block={number} nonce={nonce} tx={original}")
    test.check_submissions()

    # Two updates in the same block should produce one replacement for the latest.
    test.quote(101, 3005)
    test.quote(102, 3010)
    test.mine_without(original)
    replacement = test.expect_pending(nonce, 102, bumped_fees(INITIAL_FEES))

    # Model a builder that already selected the original. Only the test controls
    # the pool. MM sees a successful replacement response and the next real head.
    test.drop(replacement)
    test.restore(original, raw)
    test.rpc.mine()
    test.expect_included(original)
    if test.rpc.call("eth_getTransactionReceipt", [replacement]) is not None:
        raise RuntimeError("Both attempts for the same nonce have receipts")

    # No new quote is sent. Update 102 is still owed at the initial fees.
    retry = test.expect_pending(nonce + 1, 102)
    test.rpc.mine()
    test.expect_included(retry)
    test.expect_idle()
    return ("MM replaced a pool quote at +10% fees, confirmed the original "
            "and published the latest bid/ask at the next nonce with the initial fees")


if __name__ == "__main__":
    sys.exit(main(HERE.name, __doc__, scenario, "LocalPool"))
