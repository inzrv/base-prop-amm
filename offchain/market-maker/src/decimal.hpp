#pragma once

#include <optional>
#include <string_view>

namespace market_maker {

// Non-owning view of an unsigned decimal. The feed can validate the original
// text without allocating a large integer until a quote is actually used.
struct DecimalView {
    std::string_view text;
    std::size_t scale;

    template <typename Integer> Integer unscaled() const
    {
        Integer result = 0;
        for (const char digit : text) {
            if (digit != '.') {
                result *= 10;
                result += static_cast<unsigned>(digit - '0');
            }
        }
        return result;
    }
};

inline std::optional<DecimalView> parse_decimal(std::string_view text)
{
    if (text.empty() || text.front() == '.' || text.back() == '.') {
        return std::nullopt;
    }
    const auto point = text.find_first_not_of("0123456789");
    if (point == text.npos) {
        return DecimalView{text, 0};
    }
    if (text[point] != '.' || text.find_first_not_of("0123456789", point + 1) != text.npos) {
        return std::nullopt;
    }
    return DecimalView{text, text.size() - point - 1};
}

} // namespace market_maker
