#include "application.hpp"
#include "config.hpp"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string_view>
#include <utility>

namespace {

void report_failure(const std::shared_ptr<spdlog::logger>& logger, const char* message) noexcept
{
    if (!logger) {
        std::fprintf(stderr, "Startup failed: %s\n", message);
        return;
    }
    try {
        logger->error("Application failed: {}", message);
        logger->flush();
    } catch (...) {
        std::fprintf(stderr, "Application failed: %s\n", message);
    }
}

} // namespace

int main(int argc, char* argv[])
{
    const bool custom_config = argc == 3 && std::string_view(argv[1]) == "--config";
    if (argc != 1 && !custom_config) {
        std::fputs("Usage: market-maker [--config <path>]\n", stderr);
        return EXIT_FAILURE;
    }

    std::shared_ptr<spdlog::logger> logger;
    try {
        const auto* path = custom_config ? argv[2] : "offchain/market-maker/config.json";
        auto options = market_maker::config::load(path);
        logger = market_maker::logging::create(options.logging);
        market_maker::Application application(std::move(options), logger);
        return application.run();
    } catch (const std::exception& exception) {
        report_failure(logger, exception.what());
        return EXIT_FAILURE;
    } catch (...) {
        report_failure(logger, "Unknown exception");
        return EXIT_FAILURE;
    }
}
