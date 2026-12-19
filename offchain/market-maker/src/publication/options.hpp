#pragma once

#include "evm/types.hpp"
#include "evm/uint256.hpp"

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace market_maker::publication {

struct PoolOptions {
    // Full bid/ask spread in basis points, split equally around the midpoint.
    std::uint64_t spread_bps = 0;
    evm::Uint256 max_volume_wei = 0;
    std::chrono::seconds ttl{0};
};

struct Options {
    evm::Address contract_address;
    evm::ChainId chain_id = 0;
    std::string private_key_env = "MM_PRIVATE_KEY";
    std::string symbol = "ETHUSDT";
    std::uint64_t gas_limit = 100'000;
    std::uint64_t max_fee_per_gas = 2'000'000'000;
    std::uint64_t max_priority_fee_per_gas = 1'000'000;
    std::chrono::milliseconds max_quote_age{5000};
    std::uint64_t max_replacements = 3;
    std::uint64_t replacement_fee_cap_per_gas = std::numeric_limits<std::uint64_t>::max();
    // Without pool settings the publisher targets the original midpoint feed.
    std::optional<PoolOptions> pool = std::nullopt;
};

void validate_options(const Options& options);

} // namespace market_maker::publication
