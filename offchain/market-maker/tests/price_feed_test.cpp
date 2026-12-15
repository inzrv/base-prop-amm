#include "publication/price_feed.hpp"
#include "publication/fees.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <stdexcept>
#include <string>

namespace {

using market_maker::publication::replacement_fees;

TEST(ReplacementFees, CompoundsBothFeesAndRoundsEachUpToTheNextWei)
{
    const auto first = replacement_fees({101, 1}, 124);
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->max_fee_per_gas, 112u);
    EXPECT_EQ(first->max_priority_fee_per_gas, 2u);
    const auto second = replacement_fees(*first, 124);
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(second->max_fee_per_gas, 124u);
    EXPECT_EQ(second->max_priority_fee_per_gas, 3u);
    EXPECT_FALSE(replacement_fees(*first, 123));
}

TEST(ReplacementFees, RefusesOverflowWithoutClampingOrWrapping)
{
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    constexpr auto largest = (maximum / 11) * 10 + (maximum % 11) * 10 / 11;
    const auto fees = replacement_fees({largest, largest}, maximum);
    ASSERT_TRUE(fees.has_value());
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

} // namespace
