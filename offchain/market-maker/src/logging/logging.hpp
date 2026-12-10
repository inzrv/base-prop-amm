#pragma once

#include "options.hpp"

#include <spdlog/logger.h>

#include <memory>
#include <string>
#include <string_view>

namespace market_maker::logging {

spdlog::level::level_enum parse_level(std::string_view value);

// Creates a synchronous logger without registering it globally. Cloned component
// loggers share its sinks. Relative file paths use the process working directory.
std::shared_ptr<spdlog::logger> create(const Options& options, std::string name = "application");

} // namespace market_maker::logging
