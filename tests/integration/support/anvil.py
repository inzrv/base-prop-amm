"""Start an isolated Base node and expose only its loopback RPC endpoint."""

from contextlib import contextmanager
from http.client import HTTPException
import json
import os
import re
from urllib.request import ProxyHandler, Request, build_opener

from .process import child, wait_until


HASH = r"0x[0-9a-fA-F]{64}"
ADDRESS = "0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266"
# Public default Anvil key; used only by the local test signer.
ANVIL_KEY = "0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80"


class Rpc:
    def __init__(self, port, timeout):
        self.port = port
        self.url = f"http://127.0.0.1:{port}"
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

    def mine(self):
        self.call("anvil_mine", ["0x1"])

    def nonce(self, address=ADDRESS, block="latest"):
        raw = self.call("eth_getTransactionCount", [address, block])
        if not isinstance(raw, str) or not re.fullmatch(r"0x(?:0|[1-9a-fA-F][0-9a-fA-F]*)", raw):
            raise RuntimeError(f"Invalid nonce quantity: {raw!r}")
        return int(raw, 16)

    def latest(self, previous=None):
        block = self.call("eth_getBlockByNumber", ["latest", False])
        if (not isinstance(block, dict) or not isinstance(block.get("number"), str)
                or not re.fullmatch(r"0x[0-9a-fA-F]+", block["number"])
                or not isinstance(block.get("hash"), str)
                or not re.fullmatch(HASH, block["hash"])
                or not isinstance(block.get("parentHash"), str)
                or not re.fullmatch(HASH, block["parentHash"])):
            raise RuntimeError(f"Anvil returned an invalid block header: {str(block)[:500]}")
        header = {
            "number": int(block["number"], 16), "hash": block["hash"].lower(),
            "parent_hash": block["parentHash"].lower(), "timestamp": int(block["timestamp"], 16),
        }
        if previous and (header["number"] != previous["number"] + 1
                         or header["parent_hash"] != previous["hash"]):
            raise RuntimeError("Anvil did not advance by exactly one linked block")
        return header


@contextmanager
def start(args, workdir, record):
    command = ["anvil", "--network", "base", "--hardfork", "base:Denim", "--chain-id", "31337",
               "--host", "127.0.0.1", "--port", "0", "--no-mining", "--color", "never"]
    if args.fork_url:
        command.extend(["--fork-url", args.fork_url, "--fork-block-number", str(args.fork_block),
                        "--no-storage-caching"])

    # Anvil prints test keys and potentially the upstream URL. Keep its output temporary.
    log = workdir / "anvil.log"
    env = dict(os.environ, HOME=str(workdir), XDG_CACHE_HOME=str(workdir), TMPDIR=str(workdir))
    with child(command, cwd=workdir, env=env, log=log, timeout=args.timeout, record=record) as node:
        # Let the OS assign the port atomically, including for concurrent runs.
        def listening():
            return re.search(r"^Listening on 127\.0\.0\.1:(\d+)$", log.read_text(errors="replace"),
                             re.MULTILINE)

        try:
            match = wait_until(node, args.timeout, "Anvil to listen", listening)
        except RuntimeError as error:
            hint = (f"Check upstream access to block {args.fork_block}" if args.fork_url else
                    "Check that Foundry v1.10.0 is installed")
            raise RuntimeError(f"{error}. {hint}.") from error
        rpc = Rpc(int(match[1]), args.timeout)
        record["port"] = rpc.port
        record["client_version"] = rpc.call("web3_clientVersion")
        if not str(record["client_version"]).lower().startswith("anvil/"):
            raise RuntimeError("Unexpected RPC server")
        rpc.chain_id = int(rpc.call("eth_chainId"), 16)
        record["chain_id"] = rpc.chain_id
        record["initial_block"] = int(rpc.call("eth_blockNumber"), 16)
        if rpc.chain_id != 31337 or record["initial_block"] != (args.fork_block or 0):
            raise RuntimeError("Unexpected initial Anvil chain or block")
        if rpc.call("anvil_getAutomine") is not False:
            raise RuntimeError("Anvil must start with automining disabled")
        # A Base pending block may contain system deposits even with an empty pool.
        if rpc.call("txpool_status") != {"pending": "0x0", "queued": "0x0"}:
            raise RuntimeError("New Anvil instance started with a nonempty pool")
        yield rpc
