#pragma once

#include "network/ws_client.hpp"
#include "network/http_client.hpp"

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

inline network::HttpEndpoint http_endpoint()
{
    return {
        .host = "anvil",
        .port = "8545",
        .target = "/",
        .tls = false,
    };
}

} // namespace market_maker::config
