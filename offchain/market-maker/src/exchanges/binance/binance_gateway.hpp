#pragma once

#include "market_data/events.hpp"
#include "network/ws_client.hpp"

#include <boost/asio/steady_timer.hpp>

#include <chrono>
#include <functional>
#include <optional>

namespace market_maker::exchanges::binance {

struct BinanceGatewayOptions {
    network::WsClientOptions ws_options;
    std::chrono::milliseconds reconnect_delay{1000};
    std::chrono::milliseconds max_reconnect_delay{30000};
};

class BinanceGateway {
public:
    using EventHandler = std::function<void(market_data::MarketDataEvent)>;

    // The endpoint selects a raw bookTicker stream through its /ws/... target.
    BinanceGateway(network::WsEndpoint endpoint, EventHandler on_event,
                   BinanceGatewayOptions options = {});

    BinanceGateway(const BinanceGateway&) = delete;
    BinanceGateway& operator=(const BinanceGateway&) = delete;
    BinanceGateway(BinanceGateway&&) = delete;
    BinanceGateway& operator=(BinanceGateway&&) = delete;

    // Use one I/O context/thread. Keep the gateway and callback dependencies
    // alive until run() completes, and keep the I/O context alive longer.
    // Callbacks run synchronously and may call stop(); avoid lengthy work.
    // Transport loss, including TLS truncation, reconnects with capped backoff.
    // Invalid or oversized messages, rejected WebSocket handshakes, TLS handshake
    // SSL errors, and callback exceptions terminate run().
    boost::asio::awaitable<void> run() &;

    // Cancel a connection/read or reconnect delay. run() then completes normally.
    // Restart by calling run() again after the previous invocation completes.
    void stop();
    bool is_running() const noexcept;

private:
    enum class State { idle, running, stopping };

    void emit_state(market_data::GatewayState state);
    void reset();

    BinanceGatewayOptions options_;
    EventHandler on_event_;
    network::WsClient ws_;
    std::optional<boost::asio::steady_timer> retry_timer_;
    State state_ = State::idle;
};

} // namespace market_maker::exchanges::binance
