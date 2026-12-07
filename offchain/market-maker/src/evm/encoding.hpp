#pragma once

#include "types.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace market_maker::evm {

// Quantities use 0x-prefixed hex without leading zeroes, except for zero itself (0x0).
// Invalid encodings and values outside uint64 throw std::runtime_error.
std::uint64_t parse_quantity_u64(std::string_view value);
std::string format_quantity_u64(std::uint64_t value);

// Byte strings require complete bytes and a lowercase 0x prefix. Hex digits may
// use either case; normalization returns lowercase. Empty data (0x) is valid.
// Invalid encodings throw std::runtime_error. Address/hash checks enforce 20/32 bytes.
HexData normalize_hex_data(std::string value);
Address normalize_address(std::string value);
Hash normalize_hash(std::string value);
void validate_address(std::string_view value);
void validate_hash(std::string_view value);

// Accept a standard block tag or a canonical uint64 block number.
void validate_block_parameter(std::string_view value);

} // namespace market_maker::evm
