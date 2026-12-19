#include "price_feed.hpp"
#include "evm/encoding.hpp"
#include "evm/transaction.hpp"

#include <boost/multiprecision/cpp_int.hpp>

#include <algorithm>
#include <charconv>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace market_maker::publication {
namespace {

using boost::multiprecision::cpp_int;

struct Decimal {
    cpp_int value;
    std::size_t scale = 0;
};

Decimal decimal(std::string_view text, std::string_view field)
{
    // A bounded input also bounds the cost of arbitrary precision arithmetic.
    if (text.empty() || text.size() > 160) {
        throw std::invalid_argument(std::string(field) +
                                    " must contain between 1 and 160 characters");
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
            throw std::invalid_argument(std::string(field) + " must be an unsigned decimal");
        }
        result.value *= 10;
        result.value += digit - '0';
        result.scale += fraction ? 1 : 0;
    }
    if (result.value == 0) {
        throw std::invalid_argument(std::string(field) + " must be positive");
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

struct Fraction {
    cpp_int numerator;
    cpp_int denominator;
};

Fraction scaled_midpoint(const market_data::QuoteUpdate& quote)
{
    auto bid = decimal(quote.bid_price, "Bid price");
    auto ask = decimal(quote.ask_price, "Ask price");
    const auto scale = std::max(bid.scale, ask.scale);
    bid.value *= power10(scale - bid.scale);
    ask.value *= power10(scale - ask.scale);
    if (bid.value > ask.value) {
        throw std::invalid_argument("Bid price exceeds ask price");
    }
    return {(bid.value + ask.value) * power10(8), 2 * power10(scale)};
}

// Return the checked volume in wei so encoding uses the same conversion as startup.
cpp_int validate_pool(const PoolOptions& pool)
{
    if (pool.spread_bps == 0 || pool.spread_bps > 10'000) {
        throw std::invalid_argument("publication.pool.spread_bps must be between 1 and 10000");
    }
    if (pool.ttl.count() <= 0 || pool.ttl > std::chrono::hours(24)) {
        throw std::invalid_argument("publication.pool.ttl_seconds must be between 1 and 86400");
    }
    auto volume = decimal(pool.max_volume_weth, "publication.pool.max_volume_weth");
    if (volume.scale > 18) {
        throw std::invalid_argument("publication.pool.max_volume_weth exceeds 18 decimal places");
    }
    volume.value *= power10(18 - volume.scale);
    if (volume.value >= (cpp_int(1) << 128)) {
        throw std::invalid_argument("publication.pool.max_volume_weth exceeds uint128 wei");
    }
    return volume.value;
}

std::string abi_word(const cpp_int& value)
{
    auto word = value.str(0, std::ios_base::hex);
    word.insert(0, 64 - word.size(), '0');
    return word;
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
    if (options.pool) {
        if (options.symbol != "ETHUSDC") {
            throw std::invalid_argument(
                "publication.symbol must be ETHUSDC for the WETH/USDC pool");
        }
        validate_pool(*options.pool);
    }
}

PriceUpdate prepare_price_update(const market_data::QuoteUpdate& quote)
{
    const auto mid = scaled_midpoint(quote);
    const cpp_int price = mid.numerator / mid.denominator;
    if (price <= 0 || price >= (cpp_int(1) << 256)) {
        throw std::invalid_argument("Scaled price is outside the positive uint256 range");
    }
    static const auto selector = evm::keccak256("updatePrice(uint256)").substr(0, 10);
    return {.scaled_price = price.str(), .calldata = selector + abi_word(price)};
}

std::uint64_t pool_quote_id(const evm::HexData& response)
{
    // quote() returns five ABI words, the first of which is the Binance update ID.
    constexpr std::size_t word_size = 64;
    if (!response.starts_with("0x") || response.size() != 2 + 5 * word_size) {
        throw std::runtime_error("Invalid FixedPricePool quote response");
    }
    const auto* begin = response.data() + 2;
    std::uint64_t id = 0;
    const auto [end, error] = std::from_chars(begin, begin + word_size, id, 16);
    if (error != std::errc{} || end != begin + word_size) {
        throw std::runtime_error("Invalid FixedPricePool quote ID");
    }
    return id;
}

std::optional<std::uint64_t> pool_deadline(std::uint64_t block_timestamp, std::chrono::seconds ttl,
                                           std::chrono::steady_clock::duration age)
{
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(age);
    if (age < std::chrono::steady_clock::duration::zero() || elapsed >= ttl) {
        return std::nullopt;
    }
    const auto remaining = static_cast<std::uint64_t>((ttl - elapsed).count());
    if (block_timestamp > std::numeric_limits<std::uint64_t>::max() - remaining) {
        throw std::overflow_error("Pool quote deadline overflow");
    }
    return block_timestamp + remaining;
}

PoolUpdate prepare_pool_update(const market_data::QuoteUpdate& quote, const PoolOptions& options,
                               std::uint64_t valid_until)
{
    if (quote.symbol != "ETHUSDC" || quote.update_id == 0 || valid_until == 0) {
        throw std::invalid_argument("Expected an ETHUSDC quote with a positive ID and expiry");
    }
    const auto volume = validate_pool(options);
    const auto mid = scaled_midpoint(quote);
    // Divide the full spread by two without truncating odd basis points.
    constexpr std::uint64_t divisor = 2 * 10'000;
    const cpp_int denominator = mid.denominator * divisor;
    const cpp_int bid = mid.numerator * (divisor - options.spread_bps) / denominator;
    const cpp_int ask =
        (mid.numerator * (divisor + options.spread_bps) + denominator - 1) / denominator;
    if (bid <= 0 || ask > std::numeric_limits<std::uint64_t>::max()) {
        throw std::invalid_argument("Scaled pool prices must fit in positive uint64 values");
    }
    static const auto selector =
        evm::keccak256("updateQuote(uint64,uint64,uint64,uint128,uint64)").substr(0, 10);
    return {.scaled_bid = bid.str(),
            .scaled_ask = ask.str(),
            .calldata = selector + abi_word(quote.update_id) + abi_word(bid) + abi_word(ask) +
                        abi_word(volume) + abi_word(valid_until)};
}

} // namespace market_maker::publication
