#include "logging.hpp"

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <array>
#include <stdexcept>
#include <utility>
#include <vector>

namespace market_maker::logging {

spdlog::level::level_enum parse_level(std::string_view value)
{
    constexpr std::array levels{
        std::pair{"trace", spdlog::level::trace}, std::pair{"debug", spdlog::level::debug},
        std::pair{"info", spdlog::level::info},   std::pair{"warn", spdlog::level::warn},
        std::pair{"error", spdlog::level::err},   std::pair{"critical", spdlog::level::critical},
        std::pair{"off", spdlog::level::off}};
    for (const auto& [name, level] : levels) {
        if (value == name) {
            return level;
        }
    }
    throw std::invalid_argument("Unknown logging level '" + std::string(value) + "'");
}

std::shared_ptr<spdlog::logger> create(const Options& options, std::string name)
{
    if (options.level < spdlog::level::trace || options.level > spdlog::level::off) {
        throw std::invalid_argument("Invalid logging level");
    }
    if (!options.console && !options.file) {
        throw std::invalid_argument("Logging requires at least one destination");
    }
    if (options.max_file_size_bytes == 0) {
        throw std::invalid_argument("Logging max_file_size_bytes must be positive");
    }
    if (options.max_files == 0 || options.max_files > max_archives) {
        throw std::invalid_argument("Logging max_files must be between 1 and 200000");
    }
    if (options.file && (options.file->empty() ||
                         options.file->native().find(std::filesystem::path::value_type{}) !=
                             std::filesystem::path::string_type::npos)) {
        throw std::invalid_argument("Logging file must be a nonempty path without NUL characters");
    }

    std::vector<spdlog::sink_ptr> sinks;
    if (options.console) {
        sinks.push_back(std::make_shared<spdlog::sinks::stderr_sink_mt>());
    }
    if (options.file) {
        sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            options.file->string(), options.max_file_size_bytes, options.max_files));
    }
    auto logger = std::make_shared<spdlog::logger>(std::move(name), sinks.begin(), sinks.end());
    logger->set_pattern("%Y-%m-%dT%H:%M:%S.%eZ [%l] [%n] %v", spdlog::pattern_time_type::utc);
    logger->set_level(options.level);
    logger->flush_on(spdlog::level::info);
    return logger;
}

} // namespace market_maker::logging
