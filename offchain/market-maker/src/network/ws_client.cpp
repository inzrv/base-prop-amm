#include "ws_client.hpp"

#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/system/system_error.hpp>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <charconv>
#include <chrono>
#include <stdexcept>
#include <type_traits>

namespace market_maker::network {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace ssl = asio::ssl;
namespace websocket = beast::websocket;
using namespace std::chrono_literals;

void validate(const WsEndpoint& endpoint, const MessageHandler& on_message)
{
    if (endpoint.host.empty() || endpoint.host.find_first_of("/[] \t\r\n") != std::string::npos) {
        throw std::invalid_argument(
            "WebSocket host must be a hostname or an unbracketed IP address");
    }
    unsigned port = 0;
    const auto parsed =
        std::from_chars(endpoint.port.data(), endpoint.port.data() + endpoint.port.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != endpoint.port.data() + endpoint.port.size() ||
        port == 0 || port > 65535) {
        throw std::invalid_argument("WebSocket port must be a number between 1 and 65535");
    }
    if (endpoint.target.empty() || endpoint.target.front() != '/' ||
        endpoint.target.find_first_of(" \t\r\n#") != std::string::npos) {
        throw std::invalid_argument(
            "WebSocket target must start with '/' and contain no whitespace or fragment");
    }
    if (!on_message) {
        throw std::invalid_argument("WebSocket message handler must be set");
    }
}

std::string host_header(const WsEndpoint& endpoint)
{
    const auto host =
        endpoint.host.find(':') == std::string::npos ? endpoint.host : '[' + endpoint.host + ']';
    return host + ':' + endpoint.port;
}

} // namespace

WsClient::WsClient(WsEndpoint endpoint) : endpoint_(std::move(endpoint)) {}

void WsClient::stop()
{
    if (stopped_) {
        return;
    }
    stopped_ = true;
    // Closing TCP alone leaves the WebSocket idle timer running.
    const websocket::stream_base::timeout disabled_timeouts{websocket::stream_base::none(),
                                                            websocket::stream_base::none(), false};
    if (plain_stream_) {
        beast::get_lowest_layer(*plain_stream_).close();
        plain_stream_->set_option(disabled_timeouts);
    }
    if (tls_stream_) {
        beast::get_lowest_layer(*tls_stream_).close();
        tls_stream_->set_option(disabled_timeouts);
    }
    if (resolver_) {
        resolver_->cancel();
    }
}

bool WsClient::check_result(const boost::system::error_code& error) const
{
    if (stopped_) {
        return false;
    }
    if (error) {
        throw boost::system::system_error(error);
    }
    return true;
}

template <typename Stream>
asio::awaitable<void> WsClient::connect_and_read(Stream& stream,
                                                 const Tcp::resolver::results_type& addresses,
                                                 const MessageHandler& on_message)
{
    boost::system::error_code error;
    beast::get_lowest_layer(stream).expires_after(30s);
    co_await beast::get_lowest_layer(stream).async_connect(
        addresses, asio::redirect_error(asio::use_awaitable, error));
    if (!check_result(error)) {
        co_return;
    }

    if constexpr (std::is_same_v<Stream, TlsStream>) {
        beast::get_lowest_layer(stream).expires_after(30s);
        co_await stream.next_layer().async_handshake(
            ssl::stream_base::client, asio::redirect_error(asio::use_awaitable, error));
        if (!check_result(error)) {
            co_return;
        }
    }

    // WebSocket timeouts take over from tcp_stream after TCP/TLS setup.
    beast::get_lowest_layer(stream).expires_never();
    auto timeouts = websocket::stream_base::timeout::suggested(beast::role_type::client);
    timeouts.handshake_timeout = 30s;
    timeouts.idle_timeout = 60s;
    timeouts.keep_alive_pings = true;
    stream.set_option(timeouts);
    stream.read_message_max(1024 * 1024);

    websocket::response_type response;
    co_await stream.async_handshake(response, host_header(endpoint_), endpoint_.target,
                                    asio::redirect_error(asio::use_awaitable, error));
    if (!stopped_ && error == websocket::error::upgrade_declined) {
        std::string details =
            "HTTP " + std::to_string(response.result_int()) + ' ' + std::string(response.reason());
        auto body = response.body().substr(0, 1024);
        for (char& ch : body) {
            if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) {
                ch = ' ';
            }
        }
        if (!body.empty()) {
            details += "; response: " + body;
            if (response.body().size() > body.size()) {
                details += "...";
            }
        }
        throw boost::system::system_error(error, details);
    }
    if (!check_result(error)) {
        co_return;
    }

    beast::flat_buffer buffer;
    while (!stopped_) {
        co_await stream.async_read(buffer, asio::redirect_error(asio::use_awaitable, error));
        if (stopped_ || error == websocket::error::closed) {
            co_return;
        }
        check_result(error);
        on_message(beast::buffers_to_string(buffer.data()));
        buffer.consume(buffer.size());
    }
}

asio::awaitable<void> WsClient::run(MessageHandler on_message) &
{
    // Reject another execution without stopping the existing connection.
    if (started_) {
        throw std::logic_error("WebSocket client can only be run once");
    }
    started_ = true;
    if (stopped_) {
        co_return;
    }

    try {
        validate(endpoint_, on_message);
        const auto executor = co_await asio::this_coro::executor;
        resolver_.emplace(executor);
        boost::system::error_code error;
        const auto addresses = co_await resolver_->async_resolve(
            endpoint_.host, endpoint_.port, asio::redirect_error(asio::use_awaitable, error));
        if (!check_result(error)) {
            co_return;
        }

        if (endpoint_.tls) {
            tls_context_.emplace(ssl::context::tls_client);
            tls_context_->set_default_verify_paths();
            auto& stream = tls_stream_.emplace(executor, *tls_context_);
            stream.next_layer().set_verify_mode(ssl::verify_peer);
            stream.next_layer().set_verify_callback(ssl::host_name_verification(endpoint_.host));
            if (!SSL_set_tlsext_host_name(stream.next_layer().native_handle(),
                                          endpoint_.host.c_str())) {
                throw boost::system::system_error(boost::system::error_code{
                    static_cast<int>(ERR_get_error()), asio::error::get_ssl_category()});
            }
            co_await connect_and_read(stream, addresses, on_message);
        } else {
            auto& stream = plain_stream_.emplace(executor);
            co_await connect_and_read(stream, addresses, on_message);
        }
    } catch (...) {
        stop();
        throw;
    }
    stop();
}

} // namespace market_maker::network
