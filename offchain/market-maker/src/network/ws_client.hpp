#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/stream.hpp>

#include <bitset>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

namespace market_maker::network {

struct WsEndpoint {
    std::string host;
    std::string port;
    std::string target;
    bool tls = true;
};

struct WsClientOptions {
    // The connect timeout applies to TCP, TLS, and WebSocket handshakes.
    std::chrono::milliseconds connect_timeout{30000};
    // WebSocket idle detection and ping/pong processing require receive().
    std::chrono::milliseconds idle_timeout{60000};
    std::size_t max_message_size = std::size_t{1024} * 1024;
};

struct WsMessage {
    std::string payload;
    bool binary = false;
};

class WsClient {
public:
    explicit WsClient(WsEndpoint endpoint, WsClientOptions options = {});

    WsClient(const WsClient&) = delete;
    WsClient& operator=(const WsClient&) = delete;
    WsClient(WsClient&&) = delete;
    WsClient& operator=(WsClient&&) = delete;

    // Use the same I/O context and thread for all operations. Keep the client
    // alive until all operations complete, and its I/O context alive longer.
    // Reconnect explicitly after close() and completion of pending operations.
    boost::asio::awaitable<void> connect() &;

    // One send and one receive may run concurrently. Duplicate operations
    // of the same kind are rejected without disrupting the existing one.
    boost::asio::awaitable<void> send(std::string payload, bool binary = false) &;
    // Return one complete message, or nullopt for a peer WebSocket close frame.
    boost::asio::awaitable<std::optional<WsMessage>> receive() &;

    // Cancel pending operations with operation_aborted; this does not wait for
    // completion or perform a graceful WebSocket closing handshake.
    void close();
    bool is_connected() const noexcept;
    boost::beast::websocket::close_reason close_reason() const;

private:
    using Tcp = boost::asio::ip::tcp;
    using PlainStream = boost::beast::websocket::stream<boost::beast::tcp_stream>;
    using TlsStream =
        boost::beast::websocket::stream<boost::beast::ssl_stream<boost::beast::tcp_stream>>;

    enum class Operation { connect, send, receive };

    class State {
    public:
        void begin(Operation operation);
        void finish(Operation operation) noexcept;
        void close() noexcept;
        bool is_connected() const noexcept;
        bool is_closed() const noexcept;

    private:
        // Disconnected has no pending operations; connecting has only connect;
        // connected permits one send and one receive. Closing retains pending
        // operations until they finish, preventing an early reconnect.
        enum class Phase { disconnected, connecting, connected, closing };

        Phase phase_ = Phase::disconnected;
        std::bitset<3> pending_;
    };

    void check_result(const boost::system::error_code& error) const;
    void reset_connection();

    template <typename Stream>
    boost::asio::awaitable<void> handshake(Stream& stream,
                                           const Tcp::resolver::results_type& addresses);

    WsEndpoint endpoint_;
    WsClientOptions options_;
    State state_;
    boost::beast::websocket::close_reason close_reason_;
    std::optional<Tcp::resolver> resolver_;
    std::optional<boost::asio::ssl::context> tls_context_;
    std::optional<PlainStream> plain_stream_;
    std::optional<TlsStream> tls_stream_;
    boost::beast::flat_buffer receive_buffer_;
};

} // namespace market_maker::network
