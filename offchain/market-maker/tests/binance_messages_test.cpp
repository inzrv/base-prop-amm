#include "exchanges/binance/detail/messages.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <variant>

namespace detail = market_maker::exchanges::binance::detail;
using market_maker::market_data::QuoteUpdate;

namespace {

std::string quote_message(const std::string& id = "400900217",
                          const std::string& bid_price = R"("25.35190000")")
{
    return R"({"u":)" + id + R"(,"s":"BNBUSDT","b":)" + bid_price +
           R"(,"B":"31.21000000","a":"25.36520000","A":"40.66000000"})";
}

TEST(BinanceMessages, ParsesQuoteAndPreservesDecimalPrecision)
{
    const auto before = std::chrono::steady_clock::now();
    const auto parsed = detail::parse_message(
        R"({"u":400900217,"s":"ETHUSDT","b":"12345678901234567890.12345678901234567890",)"
        R"("B":"0.00000000000000000001","a":"12345678901234567890.12345678901234567891",)"
        R"("A":"001.2300","extra":"ignored"})");
    const auto after = std::chrono::steady_clock::now();
    const auto& quote = std::get<QuoteUpdate>(parsed);
    EXPECT_EQ(quote.symbol, "ETHUSDT");
    EXPECT_EQ(quote.update_id, 400900217u);
    EXPECT_EQ(quote.bid_price, "12345678901234567890.12345678901234567890");
    EXPECT_EQ(quote.bid_quantity, "0.00000000000000000001");
    EXPECT_EQ(quote.ask_price, "12345678901234567890.12345678901234567891");
    EXPECT_EQ(quote.ask_quantity, "001.2300");
    EXPECT_GE(quote.received_at, before);
    EXPECT_LE(quote.received_at, after);
}

TEST(BinanceMessages, AcceptsZeroAndFullUnsignedUpdateIdRange)
{
    const auto zero = detail::parse_message(quote_message("0", R"("0")"));
    EXPECT_EQ(std::get<QuoteUpdate>(zero).update_id, 0u);
    EXPECT_EQ(std::get<QuoteUpdate>(zero).bid_price, "0");
    const auto maximum = detail::parse_message(quote_message("18446744073709551615"));
    EXPECT_EQ(std::get<QuoteUpdate>(maximum).update_id, std::numeric_limits<std::uint64_t>::max());
}

TEST(BinanceMessages, RejectsInvalidUpdateIds)
{
    for (const std::string id :
         {"-1", "1.0", "1e3", "18446744073709551616", "null", "true", R"("123")"}) {
        SCOPED_TRACE(id);
        EXPECT_THROW(detail::parse_message(quote_message(id)), std::runtime_error);
    }
}

TEST(BinanceMessages, RejectsInvalidDecimalsAndWrongFieldTypes)
{
    for (const std::string price :
         {R"("")", R"("-1")", R"("+1")", R"(".1")", R"("1.")", R"("1.2.3")", R"("1e2")", R"("NaN")",
          R"("Infinity")", R"(" 1")", R"("1 ")", R"("1\u0000")", "1.0", "null", "true", "[]",
          "{}"}) {
        SCOPED_TRACE(price);
        EXPECT_THROW(detail::parse_message(quote_message("1", price)), std::runtime_error);
    }
}

TEST(BinanceMessages, RejectsMalformedOrIncompleteMessages)
{
    for (const std::string payload :
         {"", "{", "[]", "null", "true", "{}", R"({"u":1,"s":"ETHUSDT","b":"1","B":"2","a":"3"})",
          R"({"u":1,"s":"","b":"1","B":"2","a":"3","A":"4"})",
          R"({"u":1,"s":1,"b":"1","B":"2","a":"3","A":"4"})",
          R"({"u":1,"s":"ETHUSDT","b":"1","B":2,"a":"3","A":"4"})",
          R"({"u":1,"s":"ETHUSDT","b":"1","B":"2","a":3,"A":"4"})",
          R"({"u":1,"s":"ETHUSDT","b":"1","B":"2","a":"3","A":4})", R"({"result":null,"id":1})",
          R"({"e":"trade","s":"ETHUSDT"})", R"({"e":123})", R"({"e":""})"}) {
        SCOPED_TRACE(payload);
        EXPECT_THROW(detail::parse_message(payload), std::runtime_error);
    }
}

TEST(BinanceMessages, PreservesExchangeErrorDetails)
{
    try {
        detail::parse_message(R"({"code":2,"msg":"Invalid request","id":1})");
        FAIL() << "Exchange error was accepted as market data";
    } catch (const std::runtime_error& error) {
        EXPECT_EQ(std::string(error.what()), "Binance stream error 2: Invalid request");
    }
    EXPECT_THROW(detail::parse_message(R"({"code":"2","msg":"Invalid request"})"),
                 std::runtime_error);
    EXPECT_THROW(detail::parse_message(R"({"code":2})"), std::runtime_error);
    EXPECT_THROW(detail::parse_message(R"({"msg":"Invalid request"})"), std::runtime_error);
}

TEST(BinanceMessages, RecognizesServerShutdown)
{
    const auto parsed = detail::parse_message(R"({"e":"serverShutdown","E":1730000000000})");
    EXPECT_TRUE(std::holds_alternative<detail::ServerShutdown>(parsed));
}

TEST(BinanceMessages, OwnsPayloadFieldsAndPreservesUtf8Symbols)
{
    std::string payload = R"({"u":1,"s":"\u03a9USDT","b":"1","B":"2","a":"3","A":"4"})";
    const auto parsed = detail::parse_message(payload);
    payload.assign(payload.size(), 'x');
    const auto& quote = std::get<QuoteUpdate>(parsed);
    EXPECT_EQ(quote.symbol, "\xce\xa9USDT");
    EXPECT_EQ(quote.bid_price, "1");
    EXPECT_EQ(quote.ask_quantity, "4");
}

} // namespace
