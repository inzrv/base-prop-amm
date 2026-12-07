#include "chains/base/detail/messages.hpp"
#include "chains/base/rpc_error.hpp"

#include <gtest/gtest.h>

#include <boost/json.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace detail = market_maker::chains::base::detail;
namespace json = boost::json;
using market_maker::chains::base::RpcError;

namespace {

constexpr std::string_view subscription_id = "0xfeed";

json::value notification()
{
    return json::object{
        {"jsonrpc", "2.0"},
        {"method", "eth_subscription"},
        {"params", json::object{{"subscription", subscription_id},
                                {"result", json::object{{"number", "0x123"},
                                                        {"hash", "0x" + std::string(64, 'A')},
                                                        {"parentHash", "0x" + std::string(64, 'B')},
                                                        {"timestamp", "0x6553f100"}}}}}};
}

void expect_protocol_error(std::string_view payload, std::uint64_t expected_id = 1)
{
    try {
        (void)detail::parse_rpc_response(payload, expected_id);
        ADD_FAILURE() << "Malformed response was accepted";
    } catch (const RpcError& error) {
        ADD_FAILURE() << "Malformed response was reported as a node rejection: " << error.what();
    } catch (const std::runtime_error&) {
        SUCCEED();
    }
}

TEST(BaseMessages, RpcResponseOwnsResultsOfEveryJsonType)
{
    for (const std::string result : {"null", "true", "42", "1.5", R"("")", R"("0x123")",
                                     R"([1,"two"])", R"({"nested":{"value":"owned"}})"}) {
        SCOPED_TRACE(result);
        std::string payload = R"({"jsonrpc":"2.0","id":7,"result":)" + result + '}';
        const auto parsed = detail::parse_rpc_response(payload, 7);
        payload.assign(payload.size(), 'x');
        EXPECT_EQ(parsed, json::parse(result));
    }
}

TEST(BaseMessages, MatchesRequestIdsAcrossTheUnsignedRange)
{
    for (const auto id : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{1} << 63u,
                          std::numeric_limits<std::uint64_t>::max()}) {
        const auto payload =
            json::serialize(json::object{{"jsonrpc", "2.0"}, {"id", id}, {"result", "ok"}});
        EXPECT_EQ(detail::parse_rpc_response(payload, id), "ok");
        expect_protocol_error(payload, id == 0 ? 1 : 0);
    }
    for (const std::string id : {"-1", "1.0", R"("1")", "null", "true", "[]", "{}"}) {
        SCOPED_TRACE(id);
        expect_protocol_error(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":"ok"})");
    }
}

TEST(BaseMessages, RejectsMalformedRpcResponseEnvelopes)
{
    for (const std::string payload : {
             "{",
             "[]",
             "null",
             "{}",
             R"({"jsonrpc":"1.0","id":1,"result":null})",
             R"({"jsonrpc":2,"id":1,"result":null})",
             R"({"id":1,"result":null})",
             R"({"jsonrpc":"2.0","result":null})",
             R"({"jsonrpc":"2.0","id":1})",
             R"({"jsonrpc":"2.0","id":1,"result":null,"error":{"code":1,"message":"denied"}})",
             R"({"jsonrpc":"2.0","id":1,"result":null,"method":"eth_call"})",
             R"({"jsonrpc":"2.0","id":1,"result":null,"params":[]})",
             R"({"jsonrpc":"2.0","id":1,"result":null} trailing)",
         }) {
        SCOPED_TRACE(payload);
        expect_protocol_error(payload);
    }
}

