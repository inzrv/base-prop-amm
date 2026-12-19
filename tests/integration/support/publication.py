"""Shared setup and assertions for publication and swap scenarios."""

from contextlib import contextmanager
from dataclasses import dataclass
import os
import re
import signal

from . import environment
from .anvil import ADDRESS, Rpc
from .binance import QuoteFeed
from .contracts import deploy_price_feed
from .market_maker import MarketMaker


PRICE_UPDATED = "0x945c1c4e99aa89f648fbfe3df471b916f719e16d960fcec0737d4d56bd696838"
ACCEPTED = re.compile(r"Publication accepted: nonce=(\d+) tx=(0x[0-9a-f]{64})")
SUBMITTED = re.compile(r"Publication submitting: .*?tx=(0x[0-9a-f]{64})")
# Exercise rounding up in both fee fields on every replacement.
INITIAL_FEES = (100_000_000_001, 1_000_001)


@dataclass
class PublicationTest:
    rpc: Rpc
    mm: MarketMaker
    feed: QuoteFeed
    result: dict
    contract: str
    initial_nonce: int

    def quote(self, update, bid, ask):
        self.feed.send(update, str(bid), str(ask))
        self.mm.wait(f"quote {update}",
                     lambda: re.search(rf"\[binance\].* update={update}$", self.mm.logs(), re.MULTILINE))

    def mine(self):
        self.rpc.call("anvil_mine", ["0x1"])

    def price(self):
        value = self.rpc.call("eth_call", [{"to": self.contract, "data": "0xa035b1fe"}, "latest"])
        return int(value, 16)

    def check_submissions(self):
        expected = [(str(tx["nonce"]), tx["hash"]) for tx in self.result["attempts"]]
        logs = self.mm.logs()
        if (ACCEPTED.findall(logs) != expected or
                SUBMITTED.findall(logs) != [tx for _, tx in expected]):
            raise RuntimeError("Unexpected MM submission or acceptance")

    def wait_for_acceptance(self, index):
        self.mm.wait(f"submission {index + 1}", lambda: len(ACCEPTED.findall(self.mm.logs())) > index)
        return ACCEPTED.findall(self.mm.logs())[index][1]

    def expect_pending(self, nonce, price, fees=INITIAL_FEES):
        attempts = self.result.setdefault("attempts", [])
        tx_hash = self.wait_for_acceptance(len(attempts))
        if any(tx["hash"] == tx_hash for tx in attempts):
            raise RuntimeError(f"Duplicate transaction hash: {tx_hash}")
        tx = self.rpc.call("eth_getTransactionByHash", [tx_hash])
        expected_data = "0x8d6cc56d" + f"{price:064x}"
        if (not tx or tx["hash"] != tx_hash or tx["blockHash"] is not None
                or tx["from"].lower() != ADDRESS or tx["to"].lower() != self.contract
                or int(tx["nonce"], 16) != nonce or tx["input"] != expected_data
                or tx["type"] != "0x2" or int(tx["chainId"], 16) != self.rpc.chain_id):
            raise RuntimeError(f"Unexpected signed transaction: {tx}")
        actual = (int(tx["maxFeePerGas"], 16), int(tx["maxPriorityFeePerGas"], 16))
        if actual != fees:
            raise RuntimeError(f"Expected max and priority fees {fees}, got {actual}")
        if self.rpc.call("txpool_status") != {"pending": "0x1", "queued": "0x0"}:
            raise RuntimeError("Expected exactly one transaction in the pool")
        attempts.append({"hash": tx_hash, "nonce": nonce, "price": price,
                         "max_fee_per_gas": actual[0], "max_priority_fee_per_gas": actual[1]})
        self.check_submissions()
        return tx_hash

    def drop(self, tx_hash):
        if self.rpc.call("anvil_dropTransaction", [tx_hash]) != tx_hash:
            raise RuntimeError(f"Cannot withhold pending transaction {tx_hash}")

    def restore(self, tx_hash, raw):
        if self.rpc.call("eth_sendRawTransaction", [raw]) != tx_hash:
            raise RuntimeError("Resubmitting the original bytes changed the hash")

    def mine_without(self, tx_hash):
        # Queue a real head and restore the pending transaction before MM processes it.
        raw = self.rpc.call("eth_getRawTransactionByHash", [tx_hash])
        if not isinstance(raw, str) or not raw.startswith("0x02"):
            raise RuntimeError("Cannot retain the signed EIP-1559 transaction")
        self.drop(tx_hash)
        try:
            self.mm.process.send_signal(signal.SIGSTOP)
            self.mm.wait("MM paused", lambda: os.WIFSTOPPED(
                os.waitpid(self.mm.process.pid, os.WUNTRACED | os.WNOHANG)[1]))
            self.mine()
            self.restore(tx_hash, raw)
        finally:
            self.mm.process.send_signal(signal.SIGCONT)
        if (self.rpc.call("eth_getTransactionReceipt", [tx_hash]) is not None or
                int(self.rpc.call("eth_getTransactionCount", [ADDRESS, "latest"]), 16)
                != self.initial_nonce or self.price() != 0):
            raise RuntimeError("Unexpected inclusion or state change while waiting")
        return raw

    def wait_for_confirmation(self, tx_hash, nonce, update):
        receipt = self.rpc.call("eth_getTransactionReceipt", [tx_hash])
        if not receipt or receipt["status"] != "0x1" or receipt["transactionHash"] != tx_hash:
            raise RuntimeError(f"Transaction did not succeed: {tx_hash}")
        number = int(receipt["blockNumber"], 16)
        message = f"Publication included: block={number} nonce={nonce} tx={tx_hash} update={update} "
        self.mm.wait(f"MM confirmation of update {update} at nonce {nonce}",
                     lambda: message in self.mm.logs())
        return receipt

    def expect_included(self, tx_hash, update):
        attempt = next(tx for tx in self.result["attempts"] if tx["hash"] == tx_hash)
        nonce, price = attempt["nonce"], attempt["price"]
        receipt = self.wait_for_confirmation(tx_hash, nonce, update)
        transactions = self.result.setdefault("transactions", [])
        previous = transactions[-1]["price"] if transactions else 0
        events = [event for event in receipt["logs"] if event["address"].lower() == self.contract]
        if (len(events) != 1 or events[0]["topics"] != [PRICE_UPDATED]
                or events[0]["data"] != "0x" + f"{previous:064x}{price:064x}"):
            raise RuntimeError(f"Unexpected PriceUpdated event: {events}")
        if self.price() != price:
            raise RuntimeError("Stored contract price does not match the quote")
        if int(self.rpc.call("eth_getTransactionCount", [ADDRESS, "latest"]), 16) != nonce + 1:
            raise RuntimeError("Account nonce did not advance exactly once")
        transactions.append({"hash": tx_hash, "nonce": nonce, "price": price, "update": update,
                             "receipt": receipt})

    def expect_idle(self):
        self.mm.wait("unchanged quote suppression",
                     lambda: "reason=quote already published" in self.mm.logs())
        self.check_submissions()
        if self.rpc.call("txpool_status") != {"pending": "0x0", "queued": "0x0"}:
            raise RuntimeError("Unexpected transaction after the last receipt")


@contextmanager
def publication_session(env, contract, *, symbol="ETHUSDT", pool=None):
    nonce = int(env.rpc.call("eth_getTransactionCount", [ADDRESS, "latest"]), 16)
    env.result.update(contract_address=contract, initial_nonce=nonce)
    publication = {
        "contract_address": contract, "chain_id": env.rpc.chain_id,
        "private_key_env": "MM_INTEGRATION_KEY", "symbol": symbol,
        "gas_limit": 150000 if pool else 100000, "max_fee_per_gas": INITIAL_FEES[0],
        "max_priority_fee_per_gas": INITIAL_FEES[1], "max_quote_age_ms": 60000,
        "max_replacements": 3,
    }
    if pool:
        publication["pool"] = pool
    with QuoteFeed(env.args.timeout, symbol) as feed:
        with env.market_maker(feed.port, publication=publication) as mm:
            yield PublicationTest(env.rpc, mm, feed, env.result, contract, nonce)


def main(name, description, scenario):
    def run(env):
        with publication_session(env, deploy_price_feed(env.rpc)) as test:
            return scenario(test)

    return environment.run(name, environment.arguments(description), run, with_contracts=True)
