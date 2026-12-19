#include "application.hpp"
#include "evm/encoding.hpp"
#include "gateways/events.hpp"
#include "publication/price_feed.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <csignal>
#include <cstdlib>
#include <ranges>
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
      publication_{
          .account_address = std::move(options.base_account_address),
          .options = std::move(options.publication),
          .signer = nullptr,
          .last_processed_update = std::nullopt,
          .wakeup = asio::steady_timer(io_, asio::steady_timer::time_point::max()),
          .next_block = std::nullopt,
          .pending = std::nullopt,
      }
{
    if (publication_.options) {
        publication::validate_options(*publication_.options);
        const auto* key = std::getenv(publication_.options->private_key_env.c_str());
        if (key == nullptr || *key == '\0') {
            throw std::invalid_argument(
                "Publication private key environment variable is not set: " +
                publication_.options->private_key_env);
        }
        publication_.signer = std::make_unique<evm::TransactionSigner>(key);
        const auto& address = publication_.signer->address();
        if (publication_.account_address &&
            evm::normalize_address(*publication_.account_address) != address) {
            throw std::invalid_argument(
                "base.account_address does not match the publication signer");
        }
        publication_.account_address = address;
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

const std::optional<publication::PendingPublication>&
Application::pending_publication() const noexcept
{
    return publication_.pending;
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
    publication_.next_block.reset();
    publication_.wakeup.cancel();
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
        asio::co_spawn(io_, run_publication(),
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

asio::awaitable<void> Application::run_publication()
{
    while (state_ == State::running) {
        if (!publication_.next_block.has_value()) {
            boost::system::error_code error;
            co_await publication_.wakeup.async_wait(
                asio::redirect_error(asio::use_awaitable, error));
            if (error && error != asio::error::operation_aborted) {
                throw boost::system::system_error(error);
            }
            continue;
        }

        // Consume before awaiting: heads received during processing remain queued.
        // Coroutine parameters own their snapshots while feed state can change.
        auto block = std::move(publication_.next_block.value());
        publication_.next_block.reset();
        co_await process_publication(std::move(block), binance_.latest_quote);
    }
}

asio::awaitable<void> Application::process_publication(evm::BlockHeader block,
                                                       std::optional<QuoteUpdate> quote)
{
    if (publication_.account_address.has_value()) {
        if (!base_.gateway.is_connected()) {
            co_await base_.gateway.connect();
        }
        if (state_ != State::running) {
            co_return;
        }
        const auto nonce = co_await base_.gateway.get_transaction_count(
            *publication_.account_address, evm::format_quantity_u64(block.number));
        if (state_ != State::running) {
            co_return;
        }
        logger_->debug("Account nonce: block={} hash={} address={} nonce={}", block.number,
                       block.hash, *publication_.account_address, nonce);
        if (publication_.options) {
            co_await publish_price(std::move(block), nonce, *publication_.options);
            co_return;
        }
    }

    if (!quote.has_value()) {
        logger_->debug("Publication skipped: block={} hash={} reason=no quote", block.number,
                       block.hash);
        co_return;
    }

    logger_->debug("Publication deferred: block={} hash={} symbol={} update={} "
                   "reason=publication is disabled",
                   block.number, block.hash, quote->symbol, quote->update_id);
    co_return;
}

asio::awaitable<void> Application::verify_publisher(const publication::Options& options)
{
    const auto chain_id = co_await base_.gateway.chain_id();
    if (state_ != State::running) {
        co_return;
    }
    if (chain_id != options.chain_id) {
        throw std::runtime_error("Publication chain ID does not match the RPC node");
    }
    auto publisher = co_await base_.gateway.call(
        {options.contract_address, evm::keccak256("publisher()").substr(0, 10)});
    if (state_ != State::running) {
        co_return;
    }
    if (publisher != "0x" + std::string(24, '0') + publication_.signer->address().substr(2)) {
        throw std::runtime_error("Contract publisher does not match the transaction signer");
    }
    auto decimals = co_await base_.gateway.call(
        {options.contract_address, evm::keccak256("DECIMALS()").substr(0, 10)});
    if (state_ != State::running) {
        co_return;
    }
    if (decimals != "0x" + std::string(63, '0') + "8") {
        throw std::runtime_error("Publication contract must use 8 decimals");
    }
    if (options.pool) {
        const auto current = co_await base_.gateway.call(
            {options.contract_address, evm::keccak256("quote()").substr(0, 10)});
        if (state_ != State::running) {
            co_return;
        }
        // A restart must not replenish the volume of an already published quote.
        publication_.last_processed_update = publication::pool_quote_id(current);
    }
    publication_.verified = true;
    logger_->info("Publisher ready: chain={} contract={} address={} symbol={}", chain_id,
                  options.contract_address, publication_.signer->address(), options.symbol);
}

asio::awaitable<std::optional<std::uint64_t>>
Application::find_mined_update(const evm::BlockHeader& block,
                               const publication::PendingPublication& pending)
{
    // An earlier attempt can win the race even after a replacement was accepted.
    for (const auto& attempt : std::views::reverse(pending.attempts)) {
        const auto receipt =
            co_await base_.gateway.get_transaction_receipt(attempt.transaction_hash);
        if (state_ != State::running) {
            co_return std::nullopt;
        }
        if (!receipt) {
            continue;
        }
        if (receipt->block_number > block.number) {
            co_return std::nullopt;
        }
        if (receipt->block_number == block.number && receipt->block_hash != block.hash) {
            throw std::runtime_error("Publication receipt disagrees with the observed block");
        }
        if (!receipt->succeeded) {
            // The receipt can arrive after its head, or the loop may have skipped that head.
            // Only the inclusion block can establish that the deadline had already passed.
            if (attempt.valid_until && block.timestamp >= *attempt.valid_until) {
                auto included_at = block.timestamp;
                if (receipt->block_number != block.number) {
                    included_at = co_await base_.gateway.block_timestamp(receipt->block_hash);
                    if (state_ != State::running) {
                        co_return std::nullopt;
                    }
                }
                if (included_at >= *attempt.valid_until) {
                    logger_->warn(
                        "Publication reverted after expiry: block={} nonce={} tx={} update={}",
                        receipt->block_number, pending.nonce, attempt.transaction_hash,
                        attempt.source_quote.update_id);
                    co_return attempt.source_quote.update_id;
                }
            }
            if (attempt.valid_until) {
                throw std::runtime_error("FixedPricePool transaction reverted: " +
                                         attempt.transaction_hash);
            }
            throw std::runtime_error("PriceFeed transaction reverted: " + attempt.transaction_hash);
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - attempt.submission_started_at);
        logger_->info("Publication included: block={} nonce={} tx={} update={} elapsed_ms={}",
                      receipt->block_number, pending.nonce, attempt.transaction_hash,
                      attempt.source_quote.update_id, elapsed.count());
        co_return attempt.source_quote.update_id;
    }
    // The account nonce advanced but receipt indexing may lag behind the head.
    logger_->warn("Publication awaiting receipt: block={} nonce={}", block.number, pending.nonce);
    co_return std::nullopt;
}

asio::awaitable<void> Application::publish_price(evm::BlockHeader block, evm::Nonce block_nonce,
                                                 const publication::Options& options)
{
    if (!publication_.verified) {
        co_await verify_publisher(options);
    }
    if (state_ != State::running) {
        co_return;
    }

    // The nonce at this exact head tells us whether any attempt could be included.
    // Reconcile even without a quote, before allowing a new nonce.
    const auto& pending = publication_.pending;
    if (pending && block_nonce > pending->nonce) {
        const auto mined = co_await find_mined_update(block, *pending);
        if (!mined) {
            co_return;
        }
        publication_.last_processed_update = mined;
        publication_.pending.reset();
    }

    auto nonce = block_nonce;
    if (pending) {
        const auto& last = pending->attempts.back();
        logger_->debug("Publication pending: block={} nonce={} tx={}", block.number, pending->nonce,
                       last.transaction_hash);
        if (block_nonce != pending->nonce || block.number <= last.submitted_at_block) {
            co_return;
        }
    } else {
        nonce = co_await base_.gateway.get_transaction_count(publication_.signer->address());
    }
    if (state_ != State::running || !base_.latest_block || base_.latest_block->hash != block.hash ||
        !binance_.latest_quote) {
        co_return;
    }
    // Take the quote after all RPC waits; an update or disconnect can happen in any of them.
    const auto& quote = *binance_.latest_quote;
    if (quote.symbol != options.symbol) {
        throw std::runtime_error("Quote symbol does not match publication.symbol");
    }
    if (publication_.last_processed_update &&
        quote.update_id <= *publication_.last_processed_update) {
        logger_->debug("Publication skipped: block={} reason=quote already {}", block.number,
                       options.pool ? "processed" : "published");
        co_return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - quote.received_at > options.max_quote_age) {
        logger_->debug("Publication skipped: block={} reason=stale quote", block.number);
        co_return;
    }
    publication::Fees fees{options.max_fee_per_gas, options.max_priority_fee_per_gas};
    if (pending) {
        const auto& last = pending->attempts.back();
        if (quote.update_id <= last.source_quote.update_id) {
            co_return;
        }
        const auto replacements = pending->attempts.size() - 1;
        if (replacements >= options.max_replacements) {
            logger_->debug("Replacement skipped: nonce={} reason=replacement limit", nonce);
            co_return;
        }
        const auto next =
            publication::replacement_fees(last.fees, options.replacement_fee_cap_per_gas);
        if (!next) {
            logger_->debug("Replacement skipped: nonce={} reason=fee cap", nonce);
            co_return;
        }
        fees = *next;
    }
    co_await submit_price(options, std::move(block), nonce, fees, quote);
}

asio::awaitable<void> Application::submit_price(const publication::Options& options,
                                                evm::BlockHeader block, evm::Nonce nonce,
                                                publication::Fees fees, QuoteUpdate quote)
{
    evm::HexData calldata;
    std::string price_fields;
    std::optional<std::uint64_t> valid_until;
    if (options.pool) {
        valid_until =
            publication::pool_deadline(block.timestamp, options.pool->ttl,
                                       std::chrono::steady_clock::now() - quote.received_at);
        if (!valid_until) {
            logger_->debug("Publication skipped: block={} reason=quote expired", block.number);
            co_return;
        }
        auto update = publication::prepare_pool_update(quote, *options.pool, *valid_until);
        price_fields = "bid=" + update.scaled_bid + " ask=" + update.scaled_ask +
                       " valid_until=" + std::to_string(*valid_until);
        calldata = std::move(update.calldata);
    } else {
        auto update = publication::prepare_price_update(quote);
        price_fields = "price=" + update.scaled_price;
        calldata = std::move(update.calldata);
    }
    auto signed_transaction = publication_.signer->sign({
        .chain_id = options.chain_id,
        .nonce = nonce,
        .max_priority_fee_per_gas = fees.max_priority_fee_per_gas,
        .max_fee_per_gas = fees.max_fee_per_gas,
        .gas_limit = options.gas_limit,
        .call = {options.contract_address, std::move(calldata)},
    });
    const bool replacing = publication_.pending.has_value();
    if (!replacing) {
        publication_.pending = publication::PendingPublication{nonce, {}};
    }
    auto& attempts = publication_.pending.value().attempts;
    attempts.push_back({.transaction_hash = std::move(signed_transaction.hash),
                        .signed_transaction = std::move(signed_transaction.raw),
                        .source_quote = std::move(quote),
                        .fees = fees,
                        .submitted_at_block = block.number,
                        .valid_until = valid_until,
                        .submission_started_at = std::chrono::steady_clock::now()});
    const auto& attempt = attempts.back();
    const auto age = std::chrono::duration_cast<std::chrono::microseconds>(
        attempt.submission_started_at - attempt.source_quote.received_at);
    logger_->info("Publication submitting: block={} nonce={} tx={} update={} {} quote_age_us={} "
                  "attempt={} max_fee_per_gas={} max_priority_fee_per_gas={}",
                  block.number, nonce, attempt.transaction_hash, attempt.source_quote.update_id,
                  price_fields, age.count(), attempts.size(), fees.max_fee_per_gas,
                  fees.max_priority_fee_per_gas);
    try {
        const auto hash = co_await base_.gateway.send_raw_transaction(attempt.signed_transaction);
        if (hash != attempt.transaction_hash) {
            throw std::runtime_error("Submission returned an unexpected transaction hash");
        }
        logger_->info("Publication accepted: nonce={} tx={}", nonce, hash);
    } catch (const chains::base::RpcError& error) {
        if (!replacing || (!error.message().starts_with("nonce too low") &&
                           !error.message().starts_with("replacement transaction underpriced"))) {
            throw;
        }
        // A previous attempt can still be in the pool or already included.
        logger_->warn("Replacement rejected: nonce={} tx={} error={}", nonce,
                      attempt.transaction_hash, error.what());
    } catch (const boost::system::system_error& error) {
        if (state_ == State::running) {
            // Acceptance is unknown. Keep every hash and reconcile on the next head.
            logger_->warn("Publication submission uncertain: nonce={} tx={} error={}", nonce,
                          attempt.transaction_hash, error.what());
        }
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
    const auto& connection = std::get<ConnectionEvent>(event);
    if (connection.state != GatewayState::connected) {
        base_.latest_block.reset();
        publication_.next_block.reset();
    }
    log_connection(*base_.logger, connection);
}

void Application::process_block(evm::BlockHeader block)
{
    if (state_ != State::running) {
        return;
    }
    bool duplicate = false;
    if (const auto& previous = base_.latest_block; previous.has_value()) {
        duplicate = block.number == previous->number && block.hash == previous->hash;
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
    base_.logger->debug("Block number={} hash={} parent={}", current.number, current.hash,
                        current.parent_hash);
    if (!duplicate) {
        publication_.next_block = current;
        publication_.wakeup.cancel();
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
