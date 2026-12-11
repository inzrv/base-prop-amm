#!/usr/bin/env python3
"""Check Binance quotes -> Application -> signed PriceFeed updates on real Anvil."""

import argparse
import base64
import hashlib
import json
import math
import os
from pathlib import Path
import re
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlsplit
from urllib.request import ProxyHandler, Request, build_opener


ROOT = Path(__file__).resolve().parents[3]
ADDRESS = "0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266"
# Public default Anvil key; used only after checking web3_clientVersion.
ANVIL_KEY = "0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80"
PRICE_UPDATED = "0x945c1c4e99aa89f648fbfe3df471b916f719e16d960fcec0737d4d56bd696838"
ACCEPTED = re.compile(r"Publication accepted: nonce=(\d+) tx=(0x[0-9a-f]{64})")
SUBMITTED = re.compile(r"Publication submitting: .*?tx=(0x[0-9a-f]{64})")


def positive_seconds(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise argparse.ArgumentTypeError("must be finite and positive")
    return number


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rpc-url", default=os.environ.get("ANVIL_RPC_URL", "http://anvil:8545"))
    parser.add_argument("--binary", type=Path, default=ROOT / "build/market-maker/market-maker")
    parser.add_argument("--config", type=Path, default=ROOT / "offchain/market-maker/config.json")
    parser.add_argument("--deployment", type=Path, default=ROOT / "build/anvil/price-feed.json")
    parser.add_argument("--timeout", type=positive_seconds, default=15.0)
    parser.add_argument("--output-dir", type=Path,
                        default=ROOT / "build/test-results/price-publication")
    return parser.parse_args()


class Rpc:
    def __init__(self, url, timeout):
        self.url = url
        self.timeout = timeout
        self.opener = build_opener(ProxyHandler({}))
        self.request_id = 0

    def call(self, method, params=None):
        self.request_id += 1
        request = Request(self.url, json.dumps({"jsonrpc": "2.0", "id": self.request_id,
                          "method": method, "params": params or []}).encode(),
                          {"Content-Type": "application/json"})
        with self.opener.open(request, timeout=self.timeout) as response:
            data = response.read(1024 * 1024 + 1)
        if len(data) > 1024 * 1024:
            raise RuntimeError(f"{method}: oversized response")
        body = json.loads(data)
        if (body.get("jsonrpc") != "2.0" or body.get("id") != self.request_id
                or "error" in body or "result" not in body):
            raise RuntimeError(f"{method}: invalid response: {str(body)[:300]}")
        return body["result"]


class QuoteFeed:
    """One local WebSocket connection, sending deterministic bookTicker messages."""

    def __init__(self, timeout):
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(0.2)
        self.port = self.listener.getsockname()[1]
        self.timeout = timeout
        self.connected = threading.Event()
        self.stopped = threading.Event()
        self.connection = None
        self.error = None
        self.thread = threading.Thread(target=self.serve, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def serve(self):
        try:
            while not self.stopped.is_set():
                try:
                    connection, _ = self.listener.accept()
                    break
                except socket.timeout:
                    continue
            else:
                return
            with connection:
                self.connection = connection
                connection.settimeout(self.timeout)
                request = b""
                while b"\r\n\r\n" not in request:
                    chunk = connection.recv(4096)
                    if not chunk or len(request) + len(chunk) > 16384:
                        raise RuntimeError("Invalid quote feed handshake")
                    request += chunk
                headers = dict(line.split(":", 1) for line in request.decode("ascii").split("\r\n")[1:]
                               if ":" in line)
                headers = {key.lower(): value.strip() for key, value in headers.items()}
                accept = base64.b64encode(hashlib.sha1(
                    (headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()
                ).digest()).decode()
                connection.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                                    "Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept +
                                    "\r\n\r\n").encode())
                self.connected.set()
                # The scenario stays shorter than the configured idle timeout. No
                # application messages are expected from this receive-only client.
                connection.settimeout(0.2)
                while not self.stopped.is_set():
                    try:
                        if not connection.recv(4096):
                            break
                    except socket.timeout:
                        continue
        except Exception as error:
            if not self.stopped.is_set():
                self.error = error
        finally:
            self.connected.set()

    def send(self, update, bid, ask):
        if not self.connected.wait(self.timeout) or self.error or self.connection is None:
            raise RuntimeError(f"Quote feed did not connect: {self.error}")
        payload = json.dumps({"u": update, "s": "ETHUSDT", "b": bid, "B": "1",
                              "a": ask, "A": "1"}, separators=(",", ":")).encode()
        header = bytes([0x81, len(payload)]) if len(payload) < 126 else b"\x81\x7e" + struct.pack(
            "!H", len(payload))
        self.connection.sendall(header + payload)

    def __exit__(self, *_):
        self.stopped.set()
        if self.connection is not None:
            try:
                self.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        self.listener.close()
        self.thread.join(timeout=self.timeout)
        if self.thread.is_alive():
            raise RuntimeError("Quote feed did not stop")


def stop(process, timeout):
    if process.poll() is None:
        process.send_signal(signal.SIGINT)
    try:
        process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=timeout)
        raise RuntimeError("Market maker required SIGKILL")


