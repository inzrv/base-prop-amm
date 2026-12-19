#include "uint256.hpp"
#include "decimal.hpp"

#include <stdexcept>

namespace market_maker::evm {

Uint256 parse_units(std::string_view text, std::uint8_t decimals)
{
    const auto amount = parse_decimal(text);
    if (!amount) {
        throw std::invalid_argument("Expected an unsigned decimal amount");
    }
    if (amount->scale > decimals) {
        throw std::invalid_argument("Too many fractional digits for token");
    }
    auto value = amount->unscaled<Uint256>();
    for (auto i = amount->scale; i < decimals; ++i) {
        value *= 10;
    }
    return value;
}

std::string format_units(const Uint256& amount, std::uint8_t decimals)
{
    std::string digits = amount.str();
    if (decimals == 0) {
        return digits;
    }
    if (digits.size() <= decimals) {
        digits.insert(0, decimals + 1 - digits.size(), '0');
    }
    digits.insert(digits.size() - decimals, 1, '.');
    digits.erase(digits.find_last_not_of('0') + 1);
    if (digits.back() == '.') {
        digits.pop_back();
    }
    return digits;
}

} // namespace market_maker::evm
