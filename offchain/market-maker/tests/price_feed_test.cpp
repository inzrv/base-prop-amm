#include "publication/price_feed.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>

namespace {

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
