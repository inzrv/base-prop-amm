#pragma once

#include "evm/types.hpp"

#include <boost/system/error_code.hpp>

#include <string>
#include <variant>

namespace market_maker::chains::base {

enum class GatewayState { connecting, connected, disconnected, stopped };

struct ConnectionEvent {
    // Connected means that the newHeads subscription was acknowledged.
    GatewayState state = GatewayState::disconnected;
    boost::system::error_code error;
    std::string message;
};

using BaseEvent = std::variant<evm::BlockHeader, ConnectionEvent>;

} // namespace market_maker::chains::base
