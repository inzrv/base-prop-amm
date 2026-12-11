#!/usr/bin/env python3
"""Check Application block delivery, HTTP nonce queries, and graceful shutdown."""

import argparse
from collections import deque
from http.client import HTTPException
import json
import math
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit
from urllib.request import ProxyHandler, Request, build_opener


ROOT = Path(__file__).resolve().parents[3]
HASH = r"0x[0-9a-fA-F]{64}"
READY = re.compile(r"\[base\] connected(?::.*)?$")
BLOCK = re.compile(rf"\[base\] Block number=(\d+) hash=({HASH}) parent=({HASH})$")
NONCE = re.compile(rf"\[application\] Account nonce: block=(\d+) hash=({HASH}) "
                   r"address=(0x[0-9a-fA-F]{40}) nonce=(\d+)$")
STOPPED = re.compile(r"\[application\] Application stopped$")
MAX_CHUNK = 64 * 1024


def positive_seconds(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise argparse.ArgumentTypeError("must be a finite positive number")
    return number


def positive_integer(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return number


def account_address(value):
    if not re.fullmatch(r"0x[0-9a-fA-F]{40}", value):
        raise argparse.ArgumentTypeError("must be a 20-byte hexadecimal address")
    return value.lower()


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rpc-url", default=os.environ.get("ANVIL_RPC_URL", "http://anvil:8545"))
    parser.add_argument("--binary", type=Path, default=ROOT / "build/market-maker/market-maker")
    parser.add_argument("--config", type=Path, default=ROOT / "offchain/market-maker/config.json",
                        help="configuration template; the original is never modified")
    parser.add_argument("--timeout", type=positive_seconds, default=15.0,
                        help="seconds allowed for each RPC, log wait, or shutdown (default: 15)")
    parser.add_argument("--address", type=account_address,
                        default="0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266",
                        help="account whose nonce Application reads; no transactions are sent")
    parser.add_argument("--blocks", type=positive_integer, default=2)
    parser.add_argument("--output-dir", type=Path,
                        default=ROOT / "build/test-results/anvil-market-maker",
                        help="parent directory for persistent, separate test runs")
    return parser.parse_args()


def endpoint(url):
    parsed = urlsplit(url)
    if (parsed.scheme not in ("http", "https") or not parsed.hostname
            or parsed.username is not None or parsed.password is not None
            or "#" in url or any(character.isspace() for character in url)):
        raise ValueError("RPC URL must be HTTP(S), without credentials, fragments, or whitespace")
    port = parsed.port if parsed.port is not None else (443 if parsed.scheme == "https" else 80)
    if not 1 <= port <= 65535:
        raise ValueError("RPC URL port must be between 1 and 65535")
    target = parsed.path or "/"
    if parsed.query:
        target += "?" + parsed.query
    return {"host": parsed.hostname, "port": port, "target": target,
            "tls": parsed.scheme == "https"}


class Rpc:
    def __init__(self, url, timeout):
        self.url = url
        self.timeout = timeout
        self.request_id = 0
        self.opener = build_opener(ProxyHandler({}))

    def call(self, method, params=None):
        self.request_id += 1
        payload = {"jsonrpc": "2.0", "id": self.request_id, "method": method,
                   "params": [] if params is None else params}
        request = Request(self.url, data=json.dumps(payload).encode("utf-8"),
                          headers={"Content-Type": "application/json"})
        try:
            with self.opener.open(request, timeout=self.timeout) as response:
                raw = response.read(1024 * 1024 + 1)
            if len(raw) > 1024 * 1024:
                raise ValueError("response exceeds 1 MiB")
            body = json.loads(raw)
            if (not isinstance(body, dict) or body.get("jsonrpc") != "2.0"
                    or type(body.get("id")) is not int or body["id"] != self.request_id
                    or "error" in body or "result" not in body):
                raise ValueError(f"invalid JSON-RPC response: {str(body)[:500]}")
            return body["result"]
        except (OSError, ValueError, HTTPException) as error:
            raise RuntimeError(f"{method}: {error}") from error

    def latest(self):
        block = self.call("eth_getBlockByNumber", ["latest", False])
        if (not isinstance(block, dict) or not isinstance(block.get("number"), str)
                or not re.fullmatch(r"0x[0-9a-fA-F]+", block["number"])
                or not isinstance(block.get("hash"), str)
                or not re.fullmatch(HASH, block["hash"])
                or not isinstance(block.get("parentHash"), str)
                or not re.fullmatch(HASH, block["parentHash"])):
            raise RuntimeError(f"Anvil returned an invalid block header: {str(block)[:500]}")
        return {"number": int(block["number"], 16), "hash": block["hash"].lower(),
                "parent_hash": block["parentHash"].lower()}


class LogReader:
    """Consume complete log lines once, reading at most one bounded chunk at a time."""

    def __init__(self, stream):
        self.stream = stream
        self.pending = b""
        self.lines = deque()

    def next_line(self):
        if not self.lines:
            chunk = self.stream.read(MAX_CHUNK)
            if not chunk:
                return None
            parts = (self.pending + chunk).split(b"\n")
            self.pending = parts.pop()
            if len(self.pending) > MAX_CHUNK:
                raise RuntimeError("market-maker log contains an excessively long line")
            self.lines.extend(part.decode("utf-8", errors="replace").rstrip("\r") for part in parts)
        if not self.lines:
            return None
        return self.lines.popleft()

    def wait(self, process, timeout, description, matches, allow_exit=False):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if not allow_exit and process.poll() is not None:
                raise RuntimeError(f"market maker exited with status {process.returncode} "
                                   f"while waiting for {description}")
            line = self.next_line()
            if line is not None:
                if matches(line):
                    return
                continue
            if process.poll() is not None:
                raise RuntimeError(f"market maker exited without {description} "
                                   f"(status {process.returncode})")
            time.sleep(min(0.05, max(0, deadline - time.monotonic())))
        raise RuntimeError(f"timed out waiting for {description}")

    def expect_block(self, process, timeout, expected):
        def matches(line):
            if "[base] Block " not in line:
                return False
            match = BLOCK.search(line)
            actual = None if match is None else {
                "number": int(match[1]), "hash": match[2].lower(), "parent_hash": match[3].lower()}
            if actual != expected:
                raise RuntimeError(f"unexpected Base header: {line[-500:]}; expected {expected}")
            return True
        self.wait(process, timeout, f"block {expected['number']} ({expected['hash']})", matches)


def stop(process, timeout):
    """Reap the owned process; report whether graceful shutdown timed out."""
    if process.poll() is None:
        process.send_signal(signal.SIGINT)
    try:
        process.wait(timeout=timeout)
        return False
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=timeout)
        return True


def run(args, directory, result):
    connection = endpoint(args.rpc_url)
    binary = args.binary.resolve()
    if not binary.is_file() or not os.access(binary, os.X_OK):
        raise RuntimeError(f"market-maker executable not found: {binary}; build it first")
    config = json.loads(args.config.read_text(encoding="utf-8"))
    config["publication"] = None
    config["base"]["account_address"] = args.address
    config["logging"].update(level="debug", console=True, file=None)
    for transport in ("http", "websocket"):
        config["base"][transport].update(connection)
    rpc = Rpc(args.rpc_url, args.timeout)
    version = rpc.call("web3_clientVersion")
    if not isinstance(version, str) or not version.lower().startswith("anvil/"):
        raise RuntimeError(f"RPC endpoint is not Anvil: {str(version)[:200]}")

    with socket.socket() as offline_binance, (directory / "market-maker.log").open("wb") as output:
        # A reserved, non-listening loopback port isolates Binance without a live exchange.
        offline_binance.bind(("127.0.0.1", 0))
        config["binance"]["websocket"].update(
            host="127.0.0.1", port=offline_binance.getsockname()[1], tls=False)
        config_path = directory / "config.json"
        config_path.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
        process = None
        with (directory / "market-maker.log").open("rb") as stream:
            log = LogReader(stream)
            try:
                process = subprocess.Popen([str(binary), "--config", str(config_path)], cwd=ROOT,
                                           stdout=output, stderr=subprocess.STDOUT,
                                           start_new_session=True)
                log.wait(process, args.timeout, "the newHeads subscription", READY.search)
                previous = rpc.latest()
                for index in range(args.blocks):
                    if index and rpc.latest() != previous:
                        raise RuntimeError("Anvil advanced outside the test; keep it idle during the run")
                    rpc.call("anvil_mine", ["0x1"])
                    block = rpc.latest()
                    if (block["number"] != previous["number"] + 1
                            or block["parent_hash"] != previous["hash"]):
                        raise RuntimeError("Anvil did not advance by exactly one linked block; "
                                           "keep it idle during the run")
                    result["expected_blocks"].append(block)
                    log.expect_block(process, args.timeout, block)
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

                    log.wait(process, args.timeout, f"nonce for block {block_tag}", matches_nonce)
                    result.setdefault("nonce_checks", []).append({
                        "block": block["number"], "block_hash": block["hash"],
                        "address": args.address, "nonce": expected_nonce})
                    previous = block
                if process.poll() is not None:
                    raise RuntimeError(f"market maker exited before SIGINT with status {process.returncode}")
                if stop(process, args.timeout):
                    raise RuntimeError("market maker did not stop after SIGINT; it was killed")
                if process.returncode != 0:
                    raise RuntimeError(f"market maker stopped with status {process.returncode}")
                log.wait(process, args.timeout, "the Application stopped log", STOPPED.search,
                         allow_exit=True)
            finally:
                # Repeated terminal signals must not interrupt cleanup and leave a child behind.
                handlers = {sig: signal.signal(sig, signal.SIG_IGN)
                            for sig in (signal.SIGINT, signal.SIGTERM)}
                try:
                    if process is not None:
                        try:
                            if stop(process, args.timeout):
                                print("Cleanup: market maker required SIGKILL", file=sys.stderr)
                        except (OSError, subprocess.TimeoutExpired) as error:
                            print(f"Cleanup failed: {error}", file=sys.stderr)
                        result["market_maker_exit_code"] = process.returncode
                    if sys.exc_info()[0] is not None:
                        stream.seek(0, os.SEEK_END)
                        stream.seek(max(0, stream.tell() - 8000))
                        tail = stream.read(8000).decode("utf-8", errors="replace")
                        if tail:
                            print("Recent market-maker output:\n" + tail, file=sys.stderr)
                finally:
                    for sig, handler in handlers.items():
                        signal.signal(sig, handler)


def interrupted(signum, _frame):
    raise KeyboardInterrupt(f"interrupted by {signal.Signals(signum).name}")


def main():
    args = arguments()
    started = time.monotonic()
    result = {"status": "failed", "expected_blocks": [], "error": None,
              "duration_seconds": 0, "market_maker_exit_code": None}
    directory = None
    exit_code = 1
    signal.signal(signal.SIGINT, interrupted)
    signal.signal(signal.SIGTERM, interrupted)
    try:
        args.output_dir.mkdir(parents=True, exist_ok=True)
        directory = Path(tempfile.mkdtemp(prefix="run-", dir=args.output_dir.resolve()))
        (directory / "market-maker.log").touch()
        run(args, directory, result)
        result["status"] = "passed"
        exit_code = 0
        print(f"PASS: market maker received {args.blocks} linked Anvil blocks, queried each nonce, and stopped cleanly")
    except KeyboardInterrupt as error:
        result["error"] = str(error) or "interrupted"
        exit_code = 130
    except (OSError, RuntimeError, ValueError, KeyError, TypeError, AttributeError,
            subprocess.SubprocessError) as error:
        result["error"] = str(error)
    finally:
        signal.signal(signal.SIGINT, signal.SIG_IGN)
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        result["duration_seconds"] = round(time.monotonic() - started, 3)
        if result["error"] is not None:
            print(f"FAIL: {result['error']}", file=sys.stderr)
        if directory is not None:
            try:
                (directory / "result.json").write_text(json.dumps(result, indent=2) + "\n",
                                                       encoding="utf-8")
            except OSError as error:
                print(f"FAIL: cannot save result.json: {error}", file=sys.stderr)
                exit_code = 1
            print(f"Artifacts: {directory}")
            print(f"Log: {directory / 'market-maker.log'}")
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
