#pragma once

#include "ws_failure.hpp"
#include "gateways/reconnect.hpp"
#include "network/ws_client.hpp"

#include <boost/asio/steady_timer.hpp>

#include <functional>
#include <optional>
#include <string_view>

namespace market_maker::gateways::detail {

// One text WebSocket with a synchronous consumer and an optional subscription step.
class WsFeed {
public:
    using StateHandler = std::function<void(ConnectionEvent)>;
    // Return a reason to end the session. Exceptions from the consumer propagate.
    using MessageHandler = std::function<std::optional<Disconnection>(std::string_view)>;
    // False means the peer closed before acknowledging the subscription.
    using Subscribe = std::function<boost::asio::awaitable<bool>(network::WsClient&)>;

    WsFeed(network::Endpoint endpoint, network::WsClientOptions options,
           ReconnectOptions reconnect);
    boost::asio::awaitable<void> run(StateHandler on_state, MessageHandler on_message,
                                     Subscribe subscribe = {}) &;
    void stop();
    bool is_running() const noexcept;

private:
    enum class State { idle, running, stopping };

    void reset();
    network::WsClient ws_;
    ReconnectOptions reconnect_;
    std::optional<boost::asio::steady_timer> retry_timer_;
    State state_ = State::idle;
};

} // namespace market_maker::gateways::detail
