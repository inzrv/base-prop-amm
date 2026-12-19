#include "config.hpp"

#include "evm/encoding.hpp"
#include "evm/uint256.hpp"
#include "gateways/reconnect.hpp"
#include "logging/logging.hpp"
#include "network/endpoint.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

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

// A view into one configuration object. Keep the file and section names with the
// object so every typed read can report the full path of a missing or invalid field.
class Section {
    using Fields = std::initializer_list<std::string_view>;

public:
    Section(const std::filesystem::path& path, const json::value& value, std::string name,
            Fields allowed)
        : path_(path), fields_(value.if_object()), name_(std::move(name))
    {
        if (!fields_) {
            fail(path_, name_, "must be an object");
        }
        for (const auto& entry : *fields_) {
            const std::string_view key(entry.key().data(), entry.key().size());
            if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
                invalid(key, "unknown field");
            }
        }
    }

    Section child(const char* key, Fields allowed) const
    {
        return {path_, required(key), field_path(name_, key), allowed};
    }

    [[noreturn]] void invalid(std::string_view key, std::string_view message) const
    {
        fail(path_, field_path(name_, key), message);
    }

    bool contains(const char* key) const
    {
        return fields_->contains(key);
    }

    const json::value& required(const char* key) const
    {
        const auto* value = fields_->if_contains(key);
        if (!value) {
            invalid(key, "required field is missing");
        }
        return *value;
    }

    std::string text(const char* key) const
    {
        const auto* value = required(key).if_string();
        if (!value) {
            invalid(key, "must be a string");
        }
        return {value->data(), value->size()};
    }

    bool boolean(const char* key) const
    {
        const auto& value = required(key);
        if (!value.is_bool()) {
            invalid(key, "must be a boolean");
        }
        return value.as_bool();
    }

    std::uint64_t integer(const char* key, std::uint64_t minimum = 1,
                          std::uint64_t maximum = std::numeric_limits<std::uint64_t>::max()) const
    {
        const auto& value = required(key);
        std::uint64_t number = 0;
        if (value.is_uint64()) {
            number = value.as_uint64();
        } else if (value.is_int64() && value.as_int64() >= 0) {
            number = static_cast<std::uint64_t>(value.as_int64());
        } else {
            invalid(key, "must be a nonnegative integer");
        }
        if (number < minimum || number > maximum) {
            invalid(key, "must be an integer between " + std::to_string(minimum) + " and " +
                             std::to_string(maximum));
        }
        return number;
    }

    std::size_t byte_limit(const char* key) const
    {
        return static_cast<std::size_t>(integer(key, 1, std::numeric_limits<std::size_t>::max()));
    }

    std::chrono::milliseconds duration(const char* key) const
    {
        return std::chrono::milliseconds(integer(key, 1, max_duration_ms));
    }

private:
    const std::filesystem::path& path_;
    const json::object* fields_;
    std::string name_;
};

logging::Options logging_options(const Section& root)
{
    const auto settings =
        root.child("logging", {"level", "console", "file", "max_file_size_bytes", "max_files"});
    logging::Options options;
    try {
        options.level = logging::parse_level(settings.text("level"));
    } catch (const std::invalid_argument& error) {
        settings.invalid("level", error.what());
    }
    options.console = settings.boolean("console");
    if (!settings.required("file").is_null()) {
        const auto file = settings.text("file");
        if (file.empty() || file.find('\0') != std::string::npos) {
            settings.invalid("file", "must be a nonempty path without null characters, or null");
        }
        options.file = file;
    }
    options.max_file_size_bytes = settings.byte_limit("max_file_size_bytes");
    options.max_files =
        static_cast<std::size_t>(settings.integer("max_files", 1, logging::max_archives));
    if (!options.console && !options.file) {
        settings.invalid("console", "must be true when logging.file is null");
    }
    return options;
}

network::Endpoint read_endpoint(const Section& settings, std::string_view protocol)
{
    network::Endpoint endpoint{
        .host = settings.text("host"),
        .port = std::to_string(settings.integer("port", 1, 65535)),
        .target = settings.text("target"),
        .tls = settings.boolean("tls"),
    };
    try {
        network::validate_host(endpoint.host, protocol);
    } catch (const std::invalid_argument& error) {
        settings.invalid("host", error.what());
    }
    try {
        network::validate_target(endpoint.target, protocol);
    } catch (const std::invalid_argument& error) {
        settings.invalid("target", error.what());
    }
    return endpoint;
}

network::WsClientOptions read_ws_options(const Section& settings)
{
    return {
        .connect_timeout = settings.duration("connect_timeout_ms"),
        .idle_timeout = settings.duration("idle_timeout_ms"),
        .max_message_size = settings.byte_limit("max_message_size_bytes"),
    };
}

