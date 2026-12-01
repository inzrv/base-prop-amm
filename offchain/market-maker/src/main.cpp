#include "application.hpp"
#include "config.hpp"

#include <cstdlib>
#include <exception>
#include <iostream>

int main(int argc, char*[])
{
    if (argc != 1) {
        std::cerr << "Usage: market-maker\n";
        return EXIT_FAILURE;
    }

    try {
        market_maker::Application application(market_maker::config::application_options());
        return application.run();
    } catch (const std::exception& exception) {
        std::cerr << "Application failed: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
