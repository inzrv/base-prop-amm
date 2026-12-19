"""Run an MM process with a private configuration and verify its lifecycle."""

from contextlib import contextmanager
from dataclasses import dataclass
import json
import os
from pathlib import Path
import subprocess

from .anvil import ANVIL_KEY
from .process import child, wait_until


@dataclass
class MarketMaker:
    process: subprocess.Popen
    log_path: Path
    timeout: float

    def logs(self):
        return self.log_path.read_text(encoding="utf-8", errors="replace")

    def wait(self, description, predicate):
        return wait_until(self.process, self.timeout, description, predicate)

    def wait_for_log(self, message):
        self.wait(message, lambda: message in self.logs())


@contextmanager
def start(env, binance_port, *, address=None, publication=None):
    launches = env.result.setdefault("market_makers", [])
    suffix = f"-{len(launches) + 1}" if launches else ""
    config_path = env.artifacts / f"config{suffix}.json"
    log_path = env.artifacts / f"market-maker{suffix}.log"
    record = {"log": log_path.name, "config": config_path.name, "binance_port": binance_port}
    launches.append(record)

    config = json.loads(env.args.config.read_text())
    config["logging"].update(level="debug", console=True, file=None)
    config["base"]["account_address"] = address
    for transport in ("http", "websocket"):
        config["base"][transport].update(host="127.0.0.1", port=env.rpc.port, target="/", tls=False)
    config["binance"]["websocket"].update(host="127.0.0.1", port=binance_port, tls=False,
                                          idle_timeout_ms=60000)
    if publication:
        config["binance"]["websocket"]["target"] = f"/ws/{publication['symbol'].lower()}@bookTicker"
    config["publication"] = publication
    config_path.write_text(json.dumps(config, indent=2) + "\n")
    environment = os.environ.copy()
    if publication:
        environment["MM_INTEGRATION_KEY"] = ANVIL_KEY
    command = [str(env.args.binary.resolve()), "--config", str(config_path)]
    with child(command, cwd=env.workdir, env=environment, log=log_path, timeout=env.args.timeout,
               record=record) as process:
        mm = MarketMaker(process, log_path, env.args.timeout)
        mm.wait_for_log("[base] connected")
        yield mm

    with log_path.open("rb") as stream:
        stream.seek(max(0, log_path.stat().st_size - 8192))
        if b"[application] Application stopped" not in stream.read():
            raise RuntimeError("Missing the Application stopped log after SIGINT")