TEST(BaseMessages, RpcErrorPreservesStructuredDataAndDistinguishesAbsentFromNull)
{
    for (const std::string data :
         {"", "null", R"("0xdead")", R"({"reason":"denied","retry":false})", R"([1,"detail"])"}) {
        SCOPED_TRACE(data);
        json::object error{{"code", -32000}, {"message", "rejected"}};
        if (!data.empty()) {
            error["data"] = json::parse(data);
        }
        const auto payload =
            json::serialize(json::object{{"jsonrpc", "2.0"}, {"id", 7}, {"error", error}});
        try {
            (void)detail::parse_rpc_response(payload, 7);
            FAIL() << "RPC error was accepted as a result";
        } catch (const RpcError& failure) {
            EXPECT_EQ(failure.code(), -32000);
            EXPECT_NE(std::string(failure.what()).find("rejected"), std::string::npos);
            EXPECT_EQ(failure.data(), data);
        }
    }
}

TEST(BaseMessages, AcceptsInt64ErrorCodesAndEmptyErrorMessages)
{
    for (const auto code : {std::numeric_limits<std::int64_t>::min(), std::int64_t{0},
                            std::numeric_limits<std::int64_t>::max()}) {
        const auto payload =
            json::serialize(json::object{{"jsonrpc", "2.0"},
                                         {"id", 1},
                                         {"error", json::object{{"code", code}, {"message", ""}}}});
        try {
            (void)detail::parse_rpc_response(payload, 1);
            FAIL() << "RPC error was accepted as a result";
        } catch (const RpcError& failure) {
            EXPECT_EQ(failure.code(), code);
            EXPECT_TRUE(failure.data().empty());
        }
    }
}

TEST(BaseMessages, RejectsMalformedRpcErrorsAsProtocolErrors)
{
    for (const std::string error :
         {"null", "true", "[]", "{}", R"({"code":-1})", R"({"message":"denied"})",
          R"({"code":"-1","message":"denied"})", R"({"code":1.0,"message":"denied"})",
          R"({"code":true,"message":"denied"})", R"({"code":1,"message":null})",
          R"({"code":9223372036854775808,"message":"denied"})"}) {
        SCOPED_TRACE(error);
        expect_protocol_error(R"({"jsonrpc":"2.0","id":1,"error":)" + error + '}');
    }
}

TEST(BaseMessages, BuildsNewHeadsSubscriptionRequest)
{
    const auto request = json::parse(detail::subscription_request());
    ASSERT_TRUE(request.is_object());
    const auto& object = request.as_object();
    EXPECT_EQ(object.at("jsonrpc"), "2.0");
    EXPECT_EQ(object.at("id"), 1);
    EXPECT_EQ(object.at("method"), "eth_subscribe");
    EXPECT_EQ(object.at("params"), json::array{"newHeads"});
}

TEST(BaseMessages, SubscriptionResponseOwnsItsOpaqueIdentifier)
{
    std::string payload = R"({"jsonrpc":"2.0","id":1,"result":"subscription-token"})";
    const auto parsed = detail::parse_subscription_response(payload);
    payload.assign(payload.size(), 'x');
    EXPECT_EQ(parsed, "subscription-token");
}

TEST(BaseMessages, RejectsInvalidSubscriptionResponses)
{
    for (const std::string payload : {
             "",
             "{",
             "[]",
             "null",
             "{}",
             R"({"id":1,"result":"0xfeed"})",
             R"({"jsonrpc":"1.0","id":1,"result":"0xfeed"})",
             R"({"jsonrpc":2,"id":1,"result":"0xfeed"})",
             R"({"jsonrpc":"2.0","result":"0xfeed"})",
             R"({"jsonrpc":"2.0","id":2,"result":"0xfeed"})",
             R"({"jsonrpc":"2.0","id":"1","result":"0xfeed"})",
             R"({"jsonrpc":"2.0","id":1.0,"result":"0xfeed"})",
             R"({"jsonrpc":"2.0","id":null,"result":"0xfeed"})",
             R"({"jsonrpc":"2.0","id":1})",
             R"({"jsonrpc":"2.0","id":1,"result":""})",
             R"({"jsonrpc":"2.0","id":1,"result":null})",
             R"({"jsonrpc":"2.0","id":1,"result":true})",
             R"({"jsonrpc":"2.0","id":1,"result":123})",
             R"({"jsonrpc":"2.0","id":1,"result":[]})",
             R"({"jsonrpc":"2.0","id":1,"result":{}})",
             R"({"jsonrpc":"2.0","id":1,"result":"0xfeed","method":"eth_subscribe"})",
             R"({"jsonrpc":"2.0","id":1,"result":"0xfeed","params":[]})",
             R"({"jsonrpc":"2.0","id":1,"result":"0xfeed","error":null})",
             R"({"jsonrpc":"2.0","id":1,"result":"0xfeed"} trailing)",
         }) {
        SCOPED_TRACE(payload);
        EXPECT_THROW(detail::parse_subscription_response(payload), std::runtime_error);
    }
}

