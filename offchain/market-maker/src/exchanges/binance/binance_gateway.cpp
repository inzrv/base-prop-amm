#include "binance_gateway.hpp"
#include "detail/messages.hpp"

#include <exception>
#include <stdexcept>
#include <utility>
#include <variant>

namespace market_maker::exchanges::binance {

BinanceGateway::BinanceGateway(network::Endpoint endpoint, EventHandler on_event,
                               BinanceGatewayOptions options)
    : on_event_(std::move(on_event)),
      feed_(std::move(endpoint), options.ws_options, options.reconnect)
{
    if (!on_event_) {
        throw std::invalid_argument("Binance gateway event handler must be set");
    }
}

boost::asio::awaitable<void> BinanceGateway::run() &
{
    return feed_.run(
        std::ref(on_event_),
        [this](std::string_view payload) -> std::optional<gateways::detail::Disconnection> {
            detail::ParsedMessage parsed;
            try {
                parsed = detail::parse_message(payload);
            } catch (const std::runtime_error& error) {
                return gateways::detail::protocol_failure(error, std::current_exception());
            }
            if (std::holds_alternative<detail::ServerShutdown>(parsed)) {
                gateways::detail::Disconnection closed;
                closed.event.message = "Binance server shutdown";
                return closed;
            }
            on_event_(std::get<market_data::QuoteUpdate>(std::move(parsed)));
            return std::nullopt;
        });
}

void BinanceGateway::stop()
{
    feed_.stop();
}

bool BinanceGateway::is_running() const noexcept
{
    return feed_.is_running();
}

} // namespace market_maker::exchanges::binance
