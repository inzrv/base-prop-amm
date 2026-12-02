#include "messages.hpp"

#include <boost/json.hpp>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>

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
    const std::string_view digits(text);
    if (digits.size() < 3 || !digits.starts_with("0x") || (digits.size() > 3 && digits[2] == '0')) {
        throw std::runtime_error("Base header field '" + std::string(field) +
                                 "' must be a canonical hexadecimal quantity");
    }
    std::uint64_t number = 0;
    const auto end = digits.data() + digits.size();
    const auto [position, error] = std::from_chars(digits.data() + 2, end, number, 16);
    if (error != std::errc{} || position != end) {
        throw std::runtime_error("Base header field '" + std::string(field) +
                                 "' must fit an unsigned 64-bit hexadecimal quantity");
    }
    return number;
}

std::string hash_field(const json::object& object, const char* field)
{
    auto text = text_field(object, field);
    if (text.size() != 66 || !text.starts_with("0x")) {
        throw std::runtime_error("Base header field '" + std::string(field) +
                                 "' must be a 32-byte hexadecimal hash");
    }
    for (std::size_t index = 2; index < text.size(); ++index) {
        auto& ch = text[index];
        if (ch >= 'A' && ch <= 'F') {
            ch = static_cast<char>(ch - 'A' + 'a');
        } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
            throw std::runtime_error("Base header field '" + std::string(field) +
                                     "' must be a 32-byte hexadecimal hash");
        }
    }
    return text;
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
