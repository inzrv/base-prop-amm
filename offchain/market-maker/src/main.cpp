#include "config.hpp"
#include "network/http_rpc_client.hpp"
#include "network/ws_client.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>

#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>

namespace {

boost::asio::awaitable<void> print_rpc_response(market_maker::network::HttpRpcClient& client)
{
    auto response = co_await client.request(
        R"({"jsonrpc":"2.0","id":1,"method":"eth_blockNumber","params":[]})");
    std::cout << response << '\n';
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
        market_maker::network::HttpRpcClient rpc_client(market_maker::config::http_rpc_endpoint());
        int exit_code = EXIT_SUCCESS;
        const auto on_complete = [&exit_code, rpc_mode](std::exception_ptr error) {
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
            boost::asio::co_spawn(io, print_rpc_response(rpc_client), on_complete);
        } else {
            boost::asio::co_spawn(io, ws_client.run([](std::string message) {
                std::cout << message << '\n' << std::flush;
            }),
                                  on_complete);
        }
        io.run();
        return exit_code;
    } catch (const std::exception& exception) {
        std::cerr << "Startup failed: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
