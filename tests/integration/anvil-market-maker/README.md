# Anvil + market maker

Run inside `dev`, from the repository root, with the Compose `anvil` service
running and idle:

```sh
./tests/integration/anvil-market-maker/run.sh
```

The test starts its own market maker, waits for the `newHeads` subscription,
and mines two blocks one at a time. Each block's number, hash, and parent hash
must appear in the application log in order. Shutdown on SIGINT must succeed.
The generated config enables `debug` console logs and isolates Binance through
a local endpoint; the original config is unchanged.

The test adds blocks to the existing chain. Keep other miners and transaction
senders idle during the run. Exchange data and transaction publishing are not tested.

```sh
./tests/integration/anvil-market-maker/run.sh --skip-build --blocks 3 --timeout 20
./tests/integration/anvil-market-maker/run.sh --help
```

The launcher builds MM unless `--skip-build` is the first argument, then runs
[`test.py`](test.py). Python 3.9+ is sufficient; no pip packages are needed.
The RPC URL defaults to `ANVIL_RPC_URL`, or `http://anvil:8545` when unset.
Pass `--rpc-url`, `--binary`, or `--config` to override the endpoint, executable,
or configuration template. The timeout applies to each RPC, log wait, and shutdown.

For a host build and a published Anvil port:

```sh
python3 tests/integration/anvil-market-maker/test.py \
  --rpc-url http://127.0.0.1:8545 --binary /path/to/market-maker
```

Each run keeps its generated config, process log, and `result.json` under
`build/test-results/anvil-market-maker/`; early failures may omit the config.
Use `--output-dir` to choose another parent directory. Success prints `PASS`
and exits with `0`; failures keep diagnostics and exit nonzero.
