#pragma once

#include "options.hpp"
#include "evm/types.hpp"
#include "market_data/events.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace market_maker::publication {

struct PriceUpdate {
    std::string scaled_price;
    evm::HexData calldata;
};

// floor((bid + ask) / 2 * 10^8), using exact decimal arithmetic.
// Reject nonpositive/crossed prices and values outside the contract's uint256.
PriceUpdate prepare_price_update(const market_data::QuoteUpdate& quote);

struct PoolUpdate {
    std::string scaled_bid;
    std::string scaled_ask;
    evm::HexData calldata;
};

// Read the first word of the pool's quote() result when starting the publisher.
std::uint64_t pool_quote_id(const evm::HexData& response);

// Express the remaining lifetime in chain time, including on historical forks.
std::optional<std::uint64_t> pool_deadline(std::uint64_t block_timestamp, std::chrono::seconds ttl,
                                           std::chrono::steady_clock::duration age);

// Apply the spread to the exact midpoint, then round bid down and ask up to eight
// decimals. The contract receives an absolute expiry in Unix seconds.
PoolUpdate prepare_pool_update(const market_data::QuoteUpdate& quote, const PoolOptions& options,
                               std::uint64_t valid_until);

} // namespace market_maker::publication
