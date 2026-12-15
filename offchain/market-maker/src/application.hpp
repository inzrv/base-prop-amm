#pragma once

#include "application_options.hpp"

#include "chains/base/base_gateway.hpp"
#include "evm/types.hpp"
#include "evm/transaction.hpp"
#include "exchanges/binance/binance_gateway.hpp"
#include "logging/logging.hpp"
#include "market_data/events.hpp"
#include "publication/types.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>

#include <exception>
#include <memory>
#include <optional>

namespace market_maker {

class Application {
public:
    Application(ApplicationOptions options, std::shared_ptr<spdlog::logger> logger);

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    Application(Application&&) = delete;
    Application& operator=(Application&&) = delete;

    // Run once on the calling thread, draining cancelled operations before return.
    // Keep the application alive until run() returns.
    int run();

    // May be called from another thread or before run(); cancellation is posted
    // to the application executor. Keep the application alive during this call.
    void stop();
    boost::asio::io_context::executor_type executor() noexcept;

    // Inspect only on the application executor or after run() returns.
    const std::optional<market_data::QuoteUpdate>& latest_quote() const noexcept;
    const std::optional<evm::BlockHeader>& latest_block() const noexcept;
    const std::optional<publication::PendingPublication>& pending_publication() const noexcept;

private:
    enum class State { created, running, stopping, finished };

    struct BinanceComponents {
        std::shared_ptr<spdlog::logger> logger;
        exchanges::binance::BinanceGateway gateway;
        std::optional<market_data::QuoteUpdate> latest_quote;
    };

    struct BaseComponents {
        std::shared_ptr<spdlog::logger> logger;
        chains::base::BaseGateway gateway;
        std::optional<evm::BlockHeader> latest_block;
    };

    struct PublicationComponents {
        std::optional<evm::Address> account_address;
        std::optional<publication::Options> options;
        std::unique_ptr<evm::TransactionSigner> signer;
        bool verified = false;
        std::optional<std::uint64_t> last_confirmed_update;
        boost::asio::steady_timer wakeup;
        // Keep only the newest head not yet consumed by the publication coroutine.
        std::optional<evm::BlockHeader> next_block;
        // Retain submission history across feed loss and shutdown.
        std::optional<publication::PendingPublication> pending;
    };

    boost::asio::awaitable<void> run_binance_gateway();
    boost::asio::awaitable<void> run_base_gateway();
    boost::asio::awaitable<void> run_publication();
    boost::asio::awaitable<void> process_publication(evm::BlockHeader block,
                                                     std::optional<market_data::QuoteUpdate> quote);
    boost::asio::awaitable<void> verify_publisher(const publication::Options& options);
    boost::asio::awaitable<std::optional<std::uint64_t>>
    find_confirmed_update(const evm::BlockHeader& block,
                          const publication::PendingPublication& pending);
    boost::asio::awaitable<void> publish_price(evm::BlockHeader block, evm::Nonce block_nonce,
                                               const publication::Options& options);
    boost::asio::awaitable<void> submit_price(const publication::Options& options,
                                              evm::BlockNumber block, evm::Nonce nonce,
                                              publication::Fees fees,
                                              market_data::QuoteUpdate quote);
    void on_market_event(market_data::MarketDataEvent event);
    void on_base_event(chains::base::BaseEvent event);
    void process_quote(market_data::QuoteUpdate quote);
    void process_block(evm::BlockHeader block);
    void request_stop();
    void on_complete(std::exception_ptr error);
    bool is_expected_cancellation(const std::exception_ptr& error) const;
    int report_result();

    // The context outlives every component and outstanding handler it owns.
    boost::asio::io_context io_;
    boost::asio::signal_set signals_;
    std::shared_ptr<spdlog::logger> logger_;
    BinanceComponents binance_;
    BaseComponents base_;
    PublicationComponents publication_;
    State state_ = State::created;
    std::exception_ptr failure_;
};

} // namespace market_maker
