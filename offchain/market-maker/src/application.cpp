#include "application.hpp"
#include "evm/encoding.hpp"
#include "gateways/events.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <csignal>
#include <cstdlib>
#include <stdexcept>
#include <utility>
#include <variant>

namespace market_maker {
namespace {

namespace asio = boost::asio;
using gateways::ConnectionEvent;
using gateways::GatewayState;
using market_data::QuoteUpdate;

std::shared_ptr<spdlog::logger> require_logger(std::shared_ptr<spdlog::logger> logger)
{
    if (!logger) {
        throw std::invalid_argument("Application logger must be set");
    }
    return logger;
}

void log_connection(spdlog::logger& logger, const ConnectionEvent& connection)
{
    const auto level =
        connection.state == GatewayState::disconnected ? spdlog::level::warn : spdlog::level::info;
    if (connection.message.empty()) {
        logger.log(level, "{}", gateways::state_name(connection.state));
    } else {
        logger.log(level, "{}: {}", gateways::state_name(connection.state), connection.message);
    }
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
      },
      account_address_(std::move(options.base_account_address)),
      wakeup_(io_, asio::steady_timer::time_point::max())
{
    if (options.publication) {
        publisher_.emplace(std::move(*options.publication), base_.gateway, *logger_);
        if (account_address_ &&
            evm::normalize_address(*account_address_) != publisher_->address()) {
            throw std::invalid_argument(
                "base.account_address does not match the publication signer");
        }
        account_address_ = publisher_->address();
    }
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

const publication::PendingPublication* Application::pending_publication() const noexcept
{
    return publisher_ ? publisher_->pending() : nullptr;
}

void Application::stop()
{
    asio::post(io_, [this] { request_stop(); });
}

void Application::request_stop()
{
    if (state_ != State::running) {
        return;
    }
    state_ = State::stopping;
    binance_.latest_quote.reset();
    base_.latest_block.reset();
    block_pending_ = false;
    wakeup_.cancel();
    if (publisher_) {
        publisher_->stop();
    }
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
        // A stop queued before run() takes precedence over opening sockets.
        asio::post(io_, [this] { start(); });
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
    state_ = State::finished;
    const auto result = report_result();
    logger_->flush();
    return result;
}

void Application::start()
{
    if (state_ != State::running) {
        return;
    }
    const auto complete = [this](std::exception_ptr error) { on_complete(error); };
    asio::co_spawn(io_, binance_.gateway.run(), complete);
    asio::co_spawn(io_, base_.gateway.run(), complete);
    if (account_address_) {
        asio::co_spawn(io_, run_publication(), complete);
    }
}

asio::awaitable<void> Application::run_publication()
{
    while (state_ == State::running) {
        if (!block_pending_ || !base_.latest_block) {
            boost::system::error_code error;
            co_await wakeup_.async_wait(asio::redirect_error(asio::use_awaitable, error));
            if (error && error != asio::error::operation_aborted) {
                throw boost::system::system_error(error);
            }
            continue;
        }
        // Keep a stable snapshot across RPC waits. New heads set the flag again
        // and replace the shared header, so only the newest head is processed next.
        block_pending_ = false;
        const auto block = *base_.latest_block;
        co_await process_publication(block);
    }
}

asio::awaitable<void> Application::process_publication(const evm::BlockHeader& block)
{
    if (!base_.gateway.is_connected()) {
        co_await base_.gateway.connect();
    }
    if (state_ != State::running || !account_address_) {
        co_return;
    }
    const auto& address = *account_address_;
    const auto nonce = co_await base_.gateway.get_transaction_count(
        address, evm::format_quantity_u64(block.number));
    if (state_ != State::running) {
        co_return;
    }
    logger_->debug("Account nonce: block={} hash={} address={} nonce={}", block.number, block.hash,
                   address, nonce);
    if (!publisher_) {
        co_return;
    }
    const bool ready = co_await publisher_->prepare(block, nonce);
    // A newer head or disconnect may have arrived while we were waiting for RPC.
    if (ready && !block_pending_ && base_.latest_block && binance_.latest_quote) {
        co_await publisher_->submit(block, nonce, *binance_.latest_quote);
    }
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
    log_connection(*binance_.logger, connection);
}

void Application::process_quote(QuoteUpdate quote)
{
    // A replay must not replace a newer book or refresh its local receipt time.
    const auto& previous = binance_.latest_quote;
    if (previous && quote.symbol == previous->symbol && quote.update_id <= previous->update_id) {
        return;
    }
    const auto& current = binance_.latest_quote.emplace(std::move(quote));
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
    const auto& connection = std::get<ConnectionEvent>(event);
    if (connection.state != GatewayState::connected) {
        base_.latest_block.reset();
        block_pending_ = false;
    }
    log_connection(*base_.logger, connection);
}

void Application::process_block(evm::BlockHeader block)
{
    if (state_ != State::running) {
        return;
    }
    if (const auto& previous = base_.latest_block; previous.has_value()) {
        if (block.number == previous->number && block.hash == previous->hash) {
            return;
        }
        const bool extends_previous = block.number > previous->number &&
                                      block.number - previous->number == 1 &&
                                      block.parent_hash == previous->hash;
        if (!extends_previous) {
            base_.logger->warn("Block discontinuity: previous={} hash={} current={} parent={}; "
                               "chain reconciliation is required",
                               previous->number, previous->hash, block.number, block.parent_hash);
        }
    }
    const auto& current = base_.latest_block.emplace(std::move(block));
    base_.logger->debug("Block number={} hash={} parent={}", current.number, current.hash,
                        current.parent_hash);
    if (account_address_ && !block_pending_) {
        block_pending_ = true;
        wakeup_.cancel();
    }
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
