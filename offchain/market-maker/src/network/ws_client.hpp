#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/stream.hpp>

#include <functional>
#include <optional>
#include <string>

namespace market_maker::network {

struct WsEndpoint {
    std::string host;
    std::string port;
    std::string target;
    bool tls = true;
};

using MessageHandler = std::function<void(std::string)>;

class WsClient {
public:
    explicit WsClient(WsEndpoint endpoint);

    WsClient(const WsClient&) = delete;
    WsClient& operator=(const WsClient&) = delete;
    WsClient(WsClient&&) = delete;
    WsClient& operator=(WsClient&&) = delete;

    // Run once, on one I/O thread. Keep the client alive until completion,
    // and keep its I/O context alive longer than the client.
    // The handler receives complete messages and must not block.
    boost::asio::awaitable<void> run(MessageHandler on_message) &;

    // Cancel and close the connection on the same I/O thread. This does not
    // wait for run() to finish; continue processing I/O until it completes.
    void stop();

private:
    using Tcp = boost::asio::ip::tcp;
    using PlainStream = boost::beast::websocket::stream<boost::beast::tcp_stream>;
    using TlsStream =
        boost::beast::websocket::stream<boost::beast::ssl_stream<boost::beast::tcp_stream>>;

    bool check_result(const boost::system::error_code& error) const;

    template <typename Stream>
    boost::asio::awaitable<void> connect_and_read(Stream& stream,
                                                  const Tcp::resolver::results_type& addresses,
                                                  const MessageHandler& on_message);

    WsEndpoint endpoint_;
    bool started_ = false;
    bool stopped_ = false;
    std::optional<Tcp::resolver> resolver_;
    std::optional<boost::asio::ssl::context> tls_context_;
    std::optional<PlainStream> plain_stream_;
    std::optional<TlsStream> tls_stream_;
};

} // namespace market_maker::network