gateways::ReconnectOptions read_reconnect_options(const Section& gateway)
{
    const auto settings = gateway.child("reconnect", {"initial_delay_ms", "max_delay_ms"});
    const gateways::ReconnectOptions options{
        .initial_delay = settings.duration("initial_delay_ms"),
        .max_delay = settings.duration("max_delay_ms"),
    };
    try {
        gateways::validate_reconnect_options(options);
    } catch (const std::invalid_argument&) {
        settings.invalid("max_delay_ms", "must be at least initial_delay_ms");
    }
    return options;
}

publication::PoolOptions pool_options(const Section& publication)
{
    const auto pool = publication.child("pool", {"spread_bps", "max_volume_weth", "ttl_seconds"});
    const auto volume = pool.text("max_volume_weth");
    evm::Uint256 volume_wei;
    try {
        volume_wei = evm::parse_units(volume, 18);
    } catch (const std::exception& error) {
        pool.invalid("max_volume_weth", error.what());
    }
    return {
        .spread_bps = pool.integer("spread_bps", 1, 10'000),
        .max_volume_wei = volume_wei,
        .ttl = std::chrono::seconds(pool.integer("ttl_seconds", 1, 86'400)),
    };
}

std::optional<publication::Options> publication_options(const Section& root)
{
    if (!root.contains("publication") || root.required("publication").is_null()) {
        return std::nullopt;
    }
    const auto settings = root.child(
        "publication", {"contract_address", "chain_id", "private_key_env", "symbol", "gas_limit",
                        "max_fee_per_gas", "max_priority_fee_per_gas", "max_quote_age_ms",
                        "max_replacements", "replacement_fee_cap_per_gas", "pool"});
    publication::Options options{
        .contract_address = settings.text("contract_address"),
        .chain_id = settings.integer("chain_id"),
        .private_key_env = settings.text("private_key_env"),
        .symbol = settings.text("symbol"),
        .gas_limit = settings.integer("gas_limit"),
        .max_fee_per_gas = settings.integer("max_fee_per_gas"),
        .max_priority_fee_per_gas = settings.integer("max_priority_fee_per_gas"),
        .max_quote_age = settings.duration("max_quote_age_ms"),
    };
    if (settings.contains("max_replacements")) {
        options.max_replacements = settings.integer("max_replacements", 0);
    }
    if (settings.contains("replacement_fee_cap_per_gas")) {
        options.replacement_fee_cap_per_gas =
            settings.integer("replacement_fee_cap_per_gas", options.max_fee_per_gas);
    }
    if (settings.contains("pool")) {
        options.pool = pool_options(settings);
    }
    try {
        publication::validate_options(options);
        options.contract_address = evm::normalize_address(std::move(options.contract_address));
    } catch (const std::exception& error) {
        root.invalid("publication", error.what());
    }
    return options;
}

std::optional<evm::Address> account_address(const Section& base)
{
    if (!base.contains("account_address") || base.required("account_address").is_null()) {
        return std::nullopt;
    }
    auto address = base.text("account_address");
    try {
        evm::validate_address(address);
    } catch (const std::runtime_error& error) {
        base.invalid("account_address", error.what());
    }
    return address;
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
    const Section root(path, value, "$", {"binance", "base", "logging", "publication"});
    const auto binance = root.child("binance", {"websocket", "reconnect"});
    const auto websocket =
        binance.child("websocket", {"host", "port", "target", "tls", "connect_timeout_ms",
                                    "idle_timeout_ms", "max_message_size_bytes"});
    const auto base = root.child("base", {"http", "websocket", "reconnect", "account_address"});
    const auto http = base.child("http", {"host", "port", "target", "tls", "connect_timeout_ms",
                                          "request_timeout_ms", "max_response_body_size_bytes"});
    const auto base_websocket = base.child(
        "websocket", {"host", "port", "target", "tls", "connect_timeout_ms", "idle_timeout_ms",
                      "max_message_size_bytes", "subscribe_timeout_ms"});

    return {
        .binance_endpoint = read_endpoint(websocket, "WebSocket"),
        .binance_options =
            {
                .ws_options = read_ws_options(websocket),
                .reconnect = read_reconnect_options(binance),
            },
        .base_endpoint = read_endpoint(http, "HTTP"),
        .base_ws_endpoint = read_endpoint(base_websocket, "WebSocket"),
        .base_options =
            {
                .http_options =
                    {
                        .connect_timeout = http.duration("connect_timeout_ms"),
                        .request_timeout = http.duration("request_timeout_ms"),
                        .max_response_body_size = http.byte_limit("max_response_body_size_bytes"),
                    },
                .ws_options = read_ws_options(base_websocket),
                .reconnect = read_reconnect_options(base),
                .subscribe_timeout = base_websocket.duration("subscribe_timeout_ms"),
            },
        .logging = logging_options(root),
        .base_account_address = account_address(base),
        .publication = publication_options(root),
    };
}

} // namespace market_maker::config
