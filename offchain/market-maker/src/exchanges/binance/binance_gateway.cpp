#include "binance_gateway.hpp"
#include "detail/messages.hpp"

#include <boost/asio/error.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/websocket/error.hpp>
#include <boost/system/system_error.hpp>

#include <exception>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace market_maker::exchanges::binance {
namespace {

namespace asio = boost::asio;
using market_data::ConnectionEvent;
using market_data::GatewayState;
using market_data::QuoteUpdate;

struct Disconnection {
    ConnectionEvent event{GatewayState::disconnected, {}, {}};
    std::exception_ptr fatal_error;
};

Disconnection transport_failure(const boost::system::system_error& error)
{
    Disconnection result;
    result.event.error = error.code();
    result.event.message = error.what();
    if (error.code() == asio::error::operation_aborted ||
        error.code() == boost::beast::websocket::error::upgrade_declined ||
        error.code() == boost::beast::websocket::error::message_too_big ||
        error.code().category() == asio::error::get_ssl_category()) {
        result.fatal_error = std::current_exception();
    }
    return result;
}

std::chrono::milliseconds next_delay(std::chrono::milliseconds current,
                                     std::chrono::milliseconds maximum)
{
    // Saturate without overflowing the duration representation.
    return current >= maximum - current ? maximum : current * 2;
}

} // namespace

BinanceGateway::BinanceGateway(network::WsEndpoint endpoint, EventHandler on_event,
                               BinanceGatewayOptions options)
    : options_(options), on_event_(std::move(on_event)),
      ws_(std::move(endpoint), options_.ws_options)
{
    if (!on_event_) {
        throw std::invalid_argument("Binance gateway event handler must be set");
    }
    if (options_.reconnect_delay.count() <= 0 ||
        options_.max_reconnect_delay < options_.reconnect_delay) {
        throw std::invalid_argument("Binance reconnect delays must be positive and ordered");
    }
}

void BinanceGateway::emit_state(GatewayState state)
{
    on_event_(ConnectionEvent{state, {}, {}});
}

void BinanceGateway::stop()
{
    if (state_ == State::idle) {
        return;
    }
    state_ = State::stopping;
    ws_.close();
    if (retry_timer_) {
        retry_timer_->cancel();
    }
}

bool BinanceGateway::is_running() const noexcept
{
    return state_ != State::idle;
}

void BinanceGateway::reset()
{
    ws_.close();
    retry_timer_.reset();
    state_ = State::idle;
}

asio::awaitable<void> BinanceGateway::run() &
{
    if (state_ != State::idle) {
        throw std::logic_error("Binance gateway already has an active run");
    }
    state_ = State::running;
    try {
        auto& retry_timer = retry_timer_.emplace(co_await asio::this_coro::executor);
        auto delay = options_.reconnect_delay;
        while (state_ == State::running) {
            emit_state(GatewayState::connecting);
            if (state_ == State::stopping) {
                break;
            }

            std::optional<Disconnection> disconnected;
            try {
                co_await ws_.connect();
            } catch (const boost::system::system_error& error) {
                disconnected = transport_failure(error);
            }
            if (state_ == State::stopping) {
                break;
            }

            if (!disconnected) {
                emit_state(GatewayState::connected);
                while (state_ == State::running) {
                    std::optional<network::WsMessage> message;
                    try {
                        message = co_await ws_.receive();
                    } catch (const boost::system::system_error& error) {
                        disconnected = transport_failure(error);
                        break;
                    }
                    if (state_ == State::stopping) {
                        break;
                    }
                    if (!message) {
                        const auto reason = ws_.close_reason();
                        disconnected.emplace();
                        disconnected->event.message =
                            "WebSocket peer closed: " + std::to_string(reason.code) + ' ' +
                            std::string(reason.reason.data(), reason.reason.size());
                        break;
                    }
                    detail::ParsedMessage parsed;
                    try {
                        if (message->binary) {
                            throw std::runtime_error("Binance bookTicker message must be text");
                        }
                        parsed = detail::parse_message(message->payload);
                    } catch (const std::runtime_error& error) {
                        disconnected.emplace();
                        disconnected->event.error = boost::system::errc::make_error_code(
                            boost::system::errc::protocol_error);
                        disconnected->event.message = error.what();
                        disconnected->fatal_error = std::current_exception();
                        break;
                    }
                    if (std::holds_alternative<detail::ServerShutdown>(parsed)) {
                        disconnected.emplace();
                        disconnected->event.message = "Binance server shutdown";
                        break;
                    }
                    // Callback exceptions must not be mistaken for transport failures.
                    on_event_(std::get<QuoteUpdate>(std::move(parsed)));
                    delay = options_.reconnect_delay;
                }
            }

            if (state_ == State::stopping) {
                break;
            }
            ws_.close();
            if (!disconnected) {
                throw std::logic_error("Binance connection ended without a reason");
            }
            on_event_(std::move(disconnected->event));
            if (state_ == State::stopping) {
                break;
            }
            if (disconnected->fatal_error) {
                std::rethrow_exception(disconnected->fatal_error);
            }

            retry_timer.expires_after(delay);
            boost::system::error_code error;
            co_await retry_timer.async_wait(asio::redirect_error(asio::use_awaitable, error));
            if (state_ == State::stopping) {
                break;
            }
            if (error) {
                throw boost::system::system_error(error);
            }
            delay = next_delay(delay, options_.max_reconnect_delay);
        }
        emit_state(GatewayState::stopped);
    } catch (...) {
        reset();
        throw;
    }
    reset();
}

} // namespace market_maker::exchanges::binance