def run(args, directory, result):
    url = urlsplit(args.rpc_url)
    if (url.scheme not in ("http", "https") or not url.hostname or url.username or url.password
            or url.fragment or any(char.isspace() for char in args.rpc_url)):
        raise ValueError("RPC URL must be HTTP(S), without credentials or fragments")
    rpc = Rpc(args.rpc_url, args.timeout)
    if not str(rpc.call("web3_clientVersion")).lower().startswith("anvil/"):
        raise RuntimeError("This test requires an isolated Anvil node")
    contract = json.loads(args.deployment.read_text())["deployedTo"].lower()
    if not re.fullmatch(r"0x[0-9a-f]{40}", contract):
        raise RuntimeError("Invalid deployment address")
    if rpc.call("eth_getCode", [contract, "latest"]) == "0x":
        raise RuntimeError("PriceFeed is not deployed; check the deployment metadata")

    def call(selector):
        return rpc.call("eth_call", [{"to": contract, "data": selector}, "latest"])

    if call("0x8c72c54e") != "0x" + "0" * 24 + ADDRESS[2:]:
        raise RuntimeError("PriceFeed publisher must be the first Anvil account")
    if int(call("0x2e0f2625"), 16) != 8:
        raise RuntimeError("PriceFeed must use 8 decimals")
    # Base/Denim includes generated system deposits in the pending block even
    # with an empty transaction pool. Inspect the pool itself, including nonce gaps.
    pool_status = rpc.call("txpool_status")
    if (not isinstance(pool_status, dict) or
            any(not isinstance(pool_status.get(state), str) or
                not re.fullmatch(r"0x(?:0|[1-9a-fA-F][0-9a-fA-F]*)", pool_status[state])
                for state in ("pending", "queued"))):
        raise RuntimeError(f"Invalid txpool_status response: {pool_status!r}")
    pool_counts = {state: int(pool_status[state], 16) for state in ("pending", "queued")}
    result["initial_txpool"] = pool_counts
    if any(pool_counts.values()):
        raise RuntimeError("Anvil transaction pool is not empty: "
                           f"pending={pool_counts['pending']}, queued={pool_counts['queued']}; "
                           "keep it idle during the test")
    chain_id = int(rpc.call("eth_chainId"), 16)
    initial_nonce = int(rpc.call("eth_getTransactionCount", [ADDRESS, "latest"]), 16)
    initial_price = int(call("0xa035b1fe"), 16)
    initial_block = rpc.call("eth_blockNumber")
    automine = rpc.call("anvil_getAutomine")
    snapshot = rpc.call("evm_snapshot")
    process = None
    log_path = directory / "market-maker.log"
    log_path.touch()

    def logs():
        return log_path.read_text(encoding="utf-8", errors="replace")

    def wait(description, predicate):
        deadline = time.monotonic() + args.timeout
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise RuntimeError(f"Market maker exited ({process.returncode}): {description}")
            value = predicate()
            if value:
                return value
            time.sleep(0.02)
        raise RuntimeError(f"Timed out: {description}")

    def accepted(count):
        transactions = ACCEPTED.findall(logs())
        return transactions if len(transactions) >= count else None

    def check_receipt(hash_value, nonce, previous, price):
        receipt = rpc.call("eth_getTransactionReceipt", [hash_value])
        if not receipt or receipt["status"] != "0x1":
            raise RuntimeError(f"Transaction did not succeed: {hash_value}")
        transaction = rpc.call("eth_getTransactionByHash", [hash_value])
        expected_data = "0x8d6cc56d" + f"{price:064x}"
        if (transaction["from"].lower() != ADDRESS or transaction["to"].lower() != contract
                or int(transaction["nonce"], 16) != nonce or transaction["input"] != expected_data
                or transaction["type"] != "0x2" or int(transaction["chainId"], 16) != chain_id):
            raise RuntimeError(f"Unexpected signed transaction: {transaction}")
        events = [event for event in receipt["logs"] if event["address"].lower() == contract]
        if (len(events) != 1 or events[0]["topics"] != [PRICE_UPDATED]
                or events[0]["data"] != "0x" + f"{previous:064x}{price:064x}"):
            raise RuntimeError(f"Unexpected PriceUpdated event: {events}")
        if int(call("0xa035b1fe"), 16) != price:
            raise RuntimeError("Stored contract price does not match the quote")
        result.setdefault("transactions", []).append({"hash": hash_value, "nonce": nonce,
                                                      "price": price, "receipt": receipt})

    try:
        rpc.call("evm_setAutomine", [False])
        with QuoteFeed(args.timeout) as feed, log_path.open("wb") as output:
            config = json.loads(args.config.read_text())
            config["logging"].update(level="debug", console=True, file=None)
            config["base"]["account_address"] = None
            for transport in ("http", "websocket"):
                config["base"][transport].update(
                    host=url.hostname, port=url.port or (443 if url.scheme == "https" else 80),
                    target=(url.path or "/") + ("?" + url.query if url.query else ""),
                    tls=url.scheme == "https")
            config["binance"]["websocket"].update(host="127.0.0.1", port=feed.port, tls=False,
                                                 idle_timeout_ms=60000)
            config["publication"] = {"contract_address": contract, "chain_id": chain_id,
                                      "private_key_env": "MM_INTEGRATION_KEY", "symbol": "ETHUSDT",
                                      "gas_limit": 100000, "max_fee_per_gas": 100_000_000_000,
                                      "max_priority_fee_per_gas": 1_000_000,
                                      "max_quote_age_ms": 60000}
            config_path = directory / "config.json"
            config_path.write_text(json.dumps(config, indent=2) + "\n")
            environment = dict(os.environ, MM_INTEGRATION_KEY=ANVIL_KEY)
            process = subprocess.Popen([str(args.binary.resolve()), "--config", str(config_path)],
                                       cwd=ROOT, env=environment, stdout=output,
                                       stderr=subprocess.STDOUT, start_new_session=True)
            wait("Base subscription", lambda: "[base] connected" in logs())
            feed.send(100, "100", "102")
            wait("first quote", lambda: re.search(r"\[binance\].* update=100", logs()))
            rpc.call("anvil_mine", ["0x1"])
            first = wait("first submission", lambda: accepted(1))[0]
            if int(first[0]) != initial_nonce:
                raise RuntimeError("MM did not use the pending account nonce")
            if rpc.call("eth_getTransactionReceipt", [first[1]]) is not None:
                raise RuntimeError("Transaction mined before the explicit block")
            # Withhold the first transaction while producing real newHeads. Keep
            # its exact signed bytes so the later inclusion uses the original hash.
            raw_transaction = rpc.call("eth_getRawTransactionByHash", [first[1]])
            if not isinstance(raw_transaction, str) or not raw_transaction.startswith("0x02"):
                raise RuntimeError("Cannot retain the signed EIP-1559 transaction")
            if rpc.call("anvil_dropTransaction", [first[1]]) != first[1]:
                raise RuntimeError("Cannot withhold the first transaction from mining")
            result["withheld_transaction_hash"] = first[1]
            result["waiting_blocks"] = []
            previous_block = rpc.call("eth_getBlockByNumber", ["latest", False])
            for update, bid, ask in ((101, "150", "152"), (102, "175", "177"),
                                     (103, "200", "202")):
                feed.send(update, bid, ask)
                wait(f"quote {update}",
                     lambda: re.search(rf"\[binance\].* update={update}$", logs(), re.MULTILINE))
                rpc.call("anvil_mine", ["0x1"])
                block = rpc.call("eth_getBlockByNumber", ["latest", False])
                number = int(block["number"], 16)
                if (number != int(previous_block["number"], 16) + 1 or
                        block["parentHash"] != previous_block["hash"]):
                    raise RuntimeError("Anvil advanced outside the test during delayed inclusion")
                if (first[1] in block["transactions"] or
                        rpc.call("eth_getTransactionReceipt", [first[1]]) is not None):
                    raise RuntimeError("Withheld transaction was included too early")
                pending = f"Publication pending: block={number} nonce={initial_nonce} tx={first[1]}"
                # Wait after each head so coalescing cannot hide an unprocessed block.
                wait(f"pending publication at block {number}", lambda: pending in logs())
                current_logs = logs()
                if (SUBMITTED.findall(current_logs) != [first[1]] or
                        ACCEPTED.findall(current_logs) != [first] or
                        "Publication included:" in current_logs):
                    raise RuntimeError("MM advanced publication before the original receipt")
                if (rpc.call("txpool_status") != {"pending": "0x0", "queued": "0x0"} or
                        int(rpc.call("eth_getTransactionCount", [ADDRESS, "latest"]), 16)
                        != initial_nonce or int(call("0xa035b1fe"), 16) != initial_price):
                    raise RuntimeError("Unexpected transaction or state change while waiting")
                result["waiting_blocks"].append({"number": number, "hash": block["hash"],
                                                 "pending_nonce": initial_nonce,
                                                 "pending_hash": first[1], "quote_update": update})
                previous_block = block

            if rpc.call("eth_sendRawTransaction", [raw_transaction]) != first[1]:
                raise RuntimeError("Resubmitting the original bytes changed the transaction hash")
            rpc.call("anvil_mine", ["0x1"])
            second = wait("second submission after first receipt", lambda: accepted(2))[1]
            check_receipt(first[1], initial_nonce, initial_price, 10_100_000_000)
            if int(second[0]) != initial_nonce + 1:
                raise RuntimeError("MM did not advance the nonce exactly once")
            rpc.call("anvil_mine", ["0x1"])
            wait("second receipt", lambda: f"nonce={initial_nonce + 1} tx={second[1]} update=103"
                 in logs())
            check_receipt(second[1], initial_nonce + 1, 10_100_000_000, 20_100_000_000)
            wait("unchanged quote suppression", lambda: "reason=quote already published" in logs())
            if (SUBMITTED.findall(logs()) != [first[1], second[1]] or
                    len(ACCEPTED.findall(logs())) != 2 or
                    int(rpc.call("eth_getTransactionCount", [ADDRESS, "pending"]), 16)
                    != initial_nonce + 2):
                raise RuntimeError("Unexpected extra publication")
            stop(process, args.timeout)
            if process.returncode != 0 or "Application stopped" not in logs():
                raise RuntimeError("Market maker did not stop cleanly")
    finally:
        # Stop MM before restoring the shared node so it cannot act on reverted heads.
        signal.signal(signal.SIGINT, signal.SIG_IGN)
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        errors = []
        if process is not None:
            try:
                stop(process, args.timeout)
            except Exception as error:
                errors.append(str(error))
            result["market_maker_exit_code"] = process.returncode
        for hash_value in SUBMITTED.findall(logs()):
            try:
                rpc.call("anvil_dropTransaction", [hash_value])
            except Exception as error:
                errors.append(str(error))
        try:
            if not rpc.call("evm_revert", [snapshot]):
                raise RuntimeError("Anvil snapshot restoration failed")
            if (rpc.call("eth_blockNumber") != initial_block or
                    int(call("0xa035b1fe"), 16) != initial_price or
                    int(rpc.call("eth_getTransactionCount", [ADDRESS, "pending"]), 16) != initial_nonce):
                raise RuntimeError("Anvil state was not fully restored")
            result["state_restored"] = True
        except Exception as error:
            errors.append(str(error))
        finally:
            try:
                rpc.call("evm_setAutomine", [automine])
            except Exception as error:
                errors.append(str(error))
        if errors:
            result["cleanup_errors"] = errors
            raise RuntimeError("Cleanup failed: " + "; ".join(errors))


def interrupted(signum, _frame):
    raise KeyboardInterrupt(f"Interrupted by {signal.Signals(signum).name}")


def main():
    args = arguments()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="run-", dir=args.output_dir.resolve()))
    result = {"status": "failed", "state_restored": False}
    signal.signal(signal.SIGINT, interrupted)
    signal.signal(signal.SIGTERM, interrupted)
    try:
        run(args, directory, result)
        result["status"] = "passed"
        print("PASS: MM kept the same publication pending across 3 blocks, then confirmed two "
              "ordered price updates with the latest quote and stopped cleanly")
    except (Exception, KeyboardInterrupt) as error:
        result["error"] = str(error)
        print(f"FAIL: {error}", file=sys.stderr)
    (directory / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"Artifacts: {directory}")
    print(f"Log: {directory / 'market-maker.log'}")
    return 0 if result["status"] == "passed" else 1


if __name__ == "__main__":
    sys.exit(main())
