"""Compile once and deploy a fresh PriceFeed on each test node."""

import json
from pathlib import Path
import re

from .anvil import ADDRESS
from .process import run_command


ROOT = Path(__file__).resolve().parents[3]
BUILD = ROOT / "build/integration/contracts"
PRICE_FEED = BUILD / "out/PriceFeed.sol/PriceFeed.json"


def build():
    run_command(["forge", "build", "--root", ROOT / "contracts",
                 "--out", BUILD / "out", "--cache-path", BUILD / "cache"])


def deploy_price_feed(rpc):
    bytecode = json.loads(PRICE_FEED.read_text())["bytecode"]["object"]
    if not re.fullmatch(r"0x(?:[a-fA-F0-9]{2})+", bytecode):
        raise RuntimeError("Invalid PriceFeed bytecode")
    tx = rpc.call("eth_sendTransaction", [{"from": ADDRESS, "data": bytecode, "gas": "0x100000"}])
    rpc.call("anvil_mine", ["0x1"])
    receipt = rpc.call("eth_getTransactionReceipt", [tx])
    if not receipt or receipt["status"] != "0x1":
        raise RuntimeError(f"PriceFeed deployment failed: {tx}")
    contract = receipt["contractAddress"].lower()
    if rpc.call("eth_getCode", [contract, "latest"]) == "0x":
        raise RuntimeError("Missing PriceFeed bytecode after deployment")

    def read(selector):
        return rpc.call("eth_call", [{"to": contract, "data": selector}, "latest"])

    if read("0x8c72c54e") != "0x" + "0" * 24 + ADDRESS[2:]:
        raise RuntimeError("PriceFeed publisher must be the first Anvil account")
    if int(read("0x2e0f2625"), 16) != 8 or int(read("0xa035b1fe"), 16) != 0:
        raise RuntimeError("Expected a fresh PriceFeed with eight decimals and a zero price")
    return contract
