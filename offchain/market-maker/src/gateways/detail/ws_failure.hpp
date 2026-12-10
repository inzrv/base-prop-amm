#pragma once

#include "gateways/events.hpp"

#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/system/system_error.hpp>

#include <exception>
#include <stdexcept>

namespace market_maker::gateways::detail {

struct Disconnection {
    ConnectionEvent event{GatewayState::disconnected, {}, {}};
    std::exception_ptr fatal_error;
};

// Cancellation is fatal unless the owning gateway is already stopping.
// TLS truncation is retryable; SSL handshake failures are fatal.
bool is_fatal_ws_error(const boost::system::error_code& error) noexcept;

// Capture the original exception in the gateway's catch block and pass it here.
Disconnection transport_failure(const boost::system::system_error& error, std::exception_ptr cause);
Disconnection protocol_failure(const std::runtime_error& error, std::exception_ptr cause);
Disconnection peer_closed(const boost::beast::websocket::close_reason& reason);

} // namespace market_maker::gateways::detail
