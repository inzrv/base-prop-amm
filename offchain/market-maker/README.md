# Market maker

C++20 service for the full off-chain quoting cycle: market data, pool state,
pricing, publication decisions, and on-chain updates.

Status: buildable scaffold. The executable prints its status and exits;
trading logic and network connections are not implemented.

Internal module boundaries are undecided.

## Build and run

Inside `dev`, from the repository root:

```sh
./scripts/dev/build-market-maker.sh
./build/market-maker/market-maker
```

The build uses CMake, Ninja, and the C++ compiler installed in the `dev` image.
Rebuild the dev container after Dockerfile changes. Build output and
`compile_commands.json` are written to `build/market-maker/`.
