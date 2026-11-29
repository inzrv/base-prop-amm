#pragma once

#include "network/ws_client.hpp"

namespace market_maker::config {

inline network::WsEndpoint websocket_endpoint()
{
    // Example public feed: no separate subscription message is required.
    return {
        .host = "stream.binance.com",
        .port = "9443",
        .target = "/ws/ethusdt@bookTicker",
        .tls = true,
    };
}

} // namespace market_maker::config
