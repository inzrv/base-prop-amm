#pragma once

#include <spdlog/logger.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace market_maker::logging {

struct Options {
    spdlog::level::level_enum level = spdlog::level::info;
    bool console = true;
    std::optional<std::filesystem::path> file;
    std::size_t max_file_size_bytes = std::size_t{10} * 1024 * 1024;
    std::size_t max_files = 3;
};

spdlog::level::level_enum parse_level(std::string_view value);

// Creates a synchronous logger without registering it globally. Cloned component
// loggers share its sinks. Relative file paths use the process working directory.
std::shared_ptr<spdlog::logger> create(const Options& options, std::string name = "application");

} // namespace market_maker::logging
