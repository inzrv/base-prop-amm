#pragma once

#include "application_options.hpp"

#include <filesystem>

namespace market_maker::config {

ApplicationOptions load(const std::filesystem::path& path);

} // namespace market_maker::config
