#pragma once

#include "gateways/reconnect.hpp"
#include "network/options.hpp"

#include <chrono>

namespace market_maker::chains::base {

struct BaseGatewayOptions {
    network::HttpClientOptions http_options;
    network::WsClientOptions ws_options;
    gateways::ReconnectOptions reconnect;
    std::chrono::milliseconds subscribe_timeout{30000};
};

} // namespace market_maker::chains::base
