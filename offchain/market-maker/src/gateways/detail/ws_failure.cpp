#include "ws_failure.hpp"

#include <boost/asio/error.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/beast/websocket/error.hpp>

#include <string>

namespace market_maker::gateways::detail {

bool is_fatal_ws_error(const boost::system::error_code& error) noexcept
{
    return error == boost::asio::error::operation_aborted ||
           error == boost::beast::websocket::condition::handshake_failed ||
           error == boost::beast::websocket::condition::protocol_violation ||
           error == boost::beast::websocket::error::message_too_big ||
           error.category() == boost::asio::error::get_ssl_category();
}

Disconnection transport_failure(const boost::system::system_error& error, std::exception_ptr cause)
{
    Disconnection result;
    result.event.error = error.code();
    result.event.message = error.what();
    if (is_fatal_ws_error(error.code())) {
        result.fatal_error = cause;
    }
    return result;
}

Disconnection protocol_failure(const std::runtime_error& error, std::exception_ptr cause)
{
    Disconnection result;
    result.event.error = boost::system::errc::make_error_code(boost::system::errc::protocol_error);
    result.event.message = error.what();
    result.fatal_error = cause;
    return result;
}

Disconnection peer_closed(const boost::beast::websocket::close_reason& reason)
{
    Disconnection result;
    result.event.message = "WebSocket peer closed: " + std::to_string(reason.code) + ' ' +
                           std::string(reason.reason.data(), reason.reason.size());
    return result;
}

} // namespace market_maker::gateways::detail
