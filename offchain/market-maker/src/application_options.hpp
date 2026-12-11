#pragma once

#include "chains/base/options.hpp"
#include "evm/types.hpp"
#include "exchanges/binance/options.hpp"
#include "logging/options.hpp"
#include "network/endpoint.hpp"
#include "publication/options.hpp"

#include <optional>

namespace market_maker {

struct ApplicationOptions {
    network::Endpoint binance_endpoint;
    exchanges::binance::BinanceGatewayOptions binance_options;
    network::Endpoint base_endpoint;
    network::Endpoint base_ws_endpoint;
    chains::base::BaseGatewayOptions base_options;
    logging::Options logging;
    std::optional<evm::Address> base_account_address = std::nullopt;
    std::optional<publication::Options> publication = std::nullopt;
};

} // namespace market_maker
