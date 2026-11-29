#include "config.hpp"
#include "network/ws_client.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>

#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

int main()
{
    try {
        boost::asio::io_context io;
        market_maker::network::WsClient client(market_maker::config::websocket_endpoint());
        int exit_code = EXIT_SUCCESS;
        boost::asio::co_spawn(
            io, client.run([](std::string message) { std::cout << message << '\n'
                                                               << std::flush; }),
            [&exit_code](std::exception_ptr error) {
                if (error) {
                    exit_code = EXIT_FAILURE;
                    try {
                        std::rethrow_exception(error);
                    } catch (const std::exception& exception) {
                        std::cerr << "WebSocket client failed: " << exception.what() << '\n';
                    } catch (...) {
                        std::cerr << "WebSocket client failed with an unknown exception\n";
                    }
                }
            });
        io.run();
        return exit_code;
    } catch (const std::exception& exception) {
        std::cerr << "Startup failed: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
