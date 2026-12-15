#include "price_feed.hpp"
#include "options.hpp"
#include "evm/encoding.hpp"
#include "evm/transaction.hpp"

#include <boost/multiprecision/cpp_int.hpp>

#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace market_maker::publication {
namespace {

using boost::multiprecision::cpp_int;

struct Decimal {
    cpp_int value;
    std::size_t scale = 0;
};

Decimal decimal(std::string_view text)
{
    // A bounded input also bounds the cost of arbitrary precision arithmetic.
    if (text.empty() || text.size() > 160) {
        throw std::invalid_argument("Price must contain between 1 and 160 characters");
    }
    Decimal result;
    bool fraction = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char digit = text[i];
        if (digit == '.' && !fraction && i > 0 && i + 1 < text.size()) {
            fraction = true;
            continue;
        }
        if (digit < '0' || digit > '9') {
            throw std::invalid_argument("Price must be an unsigned decimal");
        }
        result.value *= 10;
        result.value += digit - '0';
        result.scale += fraction ? 1 : 0;
    }
    if (result.value == 0) {
        throw std::invalid_argument("Price must be positive");
    }
    return result;
}

cpp_int power10(std::size_t exponent)
{
    cpp_int value = 1;
    while (exponent-- > 0) {
        value *= 10;
    }
    return value;
}

} // namespace

void validate_options(const Options& options)
{
    evm::validate_address(options.contract_address);
    if (options.chain_id == 0 || options.gas_limit == 0 || options.max_fee_per_gas == 0 ||
        options.max_priority_fee_per_gas == 0 ||
        options.max_priority_fee_per_gas > options.max_fee_per_gas ||
        options.max_fee_per_gas > options.replacement_fee_cap_per_gas ||
        options.max_quote_age.count() <= 0 || options.symbol.empty() ||
        options.private_key_env.empty() ||
        options.private_key_env.find('\0') != std::string::npos ||
        options.private_key_env.find('=') != std::string::npos) {
        throw std::invalid_argument("Invalid publication options");
    }
}

PriceUpdate prepare_price_update(const market_data::QuoteUpdate& quote)
{
    auto bid = decimal(quote.bid_price);
    auto ask = decimal(quote.ask_price);
    const auto scale = std::max(bid.scale, ask.scale);
    bid.value *= power10(scale - bid.scale);
    ask.value *= power10(scale - ask.scale);
    if (bid.value > ask.value) {
        throw std::invalid_argument("Bid price exceeds ask price");
    }
    const cpp_int price = (bid.value + ask.value) * power10(8) / (2 * power10(scale));
    if (price <= 0 || price >= (cpp_int(1) << 256)) {
        throw std::invalid_argument("Scaled price is outside the positive uint256 range");
    }
    auto word = price.str(0, std::ios_base::hex);
    word.insert(0, 64 - word.size(), '0');
    static const auto selector = evm::keccak256("updatePrice(uint256)").substr(0, 10);
    return {.scaled_price = price.str(), .calldata = selector + word};
}

} // namespace market_maker::publication
