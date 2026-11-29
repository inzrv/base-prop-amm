#include "config.hpp"
#include "network/http_client.hpp"
#include "network/ws_client.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>

#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

boost::asio::awaitable<void> print_websocket_messages(market_maker::network::WsClient& client)
{
    co_await client.connect();
    while (auto message = co_await client.receive()) {
        std::cout << message->payload << '\n' << std::flush;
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
        market_maker::network::WsClient ws_client(market_maker::config::websocket_endpoint());
        market_maker::network::HttpClient http_client(market_maker::config::http_endpoint());
        int exit_code = EXIT_SUCCESS;
        const auto on_complete = [&](std::exception_ptr error) {
            ws_client.close();
            http_client.close();
            if (error) {
                exit_code = EXIT_FAILURE;
                const char* client_name = rpc_mode ? "HTTP RPC" : "WebSocket";
                try {
                    std::rethrow_exception(error);
                } catch (const std::exception& exception) {
                    std::cerr << client_name << " client failed: " << exception.what() << '\n';
                } catch (...) {
                    std::cerr << client_name << " client failed with an unknown exception\n";
                }
            }
        };
        if (rpc_mode) {
            boost::asio::co_spawn(io, print_rpc_response(http_client), on_complete);
        } else {
            boost::asio::co_spawn(io, print_websocket_messages(ws_client), on_complete);
        }
        io.run();
        return exit_code;
    } catch (const std::exception& exception) {
        std::cerr << "Startup failed: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
