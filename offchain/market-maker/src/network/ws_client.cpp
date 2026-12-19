#include "ws_client.hpp"
#include "detail/connection.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/system/system_error.hpp>

#include <cassert>
#include <stdexcept>

namespace market_maker::network {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;

void validate(const Endpoint& endpoint, const WsClientOptions& options)
{
    validate_endpoint(endpoint, "WebSocket");
    if (options.connect_timeout.count() <= 0 || options.idle_timeout.count() <= 0 ||
        options.max_message_size == 0) {
        throw std::invalid_argument("WebSocket timeouts and message limit must be positive");
    }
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

WsClient::WsClient(Endpoint endpoint, WsClientOptions options)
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
    if (auto* plain = std::get_if<PlainStream>(&stream_)) {
        beast::get_lowest_layer(*plain).close();
        plain->set_option(disabled_timeouts);
    } else if (auto* tls = std::get_if<TlsStream>(&stream_)) {
        beast::get_lowest_layer(*tls).close();
        tls->set_option(disabled_timeouts);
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
    stream_.emplace<std::monostate>();
    tls_context_.reset();
    resolver_.reset();
    receive_buffer_.consume(receive_buffer_.size());
    close_reason_ = {};
}

template <typename Stream>
asio::awaitable<void> WsClient::handshake(Stream& stream,
                                          const Tcp::resolver::results_type& addresses)
{
    boost::system::error_code error;
    co_await detail::establish_transport(stream.next_layer(), addresses, options_.connect_timeout,
                                         state_);
    auto timeouts = websocket::stream_base::timeout::suggested(beast::role_type::client);
    timeouts.handshake_timeout = options_.connect_timeout;
    timeouts.idle_timeout = options_.idle_timeout;
    timeouts.keep_alive_pings = true;
    stream.set_option(timeouts);
    stream.read_message_max(options_.max_message_size);

    websocket::response_type response;
    co_await stream.async_handshake(response, detail::host_header(endpoint_.host, endpoint_.port),
                                    endpoint_.target,
                                    asio::redirect_error(asio::use_awaitable, error));
    if (!state_.is_closed() && error == websocket::error::upgrade_declined) {
        throw boost::system::system_error(error, handshake_error(response));
    }
    detail::check_result(state_.is_closed(), error);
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
        detail::check_result(state_.is_closed(), error);

        if (endpoint_.tls) {
            tls_context_.emplace(detail::make_tls_context());
            auto& stream = stream_.emplace<TlsStream>(executor, *tls_context_);
            detail::configure_tls_peer(stream.next_layer(), endpoint_.host);
            co_await handshake(stream, addresses);
        } else {
            auto& stream = stream_.emplace<PlainStream>(executor);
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
        if (auto* tls = std::get_if<TlsStream>(&stream_)) {
            tls->binary(binary);
            co_await tls->async_write(asio::buffer(payload),
                                      asio::redirect_error(asio::use_awaitable, error));
        } else {
            auto& stream = std::get<PlainStream>(stream_);
            stream.binary(binary);
            co_await stream.async_write(asio::buffer(payload),
                                        asio::redirect_error(asio::use_awaitable, error));
        }
        detail::check_result(state_.is_closed(), error);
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
        boost::system::error_code error;
        auto* tls = std::get_if<TlsStream>(&stream_);
        if (tls) {
            co_await tls->async_read(receive_buffer_,
                                     asio::redirect_error(asio::use_awaitable, error));
        } else {
            auto& stream = std::get<PlainStream>(stream_);
            co_await stream.async_read(receive_buffer_,
                                       asio::redirect_error(asio::use_awaitable, error));
        }
        if (!state_.is_closed() && error == websocket::error::closed) {
            close_reason_ = tls ? tls->reason() : std::get<PlainStream>(stream_).reason();
            close();
        } else {
            detail::check_result(state_.is_closed(), error);
            const bool binary =
                tls ? tls->got_binary() : std::get<PlainStream>(stream_).got_binary();
            result.emplace(WsMessage{beast::buffers_to_string(receive_buffer_.data()), binary});
            receive_buffer_.consume(receive_buffer_.size());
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
