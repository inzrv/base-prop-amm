#pragma once

#include "application.hpp"

namespace market_maker::config {

inline network::WsEndpoint binance_websocket_endpoint()
{
    // The raw stream URL subscribes to this symbol's best bid/ask updates.
    return {
        .host = "stream.binance.com",
        .port = "9443",
        .target = "/ws/ethusdt@bookTicker",
        .tls = true,
    };
}

inline ApplicationOptions application_options()
{
    return {
        .binance_endpoint = binance_websocket_endpoint(),
        .binance_options = {},
    };
}

} // namespace market_maker::config
