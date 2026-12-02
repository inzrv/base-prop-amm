#include "base_gateway.hpp"
#include "detail/messages.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/websocket/error.hpp>
#include <boost/system/system_error.hpp>

#include <exception>
#include <stdexcept>
#include <utility>

namespace market_maker::chains::base {
namespace {

namespace asio = boost::asio;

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

Disconnection protocol_failure(const std::runtime_error& error)
{
    Disconnection result;
    result.event.error = boost::system::errc::make_error_code(boost::system::errc::protocol_error);
    result.event.message = error.what();
    result.fatal_error = std::current_exception();
    return result;
}

Disconnection peer_closed(const network::WsClient& client)
{
    const auto reason = client.close_reason();
    Disconnection result;
    result.event.message = "WebSocket peer closed: " + std::to_string(reason.code) + ' ' +
                           std::string(reason.reason.data(), reason.reason.size());
    return result;
}

std::chrono::milliseconds next_delay(std::chrono::milliseconds current,
                                     std::chrono::milliseconds maximum)
{
    return current >= maximum - current ? maximum : current * 2;
}

template <typename Result> [[noreturn]] Result rpc_not_implemented(const char* method)
{
    throw std::logic_error(std::string("BaseGateway::") + method + " is not implemented");
}

} // namespace

BaseGateway::BaseGateway(network::HttpEndpoint http_endpoint, network::WsEndpoint ws_endpoint,
                         EventHandler on_event, BaseGatewayOptions options)
    : options_(options), on_event_(std::move(on_event)),
      http_(std::move(http_endpoint), options_.http_options),
      ws_(std::move(ws_endpoint), options_.ws_options)
{
    if (!on_event_) {
        throw std::invalid_argument("Base gateway event handler must be set");
    }
    if (options_.reconnect_delay.count() <= 0 ||
        options_.max_reconnect_delay < options_.reconnect_delay ||
        options_.subscribe_timeout.count() <= 0) {
        throw std::invalid_argument("Base reconnect delays must be positive and ordered, and "
                                    "subscription timeout positive");
    }
}

asio::awaitable<void> BaseGateway::connect() &
{
    return http_.connect();
}

void BaseGateway::emit_state(GatewayState state)
{
    on_event_(ConnectionEvent{state, {}, {}});
}

asio::awaitable<std::optional<std::string>> BaseGateway::subscribe()
{
    const auto executor = co_await asio::this_coro::executor;
    auto& deadline = subscription_timer_.emplace(executor);
    asio::steady_timer completion(executor, asio::steady_timer::time_point::max());
    bool active = true;
    bool finished = false;
    bool timed_out = false;
    boost::system::error_code deadline_error;
    deadline.expires_after(options_.subscribe_timeout);
    deadline.async_wait([&](boost::system::error_code error) {
        deadline_error = error;
        finished = true;
        if (!error && active) {
            timed_out = true;
            ws_.close();
        }
        completion.cancel();
    });

    std::optional<std::string> subscription;
    std::exception_ptr failure;
    try {
        co_await ws_.send(detail::subscription_request());
        auto message = co_await ws_.receive();
        if (message) {
            if (message->binary) {
                throw std::runtime_error("Base subscription response must be text");
            }
            subscription = detail::parse_subscription_response(message->payload);
        }
    } catch (...) {
        failure = std::current_exception();
    }

    active = false;
    deadline.cancel();
    // Drain the deadline callback before its captured coroutine locals or the
    // gateway can be destroyed. Cancellation must not interrupt this cleanup.
    if (!finished) {
        const auto throw_if_cancelled = co_await asio::this_coro::throw_if_cancelled();
        co_await asio::this_coro::throw_if_cancelled(false);
        boost::system::error_code ignored;
        co_await completion.async_wait(asio::bind_cancellation_slot(
            asio::cancellation_slot{}, asio::redirect_error(asio::use_awaitable, ignored)));
        co_await asio::this_coro::throw_if_cancelled(throw_if_cancelled);
    }
    subscription_timer_.reset();
    if (timed_out) {
        throw boost::system::system_error(asio::error::timed_out);
    }
    if (deadline_error && deadline_error != asio::error::operation_aborted) {
        throw boost::system::system_error(deadline_error);
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
    co_return subscription;
}

asio::awaitable<void> BaseGateway::run() &
{
    if (state_ != State::idle) {
        throw std::logic_error("Base gateway already has an active run");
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
            std::optional<std::string> subscription;
            try {
                co_await ws_.connect();
                if (state_ == State::running) {
                    subscription = co_await subscribe();
                    if (!subscription) {
                        disconnected = peer_closed(ws_);
                    }
                }
            } catch (const boost::system::system_error& error) {
                disconnected = transport_failure(error);
            } catch (const std::runtime_error& error) {
                disconnected = protocol_failure(error);
            }
            if (state_ == State::stopping) {
                break;
            }

            if (!disconnected) {
                if (!subscription) {
                    throw std::logic_error("Base subscription ended without a result");
                }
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
                        disconnected = peer_closed(ws_);
                        break;
                    }
                    evm::BlockHeader header;
                    try {
                        if (message->binary) {
                            throw std::runtime_error("Base block notification must be text");
                        }
                        header = detail::parse_block_notification(message->payload, *subscription);
                    } catch (const std::runtime_error& error) {
                        disconnected = protocol_failure(error);
                        break;
                    }
                    // Callback exceptions must not be retried as transport failures.
                    on_event_(std::move(header));
                    delay = options_.reconnect_delay;
                }
            }

            if (state_ == State::stopping) {
                break;
            }
            ws_.close();
            if (!disconnected) {
                throw std::logic_error("Base connection ended without a reason");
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

asio::awaitable<std::uint64_t> BaseGateway::chain_id() &
{
    co_return rpc_not_implemented<std::uint64_t>("chain_id");
}

asio::awaitable<std::string> BaseGateway::call(evm::ContractCall, std::string) &
{
    co_return rpc_not_implemented<std::string>("call");
}

asio::awaitable<std::string> BaseGateway::send_raw_transaction(std::string) &
{
    co_return rpc_not_implemented<std::string>("send_raw_transaction");
}

asio::awaitable<std::optional<evm::TransactionReceipt>>
BaseGateway::get_transaction_receipt(std::string) &
{
    co_return rpc_not_implemented<std::optional<evm::TransactionReceipt>>(
        "get_transaction_receipt");
}

void BaseGateway::stop()
{
    http_.close();
    if (state_ == State::idle) {
        return;
    }
    state_ = State::stopping;
    ws_.close();
    if (retry_timer_) {
        retry_timer_->cancel();
    }
    if (subscription_timer_) {
        subscription_timer_->cancel();
    }
}

bool BaseGateway::is_running() const noexcept
{
    return state_ != State::idle;
}

void BaseGateway::reset()
{
    ws_.close();
    retry_timer_.reset();
    subscription_timer_.reset();
    state_ = State::idle;
}

bool BaseGateway::is_connected() const noexcept
{
    return http_.is_connected();
}

} // namespace market_maker::chains::base
