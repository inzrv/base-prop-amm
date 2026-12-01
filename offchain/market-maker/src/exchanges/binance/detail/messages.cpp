#include "messages.hpp"

// Compile Boost.JSON once without requiring a separately installed binary library.
#include <boost/json/src.hpp>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace market_maker::exchanges::binance::detail {
namespace {

namespace json = boost::json;

const json::value& required(const json::object& object, const char* field)
{
    const auto* value = object.if_contains(field);
    if (!value) {
        throw std::runtime_error("Missing Binance message field '" + std::string(field) + "'");
    }
    return *value;
}

std::string text_field(const json::object& object, const char* field)
{
    const auto& value = required(object, field);
    if (!value.is_string() || value.as_string().empty()) {
        throw std::runtime_error("Binance message field '" + std::string(field) +
                                 "' must be a nonempty string");
    }
    const auto& text = value.as_string();
    return {text.data(), text.size()};
}

std::string decimal_field(const json::object& object, const char* field)
{
    auto text = text_field(object, field);
    const std::string_view value(text);
    const auto point = value.find('.');
    const auto is_digits = [](std::string_view part) {
        return !part.empty() && std::all_of(part.begin(), part.end(), [](unsigned char ch) {
            return ch >= '0' && ch <= '9';
        });
    };
    if (!is_digits(value.substr(0, point)) ||
        (point != std::string_view::npos && !is_digits(value.substr(point + 1)))) {
        throw std::runtime_error("Binance message field '" + std::string(field) +
                                 "' must be an unsigned decimal string");
    }
    return text;
}

std::uint64_t update_id(const json::object& object)
{
    const auto& value = required(object, "u");
    if (value.is_uint64()) {
        return value.as_uint64();
    }
    if (value.is_int64() && value.as_int64() >= 0) {
        return static_cast<std::uint64_t>(value.as_int64());
    }
    throw std::runtime_error("Binance message field 'u' must be a nonnegative integer");
}

} // namespace

ParsedMessage parse_message(std::string_view payload)
{
    const auto received_at = std::chrono::steady_clock::now();
    boost::system::error_code error;
    auto value = json::parse(json::string_view(payload.data(), payload.size()), error);
    if (error) {
        throw std::runtime_error("Invalid Binance JSON: " + error.message());
    }
    if (!value.is_object()) {
        throw std::runtime_error("Binance message must be a JSON object");
    }
    const auto& object = value.as_object();
    if (object.contains("code") || object.contains("msg")) {
        const auto& code = required(object, "code");
        if (!code.is_int64() && !code.is_uint64()) {
            throw std::runtime_error("Binance error code must be an integer");
        }
        throw std::runtime_error("Binance stream error " + json::serialize(code) + ": " +
                                 text_field(object, "msg"));
    }
    if (object.contains("e")) {
        const auto event = text_field(object, "e");
        if (event == "serverShutdown") {
            return ServerShutdown{};
        }
        throw std::runtime_error("Unsupported Binance event: " + event);
    }
    return market_data::QuoteUpdate{.symbol = text_field(object, "s"),
                                    .update_id = update_id(object),
                                    .bid_price = decimal_field(object, "b"),
                                    .bid_quantity = decimal_field(object, "B"),
                                    .ask_price = decimal_field(object, "a"),
                                    .ask_quantity = decimal_field(object, "A"),
                                    .received_at = received_at};
}

} // namespace market_maker::exchanges::binance::detail
