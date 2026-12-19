#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>

#include <chrono>
#include <string>
#include <type_traits>

namespace market_maker::network::detail {

std::string host_header(const std::string& host, const std::string& port);

boost::asio::ssl::context make_tls_context();
void configure_tls_peer(boost::beast::ssl_stream<boost::beast::tcp_stream>& stream,
                        const std::string& host);

// A close can overtake a successful completion queued on the I/O thread.
void check_result(bool closed, const boost::system::error_code& error);

template <typename Stream, typename State>
boost::asio::awaitable<void>
establish_transport(Stream& stream, const boost::asio::ip::tcp::resolver::results_type& addresses,
                    std::chrono::milliseconds timeout, const State& state)
{
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    boost::system::error_code error;
    auto& transport = beast::get_lowest_layer(stream);
    transport.expires_after(timeout);
    co_await transport.async_connect(addresses, asio::redirect_error(asio::use_awaitable, error));
    check_result(state.is_closed(), error);
    if constexpr (std::is_same_v<Stream, beast::ssl_stream<beast::tcp_stream>>) {
        transport.expires_after(timeout);
        co_await stream.async_handshake(asio::ssl::stream_base::client,
                                        asio::redirect_error(asio::use_awaitable, error));
        check_result(state.is_closed(), error);
    }
    transport.expires_never();
}

} // namespace market_maker::network::detail
