#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>

#include <optional>
#include <string>

namespace market_maker::network {

struct HttpRpcEndpoint {
    std::string host;
    std::string port;
    std::string target;
    bool tls = true;
};

class HttpRpcClient {
public:
    explicit HttpRpcClient(HttpRpcEndpoint endpoint);

    HttpRpcClient(const HttpRpcClient&) = delete;
    HttpRpcClient& operator=(const HttpRpcClient&) = delete;
    HttpRpcClient(HttpRpcClient&&) = delete;
    HttpRpcClient& operator=(HttpRpcClient&&) = delete;

    // Send serialized JSON-RPC over HTTP POST and return the response body.
    // JSON-RPC result/error parsing belongs to the caller. Each request opens
    // a fresh connection; only one request may be active at a time.
    // Use one I/O thread and keep the client alive until completion.
    // The I/O context must outlive the client.
    boost::asio::awaitable<std::string> request(std::string message) &;

    // Permanently stop on the same I/O thread. Pending and future requests
    // fail with operation_aborted. Keep processing I/O until completion.
    void stop();

private:
    using Tcp = boost::asio::ip::tcp;
    using PlainStream = boost::beast::tcp_stream;
    using TlsStream = boost::beast::ssl_stream<PlainStream>;

    void check_result(const boost::system::error_code& error) const;
    void close_connection();
    void reset_connection();

    template <typename Stream>
    boost::asio::awaitable<std::string>
    exchange(Stream& stream, const Tcp::resolver::results_type& addresses, std::string message);

    HttpRpcEndpoint endpoint_;
    bool active_ = false;
    bool stopped_ = false;
    std::optional<Tcp::resolver> resolver_;
    std::optional<boost::asio::ssl::context> tls_context_;
    std::optional<PlainStream> plain_stream_;
    std::optional<TlsStream> tls_stream_;
};

} // namespace market_maker::network
