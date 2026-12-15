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
from support.anvil import ADDRESS, HASH


BLOCK = re.compile(rf"\[base\] Block number=(\d+) hash=({HASH}) parent=({HASH})$")
NONCE = re.compile(rf"\[application\] Account nonce: block=(\d+) hash=({HASH}) "
                   r"address=(0x[0-9a-fA-F]{40}) nonce=(\d+)$")
MAX_CHUNK = 64 * 1024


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


class LogReader:
    """Consume complete log lines once, including lines split across writes."""

    def __init__(self, mm, stream):
        self.mm = mm
        self.stream = stream
        self.pending = b""

    def wait(self, description, matches):
        def read_lines():
            while True:
                chunk = self.stream.readline(MAX_CHUNK + 1)
                self.pending += chunk
                if len(self.pending) > MAX_CHUNK:
                    raise RuntimeError("market-maker log contains an excessively long line")
                if not chunk.endswith(b"\n"):
                    return False
                line = self.pending.decode("utf-8", errors="replace").rstrip("\r\n")
                self.pending = b""
                if matches(line):
                    return True

        self.mm.wait(description, read_lines)

    def expect_block(self, expected):
        def matches(line):
            if "[base] Block " not in line:
                return False
            match = BLOCK.search(line)
            actual = None if match is None else {
                "number": int(match[1]), "hash": match[2].lower(), "parent_hash": match[3].lower()}
            if actual != expected:
                raise RuntimeError(f"unexpected Base header: {line[-500:]}; expected {expected}")
            return True
        self.wait(f"block {expected['number']} ({expected['hash']})", matches)


def scenario(env):
    args, rpc, result = env.args, env.rpc, env.result
    result["expected_blocks"] = []
    with socket.socket() as offline_binance:
        # Keep Binance disconnected throughout this scenario.
        offline_binance.bind(("127.0.0.1", 0))
        port = offline_binance.getsockname()[1]
        with env.market_maker(port, address=args.address) as mm, mm.log_path.open("rb") as stream:
            log = LogReader(mm, stream)
            previous = rpc.latest()
            for _ in range(args.blocks):
                rpc.call("anvil_mine", ["0x1"])
                block = rpc.latest()
                if (block["number"] != previous["number"] + 1
                        or block["parent_hash"] != previous["hash"]):
                    raise RuntimeError("Anvil did not advance by exactly one linked block")
                result["expected_blocks"].append(block)
                log.expect_block(block)
                block_tag = hex(block["number"])
                raw_nonce = rpc.call("eth_getTransactionCount", [args.address, block_tag])
                if (not isinstance(raw_nonce, str)
                        or not re.fullmatch(r"0x(?:0|[1-9a-fA-F][0-9a-fA-F]*)", raw_nonce)):
                    raise RuntimeError(f"invalid nonce quantity: {raw_nonce!r}")
                expected_nonce = int(raw_nonce, 16)

                def matches_nonce(line):
                    if "[application] Account nonce:" not in line:
                        return False
                    match = NONCE.search(line)
                    if (match is None or int(match[1]) != block["number"]
                            or match[2].lower() != block["hash"]
                            or match[3].lower() != args.address
                            or int(match[4]) != expected_nonce):
                        raise RuntimeError(f"unexpected account nonce: {line[-500:]}")
                    return True

                log.wait(f"nonce for block {block_tag}", matches_nonce)
                result.setdefault("nonce_checks", []).append({
                    "block": block["number"], "block_hash": block["hash"],
                    "address": args.address, "nonce": expected_nonce})
                previous = block
    return (f"market maker received {args.blocks} linked Anvil blocks, queried each nonce, "
            "and stopped cleanly")


if __name__ == "__main__":
    args = environment.arguments(__doc__, configure=configure)
    sys.exit(environment.run(HERE.name, args, scenario))
