#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

namespace market_maker::network {

struct HttpEndpoint {
    std::string host;
    std::string port;
    std::string target;
    bool tls = true;
};

struct HttpClientOptions {
    // TCP/TLS connection phases; DNS resolution remains cancelable by close().
    std::chrono::milliseconds connect_timeout{30000};
    std::chrono::milliseconds request_timeout{30000};
    std::size_t max_response_body_size = std::size_t{1024} * 1024;
};

struct HttpRequest {
    boost::beast::http::verb method = boost::beast::http::verb::post;
    boost::beast::http::fields headers;
    std::string body;
};

struct HttpResponse {
    unsigned status = 0;
    boost::beast::http::fields headers;
    std::string body;
};

class HttpClient {
public:
    explicit HttpClient(HttpEndpoint endpoint, HttpClientOptions options = {});

    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;
    HttpClient(HttpClient&&) = delete;
    HttpClient& operator=(HttpClient&&) = delete;

    // Use one I/O context/thread. Keep the client alive until all operations
    // complete, and keep its I/O context alive longer than the client.
    // Only one connect() or request() may be active. No automatic reconnects.
    boost::asio::awaitable<void> connect() &;

    // Send to the configured target using the existing HTTP/1.1 connection.
    // All HTTP statuses are returned; transport/protocol errors throw.
    // Host, framing, Connection, Upgrade, and Expect headers are controlled
    // by the client and must not appear in headers. CONNECT is unsupported.
    boost::asio::awaitable<HttpResponse> request(HttpRequest message) &;

    // Immediately cancel/close; pending operations complete with
    // operation_aborted. Reconnect only after those operations finish.
    void close();

    // Last known state; a silent peer disconnect may surface on the next request.
    bool is_connected() const noexcept;

private:
    using Tcp = boost::asio::ip::tcp;
    using PlainStream = boost::beast::tcp_stream;
    using TlsStream = boost::beast::ssl_stream<PlainStream>;

    enum class Operation { connect, request };

    class State {
    public:
        // Request preparation may fail before I/O without changing state.
        void check_can_begin(Operation operation) const;
        void begin(Operation operation);
        void finish(Operation operation) noexcept;
        void close() noexcept;
        bool is_connected() const noexcept;
        bool is_closed() const noexcept;
        bool has_pending_operation() const noexcept;

    private:
        // Closing retains the active operation until its coroutine finishes,
        // including a complete response that closes the connection.
        enum class Phase { disconnected, connecting, connected, requesting, closing };

        Phase phase_ = Phase::disconnected;
    };

    void check_result(const boost::system::error_code& error) const;
    void close_transport();
    void reset_connection();

    template <typename Stream>
    boost::asio::awaitable<void> establish(Stream& stream,
                                           const Tcp::resolver::results_type& addresses);

    template <typename Stream>
    boost::asio::awaitable<HttpResponse>
    exchange(Stream& stream, boost::beast::http::request<boost::beast::http::string_body> message);

    HttpEndpoint endpoint_;
    HttpClientOptions options_;
    State state_;
    std::optional<Tcp::resolver> resolver_;
    std::optional<boost::asio::ssl::context> tls_context_;
    std::optional<PlainStream> plain_stream_;
    std::optional<TlsStream> tls_stream_;
    boost::beast::flat_buffer buffer_;
};

} // namespace market_maker::network
