#include "config.hpp"

#include "evm/encoding.hpp"
#include "evm/uint256.hpp"
#include "gateways/reconnect.hpp"
#include "network/endpoint.hpp"
#include "logging/logging.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace market_maker::config {
namespace {

namespace json = boost::json;

constexpr std::size_t max_file_size = std::size_t{1024} * 1024;
// One day keeps conversions to timer clock durations comfortably in range.
constexpr std::uint64_t max_duration_ms = 86'400'000;

[[noreturn]] void fail(const std::filesystem::path& path, std::string_view field,
                       std::string_view message)
{
    throw std::runtime_error("Configuration '" + path.string() + "', field '" + std::string(field) +
                             "': " + std::string(message));
}

std::string field_path(std::string_view parent, std::string_view field)
{
    return parent == "$" ? std::string(field) : std::string(parent) + '.' + std::string(field);
}

std::string read_file(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        fail(path, "$", "cannot open configuration file");
    }
    // Read one extra byte to detect oversized files without trusting file metadata.
    std::string contents(max_file_size + 1, '\0');
    input.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (input.bad() || (input.fail() && !input.eof())) {
        fail(path, "$", "cannot read configuration file");
    }
    const auto size = static_cast<std::size_t>(input.gcount());
    if (size > max_file_size) {
        fail(path, "$", "configuration file exceeds 1 MiB");
    }
    contents.resize(size);
    return contents;
}

const json::object& object(const json::value& value, const std::filesystem::path& path,
                           std::string_view field,
                           std::initializer_list<std::string_view> allowed_fields)
{
    if (!value.is_object()) {
        fail(path, field, "must be an object");
    }
    const auto& result = value.as_object();
    for (const auto& entry : result) {
        const std::string_view key(entry.key().data(), entry.key().size());
        if (std::find(allowed_fields.begin(), allowed_fields.end(), key) == allowed_fields.end()) {
            fail(path, field_path(field, key), "unknown field");
        }
    }
    return result;
}

const json::value& required(const json::object& object, const char* field,
                            const std::filesystem::path& path, std::string_view parent)
{
    const auto* value = object.if_contains(field);
    if (!value) {
        fail(path, field_path(parent, field), "required field is missing");
    }
    return *value;
}

std::string text_field(const json::object& object, const char* field,
                       const std::filesystem::path& path, std::string_view parent)
{
    const auto& value = required(object, field, path, parent);
    if (!value.is_string()) {
        fail(path, field_path(parent, field), "must be a string");
    }
    const auto& text = value.as_string();
    return {text.data(), text.size()};
}

bool boolean_field(const json::object& object, const char* field, const std::filesystem::path& path,
                   std::string_view parent)
{
    const auto& value = required(object, field, path, parent);
    if (!value.is_bool()) {
        fail(path, field_path(parent, field), "must be a boolean");
    }
    return value.as_bool();
}

std::uint64_t integer_field(const json::object& object, const char* field,
                            const std::filesystem::path& path, std::string_view parent,
                            std::uint64_t minimum, std::uint64_t maximum)
{
    const auto& value = required(object, field, path, parent);
    std::uint64_t number = 0;
    if (value.is_uint64()) {
        number = value.as_uint64();
    } else if (value.is_int64() && value.as_int64() >= 0) {
        number = static_cast<std::uint64_t>(value.as_int64());
    } else {
        fail(path, field_path(parent, field), "must be a nonnegative integer");
    }
    if (number < minimum || number > maximum) {
        fail(path, field_path(parent, field),
             "must be an integer between " + std::to_string(minimum) + " and " +
                 std::to_string(maximum));
    }
    return number;
}

std::uint64_t positive_integer(const json::object& object, const char* field,
                               const std::filesystem::path& path, std::string_view parent,
                               std::uint64_t maximum)
{
    return integer_field(object, field, path, parent, 1, maximum);
}

std::chrono::milliseconds duration_field(const json::object& object, const char* field,
                                         const std::filesystem::path& path, std::string_view parent)
{
    const auto value = positive_integer(object, field, path, parent, max_duration_ms);
    return std::chrono::milliseconds(static_cast<std::chrono::milliseconds::rep>(value));
}

