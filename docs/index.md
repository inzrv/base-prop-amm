---
slug: /
sidebar_label: Overview
hide_table_of_contents: true
description: Follow a Binance Spot quote through the C++ market maker to a Solidity price feed on a local Base network.
---

# Base Prop AMM

An experimental proprietary automated market maker for Base. The C++20 engine
tracks ETH/USDT on Binance Spot and publishes a reference price to a Solidity
contract on a local Base network.

- [Run the prototype](getting-started/quick-start.md) Follow a price update on Anvil with simulated quotes.
- [Explore the architecture](architecture.md) Trace the connections between Binance, the engine and Base.
- [Follow a transaction](engine/publication.md) See how signing, fee increases and confirmations work.
- [Review the experiments](research/experiments.md) Inspect what happens when two updates compete for one nonce.
- [Project status](research/roadmap.md) See what works today, what's planned and which limitations remain.
