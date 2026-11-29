#include "ws_client.hpp"

#include <boost/asio/ip/address.hpp>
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

#include <algorithm>
#include <cassert>
#include <charconv>
#include <stdexcept>
#include <type_traits>

namespace market_maker::network {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace ssl = asio::ssl;
namespace websocket = beast::websocket;

bool contains_invalid_character(const std::string& value)
{
    return std::any_of(value.begin(), value.end(),
                       [](unsigned char ch) { return ch <= 0x20 || ch >= 0x7f; });
}

void validate(const WsEndpoint& endpoint, const WsClientOptions& options)
{
    if (endpoint.host.empty() || contains_invalid_character(endpoint.host) ||
        endpoint.host.find_first_of("/[]?#@\\") != std::string::npos) {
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
        contains_invalid_character(endpoint.target) ||
        endpoint.target.find('#') != std::string::npos) {
        throw std::invalid_argument("WebSocket target must be an encoded path with no fragment");
    }
    if (options.connect_timeout.count() <= 0 || options.idle_timeout.count() <= 0 ||
        options.max_message_size == 0) {
        throw std::invalid_argument("WebSocket timeouts and message limit must be positive");
    }
}

std::string host_header(const WsEndpoint& endpoint)
{
    const auto host =
        endpoint.host.find(':') == std::string::npos ? endpoint.host : '[' + endpoint.host + ']';
    return host + ':' + endpoint.port;
}

std::string handshake_error(const websocket::response_type& response)
{
    std::string details = "HTTP " + std::to_string(response.result_int()) + ' ' +
                          std::string(response.reason().substr(0, 128));
    if (!response.body().empty()) {
        details += "; response: " + response.body().substr(0, 1024);
        if (response.body().size() > 1024) {
            details += "...";
        }
    }
    for (char& ch : details) {
        if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) {
            ch = ' ';
        }
    }
    return details;
}

} // namespace

void WsClient::State::begin(Operation operation)
{
    const auto index = static_cast<std::size_t>(operation);
    if (operation == Operation::connect) {
        if (phase_ != Phase::disconnected) {
            throw std::logic_error("WebSocket client is connected or has pending operations");
        }
        assert(pending_.none());
        phase_ = Phase::connecting;
    } else {
        if (pending_.test(index)) {
            throw std::logic_error(operation == Operation::send
                                       ? "WebSocket client already has a pending send"
                                       : "WebSocket client already has a pending receive");
        }
        if (phase_ != Phase::connected) {
            throw boost::system::system_error(asio::error::not_connected);
        }
    }
    pending_.set(index);
}

void WsClient::State::finish(Operation operation) noexcept
{
    const auto index = static_cast<std::size_t>(operation);
    assert(index < pending_.size());
    assert(pending_[index]);
    pending_[index] = false;
    if (phase_ == Phase::connecting) {
        assert(operation == Operation::connect);
        phase_ = Phase::connected;
    } else if (phase_ == Phase::closing && pending_.none()) {
        phase_ = Phase::disconnected;
    }
}

void WsClient::State::close() noexcept
{
    phase_ = pending_.any() ? Phase::closing : Phase::disconnected;
}

bool WsClient::State::is_connected() const noexcept
{
    return phase_ == Phase::connected;
}

bool WsClient::State::is_closed() const noexcept
{
    return phase_ == Phase::disconnected || phase_ == Phase::closing;
}

WsClient::WsClient(WsEndpoint endpoint, WsClientOptions options)
    : endpoint_(std::move(endpoint)), options_(options)
{
}

