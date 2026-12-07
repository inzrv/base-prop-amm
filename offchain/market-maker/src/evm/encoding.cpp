#include "encoding.hpp"

#include <array>
#include <charconv>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace market_maker::evm {
namespace {

void validate_hex_data(std::string_view value)
{
    if (!value.starts_with("0x") || value.size() % 2 != 0 ||
        value.find_first_not_of("0123456789abcdefABCDEF", 2) != std::string_view::npos) {
        throw std::runtime_error("EVM data must contain 0x-prefixed hexadecimal bytes");
    }
}

std::string lowercase_hex(std::string value)
{
    for (std::size_t index = 2; index < value.size(); ++index) {
        auto& ch = value[index];
        if (ch >= 'A' && ch <= 'F') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return value;
}

} // namespace

std::uint64_t parse_quantity_u64(std::string_view value)
{
    if (!value.starts_with("0x") || value.size() < 3 || (value.size() > 3 && value[2] == '0')) {
        throw std::runtime_error("EVM quantity must be canonical 0x-prefixed hexadecimal");
    }
    std::uint64_t result = 0;
    const auto end = value.data() + value.size();
    const auto [position, error] = std::from_chars(value.data() + 2, end, result, 16);
    if (error != std::errc{} || position != end) {
        throw std::runtime_error("EVM quantity must fit an unsigned 64-bit hexadecimal value");
    }
    return result;
}

std::string format_quantity_u64(std::uint64_t value)
{
    std::array<char, 18> buffer{'0', 'x'};
    const auto [end, error] =
        std::to_chars(buffer.data() + 2, buffer.data() + buffer.size(), value, 16);
    if (error != std::errc{}) {
        throw std::runtime_error("Cannot encode EVM quantity");
    }
    return {buffer.data(), end};
}

HexData normalize_hex_data(std::string value)
{
    validate_hex_data(value);
    return lowercase_hex(std::move(value));
}

void validate_address(std::string_view value)
{
    if (value.size() != 42) {
        throw std::runtime_error("EVM address must contain 20 hexadecimal bytes");
    }
    validate_hex_data(value);
}

Address normalize_address(std::string value)
{
    validate_address(value);
    return lowercase_hex(std::move(value));
}

void validate_hash(std::string_view value)
{
    if (value.size() != 66) {
        throw std::runtime_error("EVM hash must contain 32 hexadecimal bytes");
    }
    validate_hex_data(value);
}

Hash normalize_hash(std::string value)
{
    validate_hash(value);
    return lowercase_hex(std::move(value));
}

void validate_block_parameter(std::string_view value)
{
    if (value != "latest" && value != "pending" && value != "earliest" && value != "safe" &&
        value != "finalized") {
        (void)parse_quantity_u64(value);
    }
}

} // namespace market_maker::evm
