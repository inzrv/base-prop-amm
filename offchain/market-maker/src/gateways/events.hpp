#pragma once

#include <boost/system/error_code.hpp>

#include <string>

namespace market_maker::gateways {

enum class GatewayState { connecting, connected, disconnected, stopped };

struct ConnectionEvent {
    // Each gateway defines when its connection is ready for domain events.
    GatewayState state = GatewayState::disconnected;
    boost::system::error_code error;
    std::string message;
};

inline const char* state_name(GatewayState state) noexcept
{
    switch (state) {
    case GatewayState::connecting:
        return "connecting";
    case GatewayState::connected:
        return "connected";
    case GatewayState::disconnected:
        return "disconnected";
    case GatewayState::stopped:
        return "stopped";
    }
    return "unknown";
}

} // namespace market_maker::gateways
