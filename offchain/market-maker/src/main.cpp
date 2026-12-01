#include "config.hpp"
#include "exchanges/binance/binance_gateway.hpp"
#include "market_data/events.hpp"
#include "network/http_client.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>

#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace {

const char* state_name(market_maker::market_data::GatewayState state)
{
    using market_maker::market_data::GatewayState;
    switch (state) {
    case GatewayState::connecting:
        return "connecting";
    case GatewayState::connected:
        return "connected";
    case GatewayState::disconnected:
        return "disconnected";
    case GatewayState::stopped:
        return "stopped";
    }
    return "unknown";
}

void print_market_event(market_maker::market_data::MarketDataEvent event)
{
    using market_maker::market_data::ConnectionEvent;
    using market_maker::market_data::QuoteUpdate;
    if (const auto* quote = std::get_if<QuoteUpdate>(&event)) {
        std::cout << quote->symbol << " bid=" << quote->bid_price << " qty=" << quote->bid_quantity
                  << " ask=" << quote->ask_price << " qty=" << quote->ask_quantity
                  << " update=" << quote->update_id << '\n'
                  << std::flush;
    } else {
        const auto& connection = std::get<ConnectionEvent>(event);
        std::cerr << "Binance " << state_name(connection.state);
        if (!connection.message.empty()) {
            std::cerr << ": " << connection.message;
        }
        std::cerr << '\n';
    }
}

boost::asio::awaitable<void> print_rpc_response(market_maker::network::HttpClient& client)
{
    co_await client.connect();
    market_maker::network::HttpRequest request;
    request.headers.set(boost::beast::http::field::content_type, "application/json");
    request.headers.set(boost::beast::http::field::accept, "application/json");
    request.body = R"({"jsonrpc":"2.0","id":1,"method":"eth_blockNumber","params":[]})";
    const auto response = co_await client.request(std::move(request));
    std::cout << response.body << '\n';
    if (response.status < 200 || response.status >= 300) {
        throw std::runtime_error("HTTP request failed with status " +
                                 std::to_string(response.status));
    }
}

} // namespace

int main(int argc, char* argv[])
{
    const bool rpc_mode = argc == 2 && std::string_view(argv[1]) == "--rpc";
    if (argc != 1 && !rpc_mode) {
        std::cerr << "Usage: market-maker [--rpc]\n";
        return EXIT_FAILURE;
    }

    try {
        boost::asio::io_context io;
        market_maker::exchanges::binance::BinanceGateway gateway(
            market_maker::config::binance_websocket_endpoint(), print_market_event);
        market_maker::network::HttpClient http_client(market_maker::config::http_endpoint());
        int exit_code = EXIT_SUCCESS;
        const auto on_complete = [&](std::exception_ptr error) {
            gateway.stop();
            http_client.close();
            if (error) {
                exit_code = EXIT_FAILURE;
                const char* client_name = rpc_mode ? "HTTP RPC client" : "Binance gateway";
                try {
                    std::rethrow_exception(error);
                } catch (const std::exception& exception) {
                    std::cerr << client_name << " failed: " << exception.what() << '\n';
                } catch (...) {
                    std::cerr << client_name << " failed with an unknown exception\n";
                }
            }
        };
        if (rpc_mode) {
            boost::asio::co_spawn(io, print_rpc_response(http_client), on_complete);
        } else {
            boost::asio::co_spawn(io, gateway.run(), on_complete);
        }
        io.run();
        return exit_code;
    } catch (const std::exception& exception) {
        std::cerr << "Startup failed: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
