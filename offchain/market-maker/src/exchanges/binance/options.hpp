#pragma once

#include "gateways/reconnect.hpp"
#include "network/options.hpp"

namespace market_maker::exchanges::binance {

struct BinanceGatewayOptions {
    network::WsClientOptions ws_options;
    gateways::ReconnectOptions reconnect;
};

} // namespace market_maker::exchanges::binance