logging::Options logging_options(const json::value& value, const std::filesystem::path& path)
{
    constexpr std::string_view parent = "logging";
    const auto& settings = object(value, path, parent,
                                  {"level", "console", "file", "max_file_size_bytes", "max_files"});
    logging::Options options;
    const auto level = text_field(settings, "level", path, parent);
    try {
        options.level = logging::parse_level(level);
    } catch (const std::invalid_argument& error) {
        fail(path, "logging.level", error.what());
    }
    options.console = boolean_field(settings, "console", path, parent);
    if (!required(settings, "file", path, parent).is_null()) {
        const auto file = text_field(settings, "file", path, parent);
        if (file.empty() || file.find('\0') != std::string::npos) {
            fail(path, "logging.file", "must be a nonempty path without null characters, or null");
        }
        options.file = file;
    }
    options.max_file_size_bytes = static_cast<std::size_t>(positive_integer(
        settings, "max_file_size_bytes", path, parent, std::numeric_limits<std::size_t>::max()));
    options.max_files =
        static_cast<std::size_t>(positive_integer(settings, "max_files", path, parent, 200000));
    if (!options.console && !options.file) {
        fail(path, "logging.console", "must be true when logging.file is null");
    }
    return options;
}

void validate_endpoint(const network::Endpoint& endpoint, const std::filesystem::path& path,
                       std::string_view parent, std::string_view protocol)
{
    // Validate host and target separately to attribute an error to its exact field.
    try {
        network::validate_endpoint({endpoint.host, endpoint.port, "/", endpoint.tls}, protocol);
    } catch (const std::invalid_argument& error) {
        fail(path, field_path(parent, "host"), error.what());
    }
    try {
        network::validate_endpoint(endpoint, protocol);
    } catch (const std::invalid_argument& error) {
        fail(path, field_path(parent, "target"), error.what());
    }
}

network::Endpoint read_endpoint(const json::object& settings, const std::filesystem::path& path,
                                std::string_view parent)
{
    return {
        .host = text_field(settings, "host", path, parent),
        .port = std::to_string(positive_integer(settings, "port", path, parent, 65535)),
        .target = text_field(settings, "target", path, parent),
        .tls = boolean_field(settings, "tls", path, parent),
    };
}

network::WsClientOptions read_ws_options(const json::object& settings,
                                         const std::filesystem::path& path, std::string_view parent)
{
    return {
        .connect_timeout = duration_field(settings, "connect_timeout_ms", path, parent),
        .idle_timeout = duration_field(settings, "idle_timeout_ms", path, parent),
        .max_message_size = static_cast<std::size_t>(
            positive_integer(settings, "max_message_size_bytes", path, parent,
                             std::numeric_limits<std::size_t>::max())),
    };
}

gateways::ReconnectOptions read_reconnect_options(const json::object& settings,
                                                  const std::filesystem::path& path,
                                                  std::string_view parent)
{
    const gateways::ReconnectOptions options{
        .initial_delay = duration_field(settings, "initial_delay_ms", path, parent),
        .max_delay = duration_field(settings, "max_delay_ms", path, parent),
    };
    try {
        gateways::validate_reconnect_options(options);
    } catch (const std::invalid_argument&) {
        // Both durations are already positive; only their ordering can be invalid.
        fail(path, field_path(parent, "max_delay_ms"), "must be at least initial_delay_ms");
    }
    return options;
}