TEST(BaseMessages, PreservesRpcErrorDetails)
{
    try {
        detail::parse_subscription_response(
            R"({"jsonrpc":"2.0","id":1,"error":{"code":-32601,"message":"Subscriptions disabled","data":{"reason":"disabled"}}})");
        FAIL() << "RPC error was accepted as a subscription";
    } catch (const RpcError& error) {
        EXPECT_EQ(error.code(), -32601);
        EXPECT_EQ(error.data(), R"({"reason":"disabled"})");
        const std::string message(error.what());
        EXPECT_NE(message.find("-32601"), std::string::npos);
        EXPECT_NE(message.find("Subscriptions disabled"), std::string::npos);
    }
    for (const std::string error :
         {"null", "true", R"({"code":-32601})", R"({"message":"Denied"})",
          R"({"code":"-32601","message":"Denied"})", R"({"code":1.0,"message":"Denied"})",
          R"({"code":-32601,"message":1})"}) {
        SCOPED_TRACE(error);
        EXPECT_THROW(detail::parse_subscription_response(R"({"jsonrpc":"2.0","id":1,"error":)" +
                                                         error + '}'),
                     std::runtime_error);
    }
}

TEST(BaseMessages, ParsesOwningHeaderAndNormalizesHashes)
{
    auto document = notification();
    document.at_pointer("/params/result").as_object()["gasUsed"] = "0x1234";
    document.at_pointer("/params/result").as_object()["timestampMs"] = "0x18bcfe56800";
    std::string payload = json::serialize(document);
    const auto before = std::chrono::steady_clock::now();
    const auto header = detail::parse_block_notification(payload, subscription_id);
    const auto after = std::chrono::steady_clock::now();
    payload.assign(payload.size(), 'x');
    EXPECT_EQ(header.number, 0x123u);
    EXPECT_EQ(header.hash, "0x" + std::string(64, 'a'));
    EXPECT_EQ(header.parent_hash, "0x" + std::string(64, 'b'));
    EXPECT_EQ(header.timestamp, 1700000000u);
    EXPECT_GE(header.received_at, before);
    EXPECT_LE(header.received_at, after);
}

