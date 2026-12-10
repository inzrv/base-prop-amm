#pragma once

#include "gateways/events.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <variant>

namespace market_maker::market_data {

struct QuoteUpdate {
    std::string symbol;
    std::uint64_t update_id = 0;
    // Keep exchange decimals exact until the pricing layer chooses a numeric representation.
    std::string bid_price;
    std::string bid_quantity;
    std::string ask_price;
    std::string ask_quantity;
    // Local receipt time; the Spot bookTicker payload has no exchange timestamp.
    std::chrono::steady_clock::time_point received_at;
};

// Connected describes the WebSocket transport; a QuoteUpdate supplies current prices.
// Disconnected and stopped invalidate previously received quotes.
using MarketDataEvent = std::variant<QuoteUpdate, gateways::ConnectionEvent>;

} // namespace market_maker::market_data
