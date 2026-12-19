"""Compile once and deploy fresh contracts on each test node."""

from dataclasses import dataclass
import json
from pathlib import Path
import re

from .anvil import ADDRESS, Rpc
from .process import run_command


ROOT = Path(__file__).resolve().parents[3]
BUILD = ROOT / "build/integration/contracts"


def artifact(name):
    return BUILD / "out" / f"{name}.sol" / f"{name}.json"


def built():
    names = ("PriceFeed", "FixedPricePool", "LocalPool", "MockToken")
    return all(artifact(name).is_file() for name in names)


def build():
    run_command(["forge", "build", "--root", ROOT / "contracts",
                 "--out", BUILD / "out", "--cache-path", BUILD / "cache"])


def words(args):
    """Encode the static address and unsigned integer arguments used by these tests."""
    return "".join(f"{int(arg, 16) if isinstance(arg, str) else arg:064x}" for arg in args)


def transact(rpc, tx, *, revert=False):
    tx_hash = rpc.call("eth_sendTransaction", [tx])
    rpc.mine()
    receipt = rpc.call("eth_getTransactionReceipt", [tx_hash])
    if not receipt or receipt["status"] != ("0x0" if revert else "0x1"):
        raise RuntimeError(f"Unexpected transaction result for {tx_hash}: {receipt}")
    return receipt


@dataclass
class Contract:
    rpc: Rpc
    address: str
    selectors: dict

    def data(self, signature, args):
        return "0x" + self.selectors[signature] + words(args)

    def send(self, signature, *args, sender=ADDRESS, revert=False):
        tx = {"from": sender, "to": self.address, "data": self.data(signature, args),
              "gas": "0x100000"}
        return transact(self.rpc, tx, revert=revert)

    def expect_event(self, receipt, signature, args, *, indexed=()):
        topic = self.rpc.call("web3_sha3", ["0x" + signature.encode().hex()])
        topics = [topic] + ["0x" + words([value]) for value in indexed]
        events = [log for log in receipt["logs"] if log["address"].lower() == self.address]
        if (len(events) != 1 or events[0]["topics"] != topics
                or events[0]["data"] != "0x" + words(args)):
            raise RuntimeError(f"Unexpected {signature} event: {events}")

    def read(self, signature, *args):
        tx = {"to": self.address, "data": self.data(signature, args)}
        result = self.rpc.call("eth_call", [tx, "latest"])[2:]
        if not result or len(result) % 64:
            raise RuntimeError(f"Invalid return data for {signature}: {result}")
        return tuple(int(result[i:i + 64], 16) for i in range(0, len(result), 64))


def deploy(rpc, name, *args):
    compiled = json.loads(artifact(name).read_text())
    bytecode = compiled["bytecode"]["object"]
    if not re.fullmatch(r"0x(?:[a-fA-F0-9]{2})+", bytecode):
        raise RuntimeError(f"Invalid {name} bytecode")
    receipt = transact(rpc, {"from": ADDRESS, "data": bytecode + words(args), "gas": "0x300000"})
    address = receipt["contractAddress"].lower()
    if rpc.call("eth_getCode", [address, "latest"]) == "0x":
        raise RuntimeError(f"Missing {name} bytecode after deployment")
    return Contract(rpc, address, compiled["methodIdentifiers"])
