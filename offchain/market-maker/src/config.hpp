#pragma once

#include "network/ws_client.hpp"
#include "network/http_rpc_client.hpp"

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

inline network::HttpRpcEndpoint http_rpc_endpoint()
{
    return {
        .host = "anvil",
        .port = "8545",
        .target = "/",
        .tls = false,
    };
}

} // namespace market_maker::config
