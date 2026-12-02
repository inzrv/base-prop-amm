#include "application.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/system/system_error.hpp>

#include <csignal>
#include <cstdlib>
#include <stdexcept>
#include <utility>
#include <variant>

namespace market_maker {
namespace {

namespace asio = boost::asio;
using market_data::ConnectionEvent;
using market_data::GatewayState;
using market_data::QuoteUpdate;

std::shared_ptr<spdlog::logger> require_logger(std::shared_ptr<spdlog::logger> logger)
{
    if (!logger) {
        throw std::invalid_argument("Application logger must be set");
    }
    return logger;
}

template <typename State> const char* state_name(State state)
{
    switch (state) {
    case State::connecting:
        return "connecting";
    case State::connected:
        return "connected";
    case State::disconnected:
        return "disconnected";
    case State::stopped:
        return "stopped";
    }
    return "unknown";
}

} // namespace

Application::Application(ApplicationOptions options, std::shared_ptr<spdlog::logger> logger)
    : signals_(io_, SIGINT, SIGTERM), logger_(require_logger(std::move(logger))),
      binance_{
          .logger = logger_->clone("binance"),
          .gateway = exchanges::binance::BinanceGateway(
              std::move(options.binance_endpoint),
              [this](market_data::MarketDataEvent event) { on_market_event(std::move(event)); },
              options.binance_options),
          .latest_quote = std::nullopt,
      },
      base_{
          .logger = logger_->clone("base"),
          .gateway = chains::base::BaseGateway(
              std::move(options.base_endpoint), std::move(options.base_ws_endpoint),
              [this](chains::base::BaseEvent event) { on_base_event(std::move(event)); },
              options.base_options),
          .latest_block = std::nullopt,
      }
{
}

asio::io_context::executor_type Application::executor() noexcept
{
    return io_.get_executor();
}

const std::optional<QuoteUpdate>& Application::latest_quote() const noexcept
{
    return binance_.latest_quote;
}

const std::optional<evm::BlockHeader>& Application::latest_block() const noexcept
{
    return base_.latest_block;
}

void Application::stop()
{
    asio::post(io_, [this] { request_stop(); });
}

void Application::request_stop()
{
    if (state_ == State::finished) {
        return;
    }
    state_ = State::stopping;
    binance_.latest_quote.reset();
    base_.latest_block.reset();
    binance_.gateway.stop();
    base_.gateway.stop();
    signals_.cancel();
}

bool Application::is_expected_cancellation(const std::exception_ptr& error) const
{
    if (state_ != State::stopping) {
        return false;
    }
    try {
        std::rethrow_exception(error);
    } catch (const boost::system::system_error& exception) {
        return exception.code() == asio::error::operation_aborted;
    } catch (...) {
        return false;
    }
}

void Application::on_complete(std::exception_ptr error)
{
    if (error && !is_expected_cancellation(error) && !failure_) {
        failure_ = error;
    }
    request_stop();
}

int Application::run()
{
    if (state_ != State::created) {
        throw std::logic_error("Application run may only be called once");
    }
    state_ = State::running;
    try {
        logger_->info("Application started");
        signals_.async_wait([this](boost::system::error_code error, int) {
            if (error == asio::error::operation_aborted) {
                return;
            }
            if (error) {
                on_complete(std::make_exception_ptr(boost::system::system_error(error)));
            } else {
                request_stop();
            }
        });
        asio::co_spawn(io_, run_binance_gateway(),
                       [this](std::exception_ptr error) { on_complete(error); });
        asio::co_spawn(io_, run_base_gateway(),
                       [this](std::exception_ptr error) { on_complete(error); });
    } catch (...) {
        failure_ = std::current_exception();
        request_stop();
    }

    // A handler posted by another component may throw. Cancel owned operations
    // and resume dispatching so their coroutine frames finish before destruction.
    for (;;) {
        try {
            io_.run();
            break;
        } catch (...) {
            if (!failure_) {
                failure_ = std::current_exception();
            }
            request_stop();
        }
    }
    binance_.latest_quote.reset();
    base_.latest_block.reset();
    state_ = State::finished;
    const auto result = report_result();
    logger_->flush();
    return result;
}

asio::awaitable<void> Application::run_binance_gateway()
{
    // A stop queued before run() must prevent starting any network operation.
    if (state_ != State::running) {
        co_return;
    }
    co_await binance_.gateway.run();
}

asio::awaitable<void> Application::run_base_gateway()
{
    if (state_ != State::running) {
        co_return;
    }
    co_await base_.gateway.run();
}

void Application::on_market_event(market_data::MarketDataEvent event)
{
    if (auto* quote = std::get_if<QuoteUpdate>(&event)) {
        process_quote(std::move(*quote));
        return;
    }
    const auto& connection = std::get<ConnectionEvent>(event);
    if (connection.state != GatewayState::connected) {
        binance_.latest_quote.reset();
    }
    const auto level =
        connection.state == GatewayState::disconnected ? spdlog::level::warn : spdlog::level::info;
    if (connection.message.empty()) {
        binance_.logger->log(level, "{}", state_name(connection.state));
    } else {
        binance_.logger->log(level, "{}: {}", state_name(connection.state), connection.message);
    }
}

void Application::process_quote(QuoteUpdate quote)
{
    binance_.latest_quote = std::move(quote);
    const auto& current = binance_.latest_quote.value();
    binance_.logger->debug("{} bid={} qty={} ask={} qty={} update={}", current.symbol,
                           current.bid_price, current.bid_quantity, current.ask_price,
                           current.ask_quantity, current.update_id);
}

void Application::on_base_event(chains::base::BaseEvent event)
{
    if (auto* block = std::get_if<evm::BlockHeader>(&event)) {
        process_block(std::move(*block));
        return;
    }
    const auto& connection = std::get<chains::base::ConnectionEvent>(event);
    if (connection.state != chains::base::GatewayState::connected) {
        base_.latest_block.reset();
    }
    const auto level = connection.state == chains::base::GatewayState::disconnected
                           ? spdlog::level::warn
                           : spdlog::level::info;
    if (connection.message.empty()) {
        base_.logger->log(level, "{}", state_name(connection.state));
    } else {
        base_.logger->log(level, "{}: {}", state_name(connection.state), connection.message);
    }
}

void Application::process_block(evm::BlockHeader block)
{
    if (const auto& previous = base_.latest_block; previous.has_value()) {
        const bool duplicate = block.number == previous->number && block.hash == previous->hash;
        const bool extends_previous = block.number > previous->number &&
                                      block.number - previous->number == 1 &&
                                      block.parent_hash == previous->hash;
        if (!duplicate && !extends_previous) {
            base_.logger->warn("Block discontinuity: previous={} hash={} current={} parent={}; "
                               "chain reconciliation is required",
                               previous->number, previous->hash, block.number, block.parent_hash);
        }
    }
    base_.latest_block = std::move(block);
    const auto& current = base_.latest_block.value();
    // Coordinate transaction reconciliation and quote publication from this point.
    base_.logger->debug("Block number={} hash={} parent={}", current.number, current.hash,
                        current.parent_hash);
}

int Application::report_result()
{
    if (!failure_) {
        logger_->info("Application stopped");
        return EXIT_SUCCESS;
    }
    try {
        std::rethrow_exception(failure_);
    } catch (const std::exception& exception) {
        logger_->error("Application failed: {}", exception.what());
    } catch (...) {
        logger_->error("Application failed with an unknown exception");
    }
    return EXIT_FAILURE;
}

} // namespace market_maker
