#pragma once

#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/websocket/stream.hpp>

namespace market_maker::test_support {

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
