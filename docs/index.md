---
slug: /
sidebar_label: Overview
hide_table_of_contents: true
description: Follow a Binance Spot quote through the C++ market maker to a WETH/USDC swap on Anvil.
---

# Base Prop AMM

An experimental proprietary automated market maker for Base. The C++20 engine
turns Binance Spot quotes into bids and asks. A Solidity pool on Anvil
executes WETH/USDC swaps at those prices until the quote expires or its
volume runs out.

- [Run the prototype](getting-started/quick-start.md) Follow a price update on Anvil with simulated quotes.
- [Explore the architecture](architecture.md) Trace the connections between Binance, the engine and Base.
- [Trace a swap](contracts/fixed-price-pool.md) See how prices, volume and expiry work together.
- [Follow a transaction](engine/publication.md) See how signing, fee increases and confirmations work.
- [Review the experiments](research/experiments.md) Inspect what happens when two updates compete for one nonce.
- [Project status](research/roadmap.md) See what works today, what's planned and which limitations remain.
