#include "uint256.hpp"

#include <stdexcept>

namespace market_maker::evm {

Uint256 parse_units(std::string_view text, std::uint8_t decimals)
{
    const auto point = text.find('.');
    if (text.empty() || point == 0 || text.back() == '.') {
        throw std::invalid_argument("Expected an unsigned decimal amount");
    }
    const auto fraction = point == text.npos ? 0 : text.size() - point - 1;
    if (fraction > decimals) {
        throw std::invalid_argument("Too many fractional digits for token");
    }

    Uint256 value = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == point) {
            continue;
        }
        if (text[i] < '0' || text[i] > '9') {
            throw std::invalid_argument("Expected an unsigned decimal amount");
        }
        value *= 10;
        value += static_cast<unsigned>(text[i] - '0');
    }
    for (auto i = fraction; i < decimals; ++i) {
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
