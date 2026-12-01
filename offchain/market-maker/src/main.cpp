#include "application.hpp"
#include "config.hpp"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <string_view>

int main(int argc, char* argv[])
{
    const bool custom_config = argc == 3 && std::string_view(argv[1]) == "--config";
    if (argc != 1 && !custom_config) {
        std::cerr << "Usage: market-maker [--config <path>]\n";
        return EXIT_FAILURE;
    }

    try {
        const auto* path = custom_config ? argv[2] : "offchain/market-maker/config.json";
        market_maker::Application application(market_maker::config::load(path));
        return application.run();
    } catch (const std::exception& exception) {
        std::cerr << "Application failed: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
