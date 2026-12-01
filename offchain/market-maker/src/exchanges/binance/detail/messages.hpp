#pragma once

#include "market_data/events.hpp"

#include <string_view>
#include <variant>

namespace market_maker::exchanges::binance::detail {

struct ServerShutdown {};

using ParsedMessage = std::variant<market_data::QuoteUpdate, ServerShutdown>;

// Parse a raw Spot bookTicker message or a serverShutdown notification.
// Malformed data, exchange errors, and other message types throw std::runtime_error.
ParsedMessage parse_message(std::string_view payload);

} // namespace market_maker::exchanges::binance::detail
