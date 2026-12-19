"""Common CLI, build inputs, and a fresh environment for each scenario."""

import argparse
from dataclasses import dataclass
import fcntl
import json
import math
from pathlib import Path
import shutil
import signal
import sys
import tempfile
import time
from urllib.parse import urlsplit

from . import anvil, contracts, market_maker
from .process import run_command


ROOT = Path(__file__).resolve().parents[3]


def positive_seconds(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise argparse.ArgumentTypeError("must be finite and positive")
    return number


def arguments(description, *, configure=None):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--skip-build", action="store_true",
                        help="reuse MM and existing contract builds")
    parser.add_argument("--binary", type=Path, default=ROOT / "build/market-maker/market-maker")
    parser.add_argument("--config", type=Path, default=ROOT / "offchain/market-maker/config.json",
                        help="configuration template, never modified")
    parser.add_argument("--timeout", type=positive_seconds, default=15.0,
                        help="seconds per RPC, startup, wait or shutdown (default: 15)")
    parser.add_argument("--output-dir", type=Path, help="parent directory for run artifacts")
    parser.add_argument("--fork-url", help="upstream RPC for a private fork, requires --fork-block")
    parser.add_argument("--fork-block", type=int, help="pinned upstream block number")
    if configure:
        configure(parser)
    args = parser.parse_args()
    if (args.fork_url is None) != (args.fork_block is None):
        parser.error("provide both --fork-url and --fork-block or neither")
    if args.fork_url is not None:
        url = urlsplit(args.fork_url)
        if url.scheme not in ("http", "https") or not url.hostname or args.fork_block < 0:
            parser.error("expected an HTTP(S) fork URL and a nonnegative block number")
    return args


def prepare(args, *, with_contracts):
    if not shutil.which("anvil"):
        raise RuntimeError("Missing anvil. Rebuild the dev container.")
    # Concurrent launches may share compilers and artifacts, never a running node.
    build = ROOT / "build/integration"
    build.mkdir(parents=True, exist_ok=True)
    with (build / "build.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if not args.skip_build:
            run_command([ROOT / "scripts/dev/build-market-maker.sh"])
        if with_contracts and (not args.skip_build or not contracts.built()):
            contracts.build()
    if not args.binary.is_file():
        raise RuntimeError(f"Missing market-maker executable: {args.binary}")


@dataclass
class Environment:
    args: argparse.Namespace
    rpc: anvil.Rpc
    workdir: Path
    artifacts: Path
    result: dict

    def market_maker(self, binance_port, *, address=None, publication=None):
        return market_maker.start(self, binance_port, address=address, publication=publication)


def interrupted(signum, _frame):
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    raise KeyboardInterrupt(f"Interrupted by {signal.Signals(signum).name}")


def run(name, args, scenario, *, with_contracts=False):
    signal.signal(signal.SIGINT, interrupted)
    signal.signal(signal.SIGTERM, interrupted)
    started = time.monotonic()
    result = {"test": name, "status": "failed", "fork_block": args.fork_block, "anvil": {}}
    parent = args.output_dir or ROOT / "build/test-results" / name
    artifacts = None
    status = 1
    try:
        parent.mkdir(parents=True, exist_ok=True)
        artifacts = Path(tempfile.mkdtemp(prefix="run-", dir=parent.resolve()))
        prepare(args, with_contracts=with_contracts)
        with tempfile.TemporaryDirectory(prefix=f"{name}-") as tmp:
            with anvil.start(args, Path(tmp), result["anvil"]) as rpc:
                summary = scenario(Environment(args, rpc, Path(tmp), artifacts, result))
        result["status"] = "passed"
        status = 0
        print(f"PASS: {summary}")
    except (Exception, KeyboardInterrupt) as error:
        message = str(error) or "Interrupted"
        if args.fork_url:
            message = message.replace(args.fork_url, "<upstream>")
        result["error"] = message
        print(f"FAIL: {message}", file=sys.stderr)
        if isinstance(error, KeyboardInterrupt):
            status = 130
    finally:
        signal.signal(signal.SIGINT, signal.SIG_IGN)
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        result["duration_seconds"] = round(time.monotonic() - started, 3)
        if artifacts:
            (artifacts / "result.json").write_text(json.dumps(result, indent=2) + "\n")
            print(f"Artifacts: {artifacts}")
            for launch in result.get("market_makers", []):
                print(f"Log: {artifacts / launch['log']}")
    return status
