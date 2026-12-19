#include "publication/price_feed.hpp"
#include "publication/fees.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>

namespace {

using market_maker::publication::PoolOptions;
using market_maker::publication::prepare_pool_update;
using market_maker::publication::replacement_fees;

TEST(ReplacementFees, CompoundsBothFeesAndRoundsEachUpToTheNextWei)
{
    const auto first = replacement_fees({101, 1}, 124);
    if (!first) {
        FAIL() << "Expected replacement fees within the cap";
    }
    EXPECT_EQ(first->max_fee_per_gas, 112u);
    EXPECT_EQ(first->max_priority_fee_per_gas, 2u);
    const auto second = replacement_fees(*first, 124);
    if (!second) {
        FAIL() << "Expected replacement fees within the cap";
    }
    EXPECT_EQ(second->max_fee_per_gas, 124u);
    EXPECT_EQ(second->max_priority_fee_per_gas, 3u);
    EXPECT_FALSE(replacement_fees(*first, 123));
}

TEST(ReplacementFees, RefusesOverflowWithoutClampingOrWrapping)
{
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    constexpr auto largest = (maximum / 11) * 10 + (maximum % 11) * 10 / 11;
    const auto fees = replacement_fees({largest, largest}, maximum);
    if (!fees) {
        FAIL() << "Expected replacement fees within the cap";
    }
    EXPECT_EQ(fees->max_fee_per_gas, maximum);
    EXPECT_EQ(fees->max_priority_fee_per_gas, maximum);
    EXPECT_FALSE(replacement_fees({largest + 1, 1}, maximum));
    EXPECT_FALSE(replacement_fees({maximum, 1}, maximum));
}

market_maker::publication::PriceUpdate price(std::string bid, std::string ask)
{
    market_maker::market_data::QuoteUpdate quote;
    quote.bid_price = std::move(bid);
    quote.ask_price = std::move(ask);
    return market_maker::publication::prepare_price_update(quote);
}

TEST(PriceFeed, EncodesExactMidpointWithEightDecimals)
{
    const auto update = price("3456.123456789012345678", "3456.20000000");
    EXPECT_EQ(update.scaled_price, "345616172839");
    EXPECT_EQ(update.calldata,
              "0x8d6cc56d0000000000000000000000000000000000000000000000000000005078544727");
    EXPECT_EQ(price("0.000000019", "0.000000021").scaled_price, "2");
    EXPECT_EQ(price("1.00000000", "1.00000001").scaled_price, "100000000");
    EXPECT_EQ(price("0001.50", "2").scaled_price, "175000000");
}

TEST(PriceFeed, SupportsTheFullUint256PriceRange)
{
    const auto maximum =
        "1157920892373161954235709850086879078532699846656405640394575840079131.29639935";
    EXPECT_EQ(price(maximum, maximum).calldata, "0x8d6cc56d" + std::string(64, 'f'));
    const auto overflow =
        "1157920892373161954235709850086879078532699846656405640394575840079131.29639936";
    EXPECT_THROW(price(overflow, overflow), std::invalid_argument);
}

TEST(PriceFeed, RejectsInvalidCrossedAndUnrepresentablePrices)
{
    for (const auto* invalid : {"", "0", "-1", "+1", "1e3", ".5", "1.", "1.2.3", " 1"}) {
        EXPECT_THROW(price(invalid, "10"), std::invalid_argument) << invalid;
    }
    EXPECT_THROW(price("2", "1"), std::invalid_argument);
    EXPECT_THROW(price("0.000000001", "0.000000009"), std::invalid_argument);
    EXPECT_THROW(price(std::string(161, '1'), std::string(161, '1')), std::invalid_argument);
}

market_maker::market_data::QuoteUpdate pool_quote()
{
    market_maker::market_data::QuoteUpdate quote;
    quote.symbol = "ETHUSDC";
    quote.update_id = 42;
    quote.bid_price = "2999";
    quote.ask_price = "3001.00";
    return quote;
}

TEST(PoolQuote, ReadsLastIdWithoutRestoringConsumedVolume)
{
    using market_maker::publication::pool_quote_id;
    const auto tail = std::string(std::size_t{4} * 64, '0');
    EXPECT_EQ(pool_quote_id("0x" + std::string(64, '0') + tail), 0u);
    EXPECT_EQ(pool_quote_id("0x" + std::string(62, '0') + "2a" + tail), 42u);
    EXPECT_THROW(pool_quote_id("0x" + tail), std::runtime_error);
    EXPECT_THROW(pool_quote_id("0x" + std::string(64, 'f') + tail), std::runtime_error);
}

TEST(PoolQuote, UsesChainTimeAndDeductsWholeSecondsAlreadyElapsed)
{
    using namespace std::chrono_literals;
    using market_maker::publication::pool_deadline;
    EXPECT_EQ(pool_deadline(100, 10s, 0ms), 110u);
    EXPECT_EQ(pool_deadline(100, 10s, 2500ms), 108u);
    EXPECT_FALSE(pool_deadline(100, 10s, 10s));
    EXPECT_FALSE(pool_deadline(100, 10s, 11s));
    EXPECT_THROW(pool_deadline(std::numeric_limits<std::uint64_t>::max(), 1s, 0ms),
                 std::overflow_error);
}

TEST(PoolQuote, EncodesBothSidesVolumeAndAbsoluteExpiry)
{
    const PoolOptions pool{10, 1'000'000'000'000'000'000ULL, std::chrono::seconds{5}};
    const auto update = prepare_pool_update(pool_quote(), pool, 1'700'000'000);
    EXPECT_EQ(update.scaled_bid, "299850000000");
    EXPECT_EQ(update.scaled_ask, "300150000000");
    // Independent ABI fixture from cast calldata.
    EXPECT_EQ(update.calldata, "0x51d9088e"
                               "000000000000000000000000000000000000000000000000000000000000002a"
                               "00000000000000000000000000000000000000000000000000000045d073e680"
                               "00000000000000000000000000000000000000000000000000000045e2558980"
                               "0000000000000000000000000000000000000000000000000de0b6b3a7640000"
                               "000000000000000000000000000000000000000000000000000000006553f100");
}

TEST(PoolQuote, SplitsAnOddSpreadAndRoundsOnlyAfterApplyingIt)
{
    auto quote = pool_quote();
    quote.bid_price = "1.00000001";
    quote.ask_price = "1.00000002";
    const PoolOptions pool{1, 1, std::chrono::seconds{1}};
    const auto update = prepare_pool_update(quote, pool, 10);
    EXPECT_EQ(update.scaled_bid, "99995001");
    EXPECT_EQ(update.scaled_ask, "100005002");
    EXPECT_EQ(update.calldata.substr(10 + 3 * 64, 64), std::string(63, '0') + "1");
}

TEST(PoolQuote, RejectsUnusableInputs)
{
    const PoolOptions pool{10, 1'000'000'000'000'000'000ULL, std::chrono::seconds{5}};
    auto quote = pool_quote();
    EXPECT_THROW(prepare_pool_update(quote, pool, 0), std::invalid_argument);
    quote.update_id = 0;
    EXPECT_THROW(prepare_pool_update(quote, pool, 10), std::invalid_argument);
    quote = pool_quote();
    quote.symbol = "ETHUSDT";
    EXPECT_THROW(prepare_pool_update(quote, pool, 10), std::invalid_argument);
    quote = pool_quote();
    quote.bid_price = "3002";
    EXPECT_THROW(prepare_pool_update(quote, pool, 10), std::invalid_argument);
    // The midpoint fits but the bid rounds to zero or the ask exceeds uint64.
    for (const auto* mid : {"0.00000001", "184467440737.09551615"}) {
        quote.bid_price = mid;
        quote.ask_price = mid;
        EXPECT_THROW(prepare_pool_update(quote, pool, 10), std::invalid_argument);
    }
}

} // namespace
