#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/websocket/stream.hpp>

#include <functional>
#include <stdexcept>

namespace market_maker::test_support {

// Capture the error of a failing operation, including exceptions from a coroutine.
boost::system::error_code operation_error(const std::function<void()>& operation);
void expect_error(const std::function<void()>& operation, boost::system::error_code expected);

// Run on the client's I/O thread before a cancelled operation has resumed.
template <typename Client>
boost::asio::awaitable<void> close_and_reject_early_reconnect(Client& client)
{
    client.close();
    try {
        co_await client.connect();
    } catch (const std::logic_error&) {
        co_return;
    }
    throw std::runtime_error("Reconnected before the cancelled operation completed");
}

// Read one request; scenarios that pipeline messages must keep their own buffer.
template <typename Stream>
boost::beast::http::request<boost::beast::http::string_body> read_request(Stream& stream)
{
    boost::beast::flat_buffer buffer;
    boost::beast::http::request_parser<boost::beast::http::string_body> parser;
    boost::beast::http::read(stream, buffer, parser);
    return parser.release();
}

// Require the next read to report EOF/reset; unexpected bytes fail the assertion.
void expect_peer_closed(boost::asio::ip::tcp::socket& socket);
// Allow pending protocol bytes before EOF/reset (e.g. TLS records or a WS close frame).
void drain_until_peer_closed(boost::asio::ip::tcp::socket& socket);
// A pong proves that the client's receive operation is processing control frames.
void ping_and_expect_pong(boost::beast::websocket::stream<boost::asio::ip::tcp::socket>& stream);

} // namespace market_maker::test_support