publication::Options publication_options(const json::value& value,
                                         const std::filesystem::path& path)
{
    constexpr std::string_view parent = "publication";
    const auto& settings =
        object(value, path, parent,
               {"contract_address", "chain_id", "private_key_env", "symbol", "gas_limit",
                "max_fee_per_gas", "max_priority_fee_per_gas", "max_quote_age_ms",
                "max_replacements", "replacement_fee_cap_per_gas", "pool"});
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    publication::Options options{
        .contract_address = text_field(settings, "contract_address", path, parent),
        .chain_id = positive_integer(settings, "chain_id", path, parent, maximum),
        .private_key_env = text_field(settings, "private_key_env", path, parent),
        .symbol = text_field(settings, "symbol", path, parent),
        .gas_limit = positive_integer(settings, "gas_limit", path, parent, maximum),
        .max_fee_per_gas = positive_integer(settings, "max_fee_per_gas", path, parent, maximum),
        .max_priority_fee_per_gas =
            positive_integer(settings, "max_priority_fee_per_gas", path, parent, maximum),
        .max_quote_age = duration_field(settings, "max_quote_age_ms", path, parent),
    };
    if (settings.contains("max_replacements")) {
        options.max_replacements =
            integer_field(settings, "max_replacements", path, parent, 0, maximum);
    }
    if (settings.contains("replacement_fee_cap_per_gas")) {
        options.replacement_fee_cap_per_gas =
            integer_field(settings, "replacement_fee_cap_per_gas", path, parent,
                          options.max_fee_per_gas, maximum);
    }
    if (const auto* pool = settings.if_contains("pool")) {
        constexpr std::string_view pool_path = "publication.pool";
        const auto& fields =
            object(*pool, path, pool_path, {"spread_bps", "max_volume_weth", "ttl_seconds"});
        const auto volume = text_field(fields, "max_volume_weth", path, pool_path);
        evm::Uint256 volume_wei;
        try {
            volume_wei = evm::parse_units(volume, 18);
        } catch (const std::exception& error) {
            fail(path, "publication.pool.max_volume_weth", error.what());
        }
        options.pool = publication::PoolOptions{
            .spread_bps = positive_integer(fields, "spread_bps", path, pool_path, 10'000),
            .max_volume_wei = volume_wei,
            .ttl = std::chrono::seconds(
                positive_integer(fields, "ttl_seconds", path, pool_path, 86'400)),
        };
    }
    try {
        publication::validate_options(options);
        options.contract_address = evm::normalize_address(std::move(options.contract_address));
    } catch (const std::exception& error) {
        fail(path, parent, error.what());
    }
    return options;
}

} // namespace

ApplicationOptions load(const std::filesystem::path& path)
{
    const auto contents = read_file(path);
    boost::system::error_code error;
    const auto value = json::parse(json::string_view(contents.data(), contents.size()), error);
    if (error) {
        fail(path, "$", "invalid JSON: " + error.message());
    }
    const auto& root = object(value, path, "$", {"binance", "base", "logging", "publication"});
    const auto& binance =
        object(required(root, "binance", path, "$"), path, "binance", {"websocket", "reconnect"});
    constexpr std::string_view ws_path = "binance.websocket";
    constexpr std::string_view reconnect_path = "binance.reconnect";
    const auto& websocket = object(required(binance, "websocket", path, "binance"), path, ws_path,
                                   {"host", "port", "target", "tls", "connect_timeout_ms",
                                    "idle_timeout_ms", "max_message_size_bytes"});
    const auto& reconnect = object(required(binance, "reconnect", path, "binance"), path,
                                   reconnect_path, {"initial_delay_ms", "max_delay_ms"});
    const auto& base = object(required(root, "base", path, "$"), path, "base",
                              {"http", "websocket", "reconnect", "account_address"});
    constexpr std::string_view http_path = "base.http";
    const auto& http = object(required(base, "http", path, "base"), path, http_path,
                              {"host", "port", "target", "tls", "connect_timeout_ms",
                               "request_timeout_ms", "max_response_body_size_bytes"});
    constexpr std::string_view base_ws_path = "base.websocket";
    const auto& base_websocket =
        object(required(base, "websocket", path, "base"), path, base_ws_path,
               {"host", "port", "target", "tls", "connect_timeout_ms", "idle_timeout_ms",
                "max_message_size_bytes", "subscribe_timeout_ms"});
    constexpr std::string_view base_reconnect_path = "base.reconnect";
    const auto& base_reconnect = object(required(base, "reconnect", path, "base"), path,
                                        base_reconnect_path, {"initial_delay_ms", "max_delay_ms"});

    ApplicationOptions options{
        .binance_endpoint = read_endpoint(websocket, path, ws_path),
        .binance_options =
            {
                .ws_options = read_ws_options(websocket, path, ws_path),
                .reconnect = read_reconnect_options(reconnect, path, reconnect_path),
            },
        .base_endpoint = read_endpoint(http, path, http_path),
        .base_ws_endpoint = read_endpoint(base_websocket, path, base_ws_path),
        .base_options =
            {
                .http_options =
                    {
                        .connect_timeout =
                            duration_field(http, "connect_timeout_ms", path, http_path),
                        .request_timeout =
                            duration_field(http, "request_timeout_ms", path, http_path),
                        .max_response_body_size = static_cast<std::size_t>(
                            positive_integer(http, "max_response_body_size_bytes", path, http_path,
                                             std::numeric_limits<std::size_t>::max())),
                    },
                .ws_options = read_ws_options(base_websocket, path, base_ws_path),
                .reconnect = read_reconnect_options(base_reconnect, path, base_reconnect_path),
                .subscribe_timeout =
                    duration_field(base_websocket, "subscribe_timeout_ms", path, base_ws_path),
            },
        .logging = logging_options(required(root, "logging", path, "$"), path),
    };
    if (const auto* account = base.if_contains("account_address");
        account != nullptr && !account->is_null()) {
        const auto address = text_field(base, "account_address", path, "base");
        try {
            evm::validate_address(address);
        } catch (const std::runtime_error& error) {
            fail(path, "base.account_address", error.what());
        }
        options.base_account_address = address;
    }
    if (const auto* publication = root.if_contains("publication");
        publication != nullptr && !publication->is_null()) {
        options.publication = publication_options(*publication, path);
    }
    validate_endpoint(options.binance_endpoint, path, ws_path, "WebSocket");
    validate_endpoint(options.base_endpoint, path, http_path, "HTTP");
    validate_endpoint(options.base_ws_endpoint, path, base_ws_path, "WebSocket");
    return options;
}

} // namespace market_maker::config
