#include "messages.hpp"
#include "chains/base/rpc_error.hpp"
#include "evm/encoding.hpp"

#include <boost/json.hpp>

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace market_maker::chains::base::detail {
namespace {

namespace json = boost::json;

const json::value& required(const json::object& object, const char* field)
{
    const auto* value = object.if_contains(field);
    if (!value) {
        throw std::runtime_error("Missing Base message field '" + std::string(field) + "'");
    }
    return *value;
}

const json::object& object_field(const json::object& object, const char* field)
{
    const auto& value = required(object, field);
    if (!value.is_object()) {
        throw std::runtime_error("Base message field '" + std::string(field) +
                                 "' must be an object");
    }
    return value.as_object();
}

std::string text_field(const json::object& object, const char* field)
{
    const auto& value = required(object, field);
    if (!value.is_string() || value.as_string().empty()) {
        throw std::runtime_error("Base message field '" + std::string(field) +
                                 "' must be a nonempty string");
    }
    const auto& text = value.as_string();
    return {text.data(), text.size()};
}

json::value parse_message(std::string_view payload)
{
    boost::system::error_code error;
    auto value = json::parse(json::string_view(payload.data(), payload.size()), error);
    if (error) {
        throw std::runtime_error("Invalid Base JSON: " + error.message());
    }
    if (!value.is_object()) {
        throw std::runtime_error("Base message must be a JSON object");
    }
    if (text_field(value.as_object(), "jsonrpc") != "2.0") {
        throw std::runtime_error("Base message must use JSON-RPC 2.0");
    }
    return value;
}

} // namespace

std::uint64_t quantity_field(const json::object& object, const char* field)
{
    const auto text = text_field(object, field);
    try {
        return evm::parse_quantity_u64(text);
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("Base message field '" + std::string(field) +
                                 "': " + error.what());
    }
}

evm::Hash hash_field(const json::object& object, const char* field)
{
    auto text = text_field(object, field);
    try {
        return evm::normalize_hash(std::move(text));
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("Base message field '" + std::string(field) +
                                 "': " + error.what());
    }
}

std::string subscription_request()
{
    return R"({"jsonrpc":"2.0","id":1,"method":"eth_subscribe","params":["newHeads"]})";
}

json::value parse_rpc_response(std::string_view payload, std::uint64_t expected_id)
{
    auto value = parse_message(payload);
    auto& object = value.as_object();
    const auto& id = required(object, "id");
    const bool matching_id = (id.is_uint64() && id.as_uint64() == expected_id) ||
                             (id.is_int64() && id.as_int64() >= 0 &&
                              static_cast<std::uint64_t>(id.as_int64()) == expected_id);
    if (!matching_id || object.contains("method") || object.contains("params") ||
        object.contains("result") == object.contains("error")) {
        throw std::runtime_error("Invalid Base JSON-RPC response envelope");
    }
    if (object.contains("error")) {
        const auto& error = object_field(object, "error");
        const auto& code = required(error, "code");
        if (!code.is_int64()) {
            throw std::runtime_error("Base RPC error code must fit int64");
        }
        const auto& message = required(error, "message");
        if (!message.is_string()) {
            throw std::runtime_error("Base RPC error message must be a string");
        }
        const auto* data = error.if_contains("data");
        throw RpcError(code.as_int64(), std::string(message.as_string()),
                       data ? json::serialize(*data) : std::string{});
    }
    return std::move(object.at("result"));
}

std::string parse_subscription_response(std::string_view payload)
{
    const auto result = parse_rpc_response(payload, 1);
    if (!result.is_string() || result.as_string().empty()) {
        throw std::runtime_error("Base subscription result must be a nonempty string");
    }
    return std::string(result.as_string());
}

evm::BlockHeader parse_block_notification(std::string_view payload,
                                          std::string_view subscription_id)
{
    const auto received_at = std::chrono::steady_clock::now();
    const auto value = parse_message(payload);
    const auto& object = value.as_object();
    if (object.contains("id") || object.contains("result") || object.contains("error") ||
        text_field(object, "method") != "eth_subscription") {
        throw std::runtime_error("Base block message must be an eth_subscription notification");
    }
    const auto& params = object_field(object, "params");
    if (text_field(params, "subscription") != subscription_id) {
        throw std::runtime_error("Base block notification has an unexpected subscription ID");
    }
    const auto& header = object_field(params, "result");
    return evm::BlockHeader{.number = quantity_field(header, "number"),
                            .hash = hash_field(header, "hash"),
                            .parent_hash = hash_field(header, "parentHash"),
                            .timestamp = quantity_field(header, "timestamp"),
                            .received_at = received_at};
}

} // namespace market_maker::chains::base::detail