TEST(BaseMessages, AcceptsZeroAndFullUnsignedQuantityRange)
{
    auto document = notification();
    document.at_pointer("/params/result/number") = "0x0";
    document.at_pointer("/params/result/timestamp") = "0xffffffffffffffff";
    document.at_pointer("/params/result/parentHash") = "0x" + std::string(64, '0');
    const auto first = detail::parse_block_notification(json::serialize(document), subscription_id);
    EXPECT_EQ(first.number, 0u);
    EXPECT_EQ(first.timestamp, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(first.parent_hash, "0x" + std::string(64, '0'));

    document.at_pointer("/params/result/number") = "0xffffffffffffffff";
    document.at_pointer("/params/result/timestamp") = "0x0";
    const auto last = detail::parse_block_notification(json::serialize(document), subscription_id);
    EXPECT_EQ(last.number, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(last.timestamp, 0u);
}

TEST(BaseMessages, RejectsInvalidQuantitiesAndOverflow)
{
    for (const std::string field : {"number", "timestamp"}) {
        for (const std::string value : {R"("")",
                                        R"("0x")",
                                        R"("1")",
                                        R"("0X1")",
                                        R"("0x00")",
                                        R"("0x01")",
                                        R"("0x-1")",
                                        R"("0x+1")",
                                        R"("0x1g")",
                                        R"("0x1 ")",
                                        R"(" 0x1")",
                                        R"("0x1\u0000")",
                                        R"("0x10000000000000000")",
                                        "1",
                                        "-1",
                                        "1.5",
                                        "true",
                                        "null",
                                        "[]",
                                        "{}"}) {
            SCOPED_TRACE(testing::Message() << field << ": " << value);
            auto document = notification();
            document.at_pointer("/params/result/" + field) = json::parse(value);
            EXPECT_THROW(
                detail::parse_block_notification(json::serialize(document), subscription_id),
                std::runtime_error);
        }
    }
}

TEST(BaseMessages, RejectsInvalidHashes)
{
    for (const std::string field : {"hash", "parentHash"}) {
        for (const std::string& value :
             {std::string{}, std::string("0x"), "0x" + std::string(63, 'a'),
              "0x" + std::string(65, 'a'), "0X" + std::string(64, 'a'), std::string(64, 'a'),
              "0x" + std::string(63, 'a') + 'g'}) {
            SCOPED_TRACE(testing::Message() << field << ": " << value);
            auto document = notification();
            document.at_pointer("/params/result/" + field) = value;
            EXPECT_THROW(
                detail::parse_block_notification(json::serialize(document), subscription_id),
                std::runtime_error);
        }
        auto document = notification();
        document.at_pointer("/params/result/" + field) = nullptr;
        EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                     std::runtime_error);
    }
}

TEST(BaseMessages, RequiresEnvelopeAndHeaderFields)
{
    for (const std::string field : {"jsonrpc", "method", "params"}) {
        SCOPED_TRACE(field);
        auto document = notification();
        document.as_object().erase(field);
        EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                     std::runtime_error);
    }
    for (const std::string field : {"subscription", "result"}) {
        SCOPED_TRACE(field);
        auto document = notification();
        document.at_pointer("/params").as_object().erase(field);
        EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                     std::runtime_error);
    }
    for (const std::string field : {"number", "hash", "parentHash", "timestamp"}) {
        SCOPED_TRACE(field);
        auto document = notification();
        document.at_pointer("/params/result").as_object().erase(field);
        EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                     std::runtime_error);
    }
}

TEST(BaseMessages, RejectsMalformedNotificationsAndWrongEnvelopeTypes)
{
    for (const std::string payload : {"", "{", "[]", "null", "true", "{}"}) {
        SCOPED_TRACE(payload);
        EXPECT_THROW(detail::parse_block_notification(payload, subscription_id),
                     std::runtime_error);
    }
    for (const std::string pointer :
         {"/jsonrpc", "/method", "/params", "/params/subscription", "/params/result"}) {
        SCOPED_TRACE(pointer);
        auto document = notification();
        document.at_pointer(pointer) = true;
        EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                     std::runtime_error);
    }
    auto document = notification();
    document.at_pointer("/jsonrpc") = "1.0";
    EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                 std::runtime_error);
    document = notification();
    document.at_pointer("/method") = "eth_blockNumber";
    EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                 std::runtime_error);
    document = notification();
    document.as_object()["id"] = 1;
    EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                 std::runtime_error);
}

TEST(BaseMessages, RejectsNotificationsForAnotherSubscription)
{
    auto document = notification();
    document.at_pointer("/params/subscription") = "0xother";
    EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                 std::runtime_error);
    document.at_pointer("/params/subscription") = "";
    EXPECT_THROW(detail::parse_block_notification(json::serialize(document), subscription_id),
                 std::runtime_error);
}

} // namespace
