#pragma once

#include <spdlog/common.h>

#include <cstddef>
#include <filesystem>
#include <optional>

namespace market_maker::logging {

inline constexpr std::size_t max_archives = 200'000;

struct Options {
    spdlog::level::level_enum level = spdlog::level::info;
    bool console = true;
    std::optional<std::filesystem::path> file;
    std::size_t max_file_size_bytes = std::size_t{10} * 1024 * 1024;
    std::size_t max_files = 3;
};

} // namespace market_maker::logging
