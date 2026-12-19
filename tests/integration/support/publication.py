"""Common checks for signed price and pool updates on a private Anvil."""

from contextlib import contextmanager
from dataclasses import dataclass, field
import math
import os
import re
import signal
import time

from . import environment
from .anvil import ADDRESS, HASH, Rpc
from .binance import QuoteFeed
from .contracts import Contract, deploy
from .market_maker import MarketMaker


ACCEPTED = re.compile(rf"Publication accepted: nonce=(\d+) tx=({HASH})")
SUBMITTED = re.compile(rf"Publication submitting: .*?tx=({HASH})")
# Exercise rounding up in both fee fields on every replacement.
INITIAL_FEES = (100_000_000_001, 1_000_001)
POOL_SETTINGS = {"spread_bps": 10, "max_volume_weth": "1", "ttl_seconds": 60}
UPDATE_QUOTE = "updateQuote(uint64,uint64,uint64,uint128,uint64)"
WETH = 10**18


def bumped_fees(fees):
    return tuple((fee * 110 + 99) // 100 for fee in fees)


@dataclass
class PublicationTest:
    rpc: Rpc
    mm: MarketMaker
    feed: QuoteFeed
    result: dict
    contract: Contract
    initial_nonce: int
    quotes: dict = field(default_factory=dict)

    def quote(self, update, midpoint):
        self.quotes[update] = (midpoint, time.monotonic())
        self.feed.send(update, midpoint)
        logged = re.compile(rf"\[binance\].* update={update}$", re.MULTILINE)
        self.mm.wait(f"quote {update}", lambda: logged.search(self.mm.logs()))

    def submit(self, update, midpoint):
        nonce = self.rpc.nonce()
        self.quote(update, midpoint)
        self.rpc.mine()
        return self.expect_pending(nonce, update)

    def check_submissions(self):
        expected = [(str(tx["nonce"]), tx["hash"]) for tx in self.result["attempts"]]
        logs = self.mm.logs()
        if (ACCEPTED.findall(logs) != expected or
                SUBMITTED.findall(logs) != [tx for _, tx in expected]):
            raise RuntimeError("Unexpected MM submission or acceptance")

    def check_calldata(self, attempt, data):
        update = attempt["update"]
        midpoint, sent_at = self.quotes[update]
        if UPDATE_QUOTE in self.contract.selectors:
            # Expected bid and ask at a full spread of 10 bps, scaled to eight decimals.
            bid, ask = midpoint * 99_950_000, midpoint * 100_050_000
            expiry = int(data[-64:], 16)
            latest = self.rpc.latest()["timestamp"] + POOL_SETTINGS["ttl_seconds"]
            # MM receives the quote after send starts and submits before we see acceptance.
            if not latest - math.floor(time.monotonic() - sent_at) <= expiry <= latest:
                raise RuntimeError(f"Unexpected expiry {expiry} for update {update}")
            expected = self.contract.data(UPDATE_QUOTE, (update, bid, ask, WETH, expiry))
            attempt.update(bid=bid, ask=ask, volume_wei=WETH, valid_until=expiry)
        else:
            attempt["price"] = midpoint * 10**8
            expected = self.contract.data("updatePrice(uint256)", (attempt["price"],))
        if data != expected:
            raise RuntimeError(f"Expected {expected} for update {update}, got {data}")

    def expect_pending(self, nonce, update, fees=INITIAL_FEES):
        attempts = self.result.setdefault("attempts", [])
        index = len(attempts)

        def accepted():
            matches = ACCEPTED.findall(self.mm.logs())
            return matches[index][1] if len(matches) > index else None

        tx_hash = self.mm.wait(f"submission {index + 1}", accepted)
        tx = self.rpc.call("eth_getTransactionByHash", [tx_hash])
        if (not tx or tx["hash"] != tx_hash or tx["blockHash"] is not None
                or tx["from"].lower() != ADDRESS or tx["to"].lower() != self.contract.address
                or int(tx["nonce"], 16) != nonce
                or tx["type"] != "0x2" or int(tx["chainId"], 16) != self.rpc.chain_id):
            raise RuntimeError(f"Unexpected signed transaction: {tx}")
        actual = (int(tx["maxFeePerGas"], 16), int(tx["maxPriorityFeePerGas"], 16))
        if actual != fees:
            raise RuntimeError(f"Expected max and priority fees {fees}, got {actual}")
        if self.rpc.call("txpool_status") != {"pending": "0x1", "queued": "0x0"}:
            raise RuntimeError("Expected exactly one transaction in the pool")
        attempt = {"hash": tx_hash, "nonce": nonce, "update": update,
                   "max_fee_per_gas": actual[0], "max_priority_fee_per_gas": actual[1]}
        self.check_calldata(attempt, tx["input"])
        attempts.append(attempt)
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
        self.drop(tx_hash)
        try:
            self.mm.process.send_signal(signal.SIGSTOP)
            self.mm.wait("MM paused", lambda: os.WIFSTOPPED(
                os.waitpid(self.mm.process.pid, os.WUNTRACED | os.WNOHANG)[1]))
            self.rpc.mine()
            self.restore(tx_hash, raw)
        finally:
            self.mm.process.send_signal(signal.SIGCONT)
        if (self.rpc.call("eth_getTransactionReceipt", [tx_hash]) is not None or
                self.rpc.nonce() != self.initial_nonce):
            raise RuntimeError("Unexpected inclusion while waiting")
        return raw

    def expect_included(self, tx_hash):
        attempt = next(tx for tx in self.result["attempts"] if tx["hash"] == tx_hash)
        nonce, update = attempt["nonce"], attempt["update"]
        receipt = self.rpc.call("eth_getTransactionReceipt", [tx_hash])
        if not receipt or receipt["status"] != "0x1" or receipt["transactionHash"] != tx_hash:
            raise RuntimeError(f"Transaction did not succeed: {tx_hash}")
        number = int(receipt["blockNumber"], 16)
        self.mm.wait_for_log(f"Publication included: block={number} nonce={nonce} "
                             f"tx={tx_hash} update={update} ")
        if self.rpc.nonce() != nonce + 1:
            raise RuntimeError("Account nonce did not advance exactly once")
        transactions = self.result.setdefault("transactions", [])
        if "valid_until" in attempt:
            bid, ask, expiry = attempt["bid"], attempt["ask"], attempt["valid_until"]
            self.contract.expect_event(receipt, "QuoteUpdated(uint64,uint64,uint64,uint128,uint64)",
                                       (bid, ask, WETH, expiry), indexed=(update,))
            if self.contract.read("quote()") != (update, bid, ask, expiry, WETH):
                raise RuntimeError(f"Incorrect fixed-price quote after update {update}")
        else:
            previous = transactions[-1]["price"] if transactions else 0
            price = attempt["price"]
            self.contract.expect_event(receipt, "PriceUpdated(uint256,uint256)", (previous, price))
            if self.contract.read("price()") != (price,):
                raise RuntimeError("Stored contract price does not match the quote")
        transactions.append(dict(attempt, receipt=receipt))
        return attempt

    def expect_idle(self):
        number = self.rpc.latest()["number"]
        self.mm.wait_for_log(f"Publication skipped: block={number} reason=quote already")
        self.check_submissions()
        if self.rpc.call("txpool_status") != {"pending": "0x0", "queued": "0x0"}:
            raise RuntimeError("Unexpected transaction after the last receipt")


@contextmanager
def publication_session(env, contract):
    pool = UPDATE_QUOTE in contract.selectors
    symbol = "ETHUSDC" if pool else "ETHUSDT"
    nonce = env.rpc.nonce()
    env.result.update(contract_address=contract.address, initial_nonce=nonce)
    publication = {
        "contract_address": contract.address, "chain_id": env.rpc.chain_id,
        "private_key_env": "MM_INTEGRATION_KEY", "symbol": symbol,
        "gas_limit": 150000 if pool else 100000, "max_fee_per_gas": INITIAL_FEES[0],
        "max_priority_fee_per_gas": INITIAL_FEES[1], "max_quote_age_ms": 60000,
        "max_replacements": 3,
    }
    if pool:
        publication["pool"] = POOL_SETTINGS
    with QuoteFeed(env.args.timeout, symbol) as feed:
        with env.market_maker(feed.port, publication=publication) as mm:
            yield PublicationTest(env.rpc, mm, feed, env.result, contract, nonce)


def main(name, description, scenario, contract_name):
    def run(env):
        with publication_session(env, deploy(env.rpc, contract_name)) as test:
            return scenario(test)

    return environment.run(name, environment.arguments(description), run, with_contracts=True)
