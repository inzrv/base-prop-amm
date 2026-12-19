#include "ws_feed.hpp"

#include <boost/asio/redirect_error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <exception>
#include <stdexcept>
#include <utility>

namespace market_maker::gateways::detail {
namespace asio = boost::asio;

WsFeed::WsFeed(network::Endpoint endpoint, network::WsClientOptions options,
               ReconnectOptions reconnect)
    : ws_(std::move(endpoint), options), reconnect_(reconnect)
{
    validate_reconnect_options(reconnect_);
}

void WsFeed::stop()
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

bool WsFeed::is_running() const noexcept
{
    return state_ != State::idle;
}

void WsFeed::reset()
{
    ws_.close();
    retry_timer_.reset();
    state_ = State::idle;
}

asio::awaitable<void> WsFeed::run(StateHandler on_state, MessageHandler on_message,
                                  Subscribe subscribe) &
{
    if (is_running()) {
        throw std::logic_error("WebSocket feed already has an active run");
    }
    state_ = State::running;
    try {
        auto& timer = retry_timer_.emplace(co_await asio::this_coro::executor);
        auto delay = reconnect_.initial_delay;
        while (state_ == State::running) {
            on_state({GatewayState::connecting, {}, {}});
            if (state_ == State::stopping) {
                break;
            }

            std::optional<Disconnection> disconnected;
            try {
                co_await ws_.connect();
                if (state_ == State::running && subscribe) {
                    const bool acknowledged = co_await subscribe(ws_);
                    if (!acknowledged) {
                        disconnected = peer_closed(ws_.close_reason());
                    }
                }
            } catch (const boost::system::system_error& error) {
                disconnected = transport_failure(error, std::current_exception());
            } catch (const std::runtime_error& error) {
                disconnected = protocol_failure(error, std::current_exception());
            }

            if (state_ == State::running && !disconnected) {
                on_state({GatewayState::connected, {}, {}});
            }
            while (state_ == State::running && !disconnected) {
                std::optional<network::WsMessage> message;
                try {
                    message = co_await ws_.receive();
                    if (!message) {
                        disconnected = peer_closed(ws_.close_reason());
                        break;
                    }
                    if (message->binary) {
                        throw std::runtime_error("WebSocket feed requires text messages");
                    }
                } catch (const boost::system::system_error& error) {
                    disconnected = transport_failure(error, std::current_exception());
                    break;
                } catch (const std::runtime_error& error) {
                    disconnected = protocol_failure(error, std::current_exception());
                    break;
                }

                // Keep consumer exceptions outside the transport retry policy.
                disconnected = on_message(message->payload);
                if (!disconnected) {
                    delay = reconnect_.initial_delay;
                }
            }

            if (state_ == State::stopping) {
                break;
            }
            ws_.close();
            auto& reason = disconnected.value();
            on_state(std::move(reason.event));
            if (state_ == State::stopping) {
                break;
            }
            if (reason.fatal_error) {
                std::rethrow_exception(reason.fatal_error);
            }

            timer.expires_after(delay);
            boost::system::error_code error;
            co_await timer.async_wait(asio::redirect_error(asio::use_awaitable, error));
            if (state_ == State::stopping) {
                break;
            }
            if (error) {
                throw boost::system::system_error(error);
            }
            delay = next_delay(delay, reconnect_.max_delay);
        }
        on_state({GatewayState::stopped, {}, {}});
    } catch (...) {
        reset();
        throw;
    }
    reset();
}

} // namespace market_maker::gateways::detail
