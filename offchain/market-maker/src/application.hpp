#pragma once

#include "chains/base/base_gateway.hpp"
#include "exchanges/binance/binance_gateway.hpp"
#include "logging/logging.hpp"
#include "market_data/events.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>

#include <exception>
#include <memory>
#include <optional>

namespace market_maker {

struct ApplicationOptions {
    network::WsEndpoint binance_endpoint;
    exchanges::binance::BinanceGatewayOptions binance_options;
    network::HttpEndpoint base_endpoint;
    network::HttpClientOptions base_options;
    logging::Options logging;
};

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
    };

    boost::asio::awaitable<void> run_binance_gateway();
    void on_market_event(market_data::MarketDataEvent event);
    void process_quote(market_data::QuoteUpdate quote);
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
    State state_ = State::created;
    std::exception_ptr failure_;
};

} // namespace market_maker
