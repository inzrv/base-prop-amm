#pragma once

#include "evm/types.hpp"
#include "market_data/events.hpp"

#include <string>

namespace market_maker::publication {

struct PriceUpdate {
    std::string scaled_price;
    evm::HexData calldata;
};

// floor((bid + ask) / 2 * 10^8), using exact decimal arithmetic.
// Reject nonpositive/crossed prices and values outside the contract's uint256.
PriceUpdate prepare_price_update(const market_data::QuoteUpdate& quote);

} // namespace market_maker::publication
