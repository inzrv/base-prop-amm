#include "messages.hpp"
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

std::uint64_t quantity_field(const json::object& object, const char* field)
{
    const auto text = text_field(object, field);
    try {
        return evm::parse_quantity_u64(text);
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("Base header field '" + std::string(field) + "': " + error.what());
    }
}

evm::Hash hash_field(const json::object& object, const char* field)
{
    auto text = text_field(object, field);
    try {
        return evm::normalize_hash(std::move(text));
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("Base header field '" + std::string(field) + "': " + error.what());
    }
}

} // namespace

std::string subscription_request()
{
    return R"({"jsonrpc":"2.0","id":1,"method":"eth_subscribe","params":["newHeads"]})";
}

std::string parse_subscription_response(std::string_view payload)
{
    const auto value = parse_message(payload);
    const auto& object = value.as_object();
    const auto& id = required(object, "id");
    if (!((id.is_int64() && id.as_int64() == 1) || (id.is_uint64() && id.as_uint64() == 1))) {
        throw std::runtime_error("Base subscription response must have integer request ID 1");
    }
    if (object.contains("method") || object.contains("params")) {
        throw std::runtime_error(
            "Base subscription response must not be a request or notification");
    }
    if (object.contains("error")) {
        if (object.contains("result")) {
            throw std::runtime_error(
                "Base subscription response must not contain both result and error");
        }
        const auto& error = object_field(object, "error");
        const auto& code = required(error, "code");
        if (!code.is_int64() && !code.is_uint64()) {
            throw std::runtime_error("Base RPC error code must be an integer");
        }
        throw std::runtime_error("Base RPC error " + json::serialize(code) + ": " +
                                 text_field(error, "message"));
    }
    return text_field(object, "result");
}

evm::BlockHeader parse_block_notification(std::string_view payload,
                                          std::string_view subscription_id)
{
    const auto received_at = std::chrono::steady_clock::now();
    const auto value = parse_message(payload);
    const auto& object = value.as_object();
    if (object.contains("id") || text_field(object, "method") != "eth_subscription") {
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