void WsClient::close()
{
    state_.close();
    // Keep streams alive until pending operations resume. Closing TCP alone
    // leaves the WebSocket idle timer running, so disable its timers too.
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

bool WsClient::is_connected() const noexcept
{
    return state_.is_connected();
}

websocket::close_reason WsClient::close_reason() const
{
    return close_reason_;
}

void WsClient::reset_connection()
{
    // State::begin(connect) ensures the previous connection has fully closed.
    tls_stream_.reset();
    plain_stream_.reset();
    tls_context_.reset();
    resolver_.reset();
    close_reason_ = {};
}

void WsClient::check_result(const boost::system::error_code& error) const
{
    if (state_.is_closed()) {
        throw boost::system::system_error(asio::error::operation_aborted);
    }
    if (error) {
        throw boost::system::system_error(error);
    }
}

template <typename Stream>
asio::awaitable<void> WsClient::handshake(Stream& stream,
                                          const Tcp::resolver::results_type& addresses)
{
    boost::system::error_code error;
    beast::get_lowest_layer(stream).expires_after(options_.connect_timeout);
    co_await beast::get_lowest_layer(stream).async_connect(
        addresses, asio::redirect_error(asio::use_awaitable, error));
    check_result(error);

    if constexpr (std::is_same_v<Stream, TlsStream>) {
        beast::get_lowest_layer(stream).expires_after(options_.connect_timeout);
        co_await stream.next_layer().async_handshake(
            ssl::stream_base::client, asio::redirect_error(asio::use_awaitable, error));
        check_result(error);
    }

    beast::get_lowest_layer(stream).expires_never();
    auto timeouts = websocket::stream_base::timeout::suggested(beast::role_type::client);
    timeouts.handshake_timeout = options_.connect_timeout;
    timeouts.idle_timeout = options_.idle_timeout;
    timeouts.keep_alive_pings = true;
    stream.set_option(timeouts);
    stream.read_message_max(options_.max_message_size);

    websocket::response_type response;
    co_await stream.async_handshake(response, host_header(endpoint_), endpoint_.target,
                                    asio::redirect_error(asio::use_awaitable, error));
    if (!state_.is_closed() && error == websocket::error::upgrade_declined) {
        throw boost::system::system_error(error, handshake_error(response));
    }
    check_result(error);
}

asio::awaitable<void> WsClient::connect() &
{
    state_.begin(Operation::connect);
    try {
        validate(endpoint_, options_);
        reset_connection();
        const auto executor = co_await asio::this_coro::executor;
        resolver_.emplace(executor);
        boost::system::error_code error;
        const auto addresses = co_await resolver_->async_resolve(
            endpoint_.host, endpoint_.port, asio::redirect_error(asio::use_awaitable, error));
        check_result(error);

        if (endpoint_.tls) {
            tls_context_.emplace(ssl::context::tls_client);
            tls_context_->set_default_verify_paths();
            auto& stream = tls_stream_.emplace(executor, *tls_context_);
            stream.next_layer().set_verify_mode(ssl::verify_peer);
            stream.next_layer().set_verify_callback(ssl::host_name_verification(endpoint_.host));
            asio::ip::make_address(endpoint_.host, error);
            if (error && !SSL_set_tlsext_host_name(stream.next_layer().native_handle(),
                                                   endpoint_.host.c_str())) {
                throw boost::system::system_error(boost::system::error_code{
                    static_cast<int>(ERR_get_error()), asio::error::get_ssl_category()});
            }
            co_await handshake(stream, addresses);
        } else {
            auto& stream = plain_stream_.emplace(executor);
            co_await handshake(stream, addresses);
        }
    } catch (...) {
        close();
        state_.finish(Operation::connect);
        throw;
    }
    state_.finish(Operation::connect);
}

asio::awaitable<void> WsClient::send(std::string payload, bool binary) &
{
    state_.begin(Operation::send);
    try {
        boost::system::error_code error;
        if (tls_stream_) {
            tls_stream_->binary(binary);
            co_await tls_stream_->async_write(asio::buffer(payload),
                                              asio::redirect_error(asio::use_awaitable, error));
        } else {
            if (!plain_stream_) {
                throw std::logic_error("Connected WebSocket client has no stream");
            }
            auto& stream = plain_stream_.value();
            stream.binary(binary);
            co_await stream.async_write(asio::buffer(payload),
                                        asio::redirect_error(asio::use_awaitable, error));
        }
        check_result(error);
    } catch (...) {
        close();
        state_.finish(Operation::send);
        throw;
    }
    state_.finish(Operation::send);
}

asio::awaitable<std::optional<WsMessage>> WsClient::receive() &
{
    state_.begin(Operation::receive);
    std::optional<WsMessage> result;
    try {
        beast::flat_buffer buffer;
        boost::system::error_code error;
        bool binary;
        if (tls_stream_) {
            co_await tls_stream_->async_read(buffer,
                                             asio::redirect_error(asio::use_awaitable, error));
            binary = tls_stream_->got_binary();
        } else {
            if (!plain_stream_) {
                throw std::logic_error("Connected WebSocket client has no stream");
            }
            auto& stream = plain_stream_.value();
            co_await stream.async_read(buffer, asio::redirect_error(asio::use_awaitable, error));
            binary = stream.got_binary();
        }
        if (!state_.is_closed() && error == websocket::error::closed) {
            if (tls_stream_) {
                close_reason_ = tls_stream_->reason();
            } else if (plain_stream_) {
                close_reason_ = plain_stream_->reason();
            }
            close();
        } else {
            check_result(error);
            result.emplace(WsMessage{beast::buffers_to_string(buffer.data()), binary});
        }
    } catch (...) {
        close();
        state_.finish(Operation::receive);
        throw;
    }
    state_.finish(Operation::receive);
    co_return result;
}

} // namespace market_maker::network
