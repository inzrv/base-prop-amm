#!/usr/bin/env python3
"""Check Application block delivery, HTTP nonce queries, and graceful shutdown."""

import argparse
from pathlib import Path
import re
import socket
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from support import environment
from support.anvil import ADDRESS


def positive_integer(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return number


def account_address(value):
    if not re.fullmatch(r"0x[0-9a-fA-F]{40}", value):
        raise argparse.ArgumentTypeError("must be a 20-byte hexadecimal address")
    return value.lower()


def configure(parser):
    parser.add_argument("--address", type=account_address, default=ADDRESS,
                        help="account whose nonce Application reads")
    parser.add_argument("--blocks", type=positive_integer, default=2)


def expect_next(mm, stream, prefix, expected):
    def matches():
        while True:
            start = stream.tell()
            line = stream.readline()
            if not line.endswith("\n"):
                stream.seek(start)  # Retry a partial line after the next flush.
                return False
            if prefix in line:
                if not line.endswith(prefix + expected + "\n"):
                    raise RuntimeError(f"Expected {prefix}{expected}, got {line.strip()}")
                return True

    mm.wait(prefix + expected, matches)


def scenario(env):
    args, rpc = env.args, env.rpc
    blocks, checks = [], []
    env.result.update(expected_blocks=blocks, nonce_checks=checks)
    with socket.socket() as offline_binance:
        # Keep Binance disconnected throughout this scenario.
        offline_binance.bind(("127.0.0.1", 0))
        port = offline_binance.getsockname()[1]
        with env.market_maker(port, address=args.address) as mm, mm.log_path.open() as stream:
            previous = rpc.latest()
            for _ in range(args.blocks):
                rpc.mine()
                block = rpc.latest(previous)
                number, block_hash = block["number"], block["hash"]
                blocks.append(block)
                expect_next(mm, stream, "[base] Block ",
                            f"number={number} hash={block_hash} parent={previous['hash']}")
                nonce = rpc.nonce(args.address, hex(number))
                expect_next(mm, stream, "[application] Account nonce: ",
                            f"block={number} hash={block_hash} address={args.address} nonce={nonce}")
                checks.append({"block": number, "block_hash": block_hash,
                               "address": args.address, "nonce": nonce})
                previous = block
    return (f"Market maker received {args.blocks} linked Anvil blocks, queried each nonce, "
            "and stopped cleanly")


if __name__ == "__main__":
    args = environment.arguments(__doc__, configure=configure)
    sys.exit(environment.run(HERE.name, args, scenario))
