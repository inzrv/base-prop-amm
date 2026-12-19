#pragma once

#include <boost/multiprecision/cpp_int.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace market_maker::evm {

// Arithmetic outside [0, 2^256 - 1] throws instead of wrapping.
using Uint256 = boost::multiprecision::checked_uint256_t;

// Convert unsigned decimal text to token base units without rounding.
Uint256 parse_units(std::string_view text, std::uint8_t decimals);
std::string format_units(const Uint256& amount, std::uint8_t decimals);

} // namespace market_maker::evm
