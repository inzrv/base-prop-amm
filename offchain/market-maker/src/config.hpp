#pragma once

#include "application.hpp"

#include <filesystem>

namespace market_maker::config {

ApplicationOptions load(const std::filesystem::path& path);

} // namespace market_maker::config
