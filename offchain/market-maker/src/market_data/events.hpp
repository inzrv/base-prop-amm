#pragma once

#include <boost/system/error_code.hpp>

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

enum class GatewayState { connecting, connected, disconnected, stopped };

struct ConnectionEvent {
    // Connected describes the transport; a QuoteUpdate supplies current prices.
    // Disconnected and stopped invalidate previously received quotes.
    GatewayState state = GatewayState::disconnected;
    boost::system::error_code error;
    std::string message;
};

using MarketDataEvent = std::variant<QuoteUpdate, ConnectionEvent>;

} // namespace market_maker::market_data
