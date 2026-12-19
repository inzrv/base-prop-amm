#include "config.hpp"
#include "support/temp_directory.hpp"

#include <gtest/gtest.h>

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace config = market_maker::config;
namespace fs = std::filesystem;
namespace json = boost::json;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view valid_config = R"({
    "binance": {
        "websocket": {
            "host": "localhost", "port": 8765, "target": "/ws/custom@bookTicker",
            "tls": false, "connect_timeout_ms": 1500, "idle_timeout_ms": 2700,
            "max_message_size_bytes": 131071
        },
        "reconnect": {"initial_delay_ms": 25, "max_delay_ms": 85}
    },
    "base": {
        "http": {
            "host": "127.0.0.2", "port": 18545, "target": "/custom-rpc",
            "tls": true, "connect_timeout_ms": 2500, "request_timeout_ms": 4250,
            "max_response_body_size_bytes": 262143
        },
        "websocket": {
            "host": "127.0.0.3", "port": 18546, "target": "/custom-heads",
            "tls": true, "connect_timeout_ms": 1750, "idle_timeout_ms": 3800,
            "max_message_size_bytes": 524287, "subscribe_timeout_ms": 2200
        },
        "reconnect": {"initial_delay_ms": 35, "max_delay_ms": 95}
    },
    "logging": {
        "level": "debug", "console": false, "file": "logs/custom.log",
        "max_file_size_bytes": 4097, "max_files": 7
    }
})";

constexpr std::array object_paths{
    "",        "/binance",   "/binance/websocket", "/binance/reconnect",
    "/base",   "/base/http", "/base/websocket",    "/base/reconnect",
    "/logging"};

std::string field_name(std::string_view pointer)
{
    if (pointer.empty()) {
        return "$";
    }
    std::string name(pointer.substr(1));
    std::replace(name.begin(), name.end(), '/', '.');
    return name;
}

class ConfigFile : public testing::Test {
protected:
    void Write(std::string_view contents) const
    {
        std::ofstream output;
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output.open(path_, std::ios::binary | std::ios::trunc);
        output << contents;
        output.close();
    }

    market_maker::ApplicationOptions Load(const json::value& document) const
    {
        Write(json::serialize(document));
        return config::load(path_);
    }

    void ExpectError(const fs::path& path, std::string_view field) const
    {
        try {
            config::load(path);
            ADD_FAILURE() << "Invalid configuration was accepted";
        } catch (const std::runtime_error& error) {
            const std::string message(error.what());
            EXPECT_NE(message.find(path.string()), std::string::npos) << message;
            EXPECT_NE(message.find(field), std::string::npos) << message;
        }
    }

    void ExpectInvalid(const json::value& document, std::string_view pointer) const
    {
        Write(json::serialize(document));
        ExpectError(path_, field_name(pointer));
    }

    void ExpectInvalidValue(json::value document, const char* pointer,
                            const json::value& value) const
    {
        SCOPED_TRACE(testing::Message() << pointer << " = " << json::serialize(value));
        document.at_pointer(pointer) = value;
        ExpectInvalid(document, pointer);
    }

    void ExpectRequiredFields(const json::value& document, const std::string& pointer) const
    {
        for (const auto& entry : document.at_pointer(pointer).as_object()) {
            auto missing = document;
            missing.at_pointer(pointer).as_object().erase(entry.key());
            ExpectInvalid(missing, pointer + "/" + std::string(entry.key()));
        }
    }

    market_maker::test_support::TempDirectory directory_;
    const fs::path path_ = directory_.path() / "market-maker.json";
};

TEST_F(ConfigFile, LoadsEveryFieldWithoutReplacingCustomValuesWithDefaults)
{
    Write(valid_config);
    const auto options = config::load(path_);
    EXPECT_EQ(options.binance_endpoint.host, "localhost");
    EXPECT_EQ(options.binance_endpoint.port, "8765");
    EXPECT_EQ(options.binance_endpoint.target, "/ws/custom@bookTicker");
    EXPECT_FALSE(options.binance_endpoint.tls);
    EXPECT_EQ(options.binance_options.ws_options.connect_timeout, 1500ms);
    EXPECT_EQ(options.binance_options.ws_options.idle_timeout, 2700ms);
    EXPECT_EQ(options.binance_options.ws_options.max_message_size, 131071u);
    EXPECT_EQ(options.binance_options.reconnect.initial_delay, 25ms);
    EXPECT_EQ(options.binance_options.reconnect.max_delay, 85ms);
    EXPECT_EQ(options.base_endpoint.host, "127.0.0.2");
    EXPECT_EQ(options.base_endpoint.port, "18545");
    EXPECT_EQ(options.base_endpoint.target, "/custom-rpc");
    EXPECT_TRUE(options.base_endpoint.tls);
    EXPECT_EQ(options.base_options.http_options.connect_timeout, 2500ms);
    EXPECT_EQ(options.base_options.http_options.request_timeout, 4250ms);
    EXPECT_EQ(options.base_options.http_options.max_response_body_size, 262143u);
    EXPECT_EQ(options.base_ws_endpoint.host, "127.0.0.3");
    EXPECT_EQ(options.base_ws_endpoint.port, "18546");
    EXPECT_EQ(options.base_ws_endpoint.target, "/custom-heads");
    EXPECT_TRUE(options.base_ws_endpoint.tls);
    EXPECT_EQ(options.base_options.ws_options.connect_timeout, 1750ms);
    EXPECT_EQ(options.base_options.ws_options.idle_timeout, 3800ms);
    EXPECT_EQ(options.base_options.ws_options.max_message_size, 524287u);
    EXPECT_EQ(options.base_options.subscribe_timeout, 2200ms);
    EXPECT_EQ(options.base_options.reconnect.initial_delay, 35ms);
    EXPECT_EQ(options.base_options.reconnect.max_delay, 95ms);
    EXPECT_EQ(options.logging.level, spdlog::level::debug);
    EXPECT_FALSE(options.logging.console);
    EXPECT_EQ(options.logging.file, std::optional<fs::path>{"logs/custom.log"});
    EXPECT_EQ(options.logging.max_file_size_bytes, 4097u);
    EXPECT_EQ(options.logging.max_files, 7u);
    EXPECT_FALSE(options.base_account_address.has_value());
    EXPECT_FALSE(options.publication.has_value());
}

TEST(Config, LoadsShippedConfiguration)
{
    const auto options = config::load(MARKET_MAKER_TEST_CONFIG_FILE);
    EXPECT_FALSE(options.publication.has_value());
}

TEST_F(ConfigFile, RejectsMissingFilesAndDirectories)
{
    ExpectError(path_, "$");
    ExpectError(directory_.path(), "$");
}

TEST_F(ConfigFile, RejectsEmptyMalformedAndOversizedFiles)
{
    const std::array<std::string, 7> cases{"",
                                           " \n\t",
                                           "{",
                                           "{\"binance\":}",
                                           std::string(valid_config) + " trailing",
                                           std::string(valid_config) + "{}",
                                           std::string(1024 * 1024 + 1, ' ')};
    for (const auto& contents : cases) {
        SCOPED_TRACE("File size: " + std::to_string(contents.size()));
        Write(contents);
        ExpectError(path_, "$");
    }
}

TEST_F(ConfigFile, RequiresKnownFieldsAndObjectsAtEachLevel)
{
    // This fixture contains only required fields. Optional settings have separate tests.
    const auto valid = json::parse(valid_config);
    for (const std::string pointer : object_paths) {
        SCOPED_TRACE(pointer);
        ExpectRequiredFields(valid, pointer);
        auto document = valid;
        document.at_pointer(pointer).as_object()["unexpected"] = true;
        ExpectInvalid(document, pointer + "/unexpected");
        ExpectInvalidValue(valid, pointer.c_str(), nullptr);
    }
}

TEST_F(ConfigFile, RejectsCoercionAndOutOfRangeValues)
{
    const auto valid = json::parse(valid_config);
    for (const auto* value :
         {"true", "1.0", "1e3", R"("123")", "null", "-1", "0", "65536", "18446744073709551616"}) {
        ExpectInvalidValue(valid, "/base/http/port", json::parse(value));
    }
    ExpectInvalidValue(valid, "/binance/websocket/tls", "true");
    ExpectInvalidValue(valid, "/base/websocket/host", 123);
    ExpectInvalidValue(valid, "/base/http/request_timeout_ms", 0);
    ExpectInvalidValue(valid, "/base/websocket/subscribe_timeout_ms", 86400001);
    ExpectInvalidValue(valid, "/binance/websocket/max_message_size_bytes", 0);
    ExpectInvalidValue(valid, "/base/http/max_response_body_size_bytes", -1);
    ExpectInvalidValue(valid, "/binance/reconnect/max_delay_ms", 24);
    ExpectInvalidValue(valid, "/base/reconnect/max_delay_ms", 34);
}

TEST_F(ConfigFile, AcceptsInclusiveNumericBounds)
{
    auto document = json::parse(valid_config);
    document.at_pointer("/binance/websocket/port") = 1;
    document.at_pointer("/base/http/port") = 65535;
    document.at_pointer("/base/http/connect_timeout_ms") = 1;
    document.at_pointer("/base/websocket/subscribe_timeout_ms") = 86400000;
    document.at_pointer("/binance/websocket/max_message_size_bytes") = 1;
    document.at_pointer("/base/http/max_response_body_size_bytes") =
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    document.at_pointer("/logging/max_files") = 200000;
    const auto options = Load(document);
    EXPECT_EQ(options.binance_endpoint.port, "1");
    EXPECT_EQ(options.base_endpoint.port, "65535");
    EXPECT_EQ(options.base_options.http_options.connect_timeout, 1ms);
    EXPECT_EQ(options.base_options.subscribe_timeout, 24h);
    EXPECT_EQ(options.binance_options.ws_options.max_message_size, 1u);
    EXPECT_EQ(options.base_options.http_options.max_response_body_size,
              std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(options.logging.max_files, 200000u);
}

TEST_F(ConfigFile, AcceptsConsoleOnlyLogging)
{
    auto document = json::parse(valid_config);
    document.at_pointer("/logging/console") = true;
    document.at_pointer("/logging/file") = nullptr;
    document.at_pointer("/logging/level") = "off";
    const auto options = Load(document);
    EXPECT_TRUE(options.logging.console);
    EXPECT_FALSE(options.logging.file.has_value());
    EXPECT_EQ(options.logging.level, spdlog::level::off);
}

TEST_F(ConfigFile, RejectsInvalidLoggingSettings)
{
    auto document = json::parse(valid_config);
    ExpectInvalidValue(document, "/logging/level", "verbose");
    ExpectInvalidValue(document, "/logging/console", 1);
    ExpectInvalidValue(document, "/logging/file", true);
    ExpectInvalidValue(document, "/logging/file", "");
    ExpectInvalidValue(document, "/logging/file", json::parse(R"("logs/a\u0000b.log")"));
    ExpectInvalidValue(document, "/logging/max_files", 200001);
    ExpectInvalidValue(document, "/logging/max_file_size_bytes", 0);
    document.at_pointer("/logging/file") = nullptr;
    ExpectInvalid(document, "/logging/console");
}

TEST_F(ConfigFile, AttributesEndpointErrorsToTheExactField)
{
    const auto valid = json::parse(valid_config);
    ExpectInvalidValue(valid, "/binance/websocket/host", "wss://localhost");
    ExpectInvalidValue(valid, "/base/http/host", "localhost:8545");
    ExpectInvalidValue(valid, "/base/websocket/target", "/bad path");
    ExpectInvalidValue(valid, "/base/http/target", "/rpc#fragment");
}

json::object publication_config()
{
    return {{"contract_address", "0x1111111111111111111111111111111111111111"},
            {"chain_id", 31337},
            {"private_key_env", "MM_TEST_UNSET_KEY"},
            {"symbol", "ETHUSDT"},
            {"gas_limit", 100000},
            {"max_fee_per_gas", 2000000000},
            {"max_priority_fee_per_gas", 1000000},
            {"max_quote_age_ms", 5000}};
}

TEST_F(ConfigFile, PublicationIsExplicitAndDoesNotReadThePrivateKey)
{
    auto document = json::parse(valid_config);
    document.as_object()["publication"] = nullptr;
    EXPECT_FALSE(Load(document).publication.has_value());

    document.as_object()["publication"] = publication_config();
    ExpectRequiredFields(document, "/publication");
    const auto options = Load(document).publication;
    if (!options) {
        FAIL() << "Missing publication options";
    }
    EXPECT_EQ(options->chain_id, 31337u);
    EXPECT_EQ(options->private_key_env, "MM_TEST_UNSET_KEY");
    EXPECT_EQ(options->max_quote_age, 5s);
    EXPECT_EQ(options->max_replacements, 3u);
    EXPECT_FALSE(options->pool.has_value());

    auto& publication = document.at("publication").as_object();
    publication["max_replacements"] = 0;
    publication["replacement_fee_cap_per_gas"] = 2500000000ULL;
    const auto limited = Load(document).publication;
    if (!limited) {
        FAIL() << "Missing publication options";
    }
    EXPECT_EQ(limited->max_replacements, 0u);
    EXPECT_EQ(limited->replacement_fee_cap_per_gas, 2500000000ULL);
    ExpectInvalidValue(document, "/publication/max_replacements", -1);
    ExpectInvalidValue(document, "/publication/replacement_fee_cap_per_gas", 1999999999);
    publication["private_key"] = "do-not-store-keys-in-json";
    ExpectInvalid(document, "/publication/private_key");
}

TEST_F(ConfigFile, RejectsInvalidPublicationSettings)
{
    auto document = json::parse(valid_config);
    document.as_object()["publication"] = publication_config();
    auto& settings = document.at("publication");
    settings.as_object()["max_priority_fee_per_gas"] = 2000000001;
    ExpectInvalid(document, "/publication");
    settings = publication_config();
    settings.as_object()["contract_address"] = "0x11";
    ExpectInvalid(document, "/publication");
}

TEST_F(ConfigFile, RequiresExplicitPoolParametersAndTheMatchingSymbol)
{
    auto document = json::parse(valid_config);
    document.as_object()["publication"] = publication_config();
    auto& publication = document.at("publication").as_object();
    publication["pool"] = json::object{
        {"spread_bps", 10}, {"max_volume_weth", "0.250000000000000001"}, {"ttl_seconds", 15}};
    ExpectInvalid(document, "/publication/symbol");
    publication["symbol"] = "ETHUSDC";
    const auto options = Load(document).publication;
    if (!options || !options->pool) {
        FAIL() << "Missing pool options";
    }
    EXPECT_EQ(options->pool->spread_bps, 10u);
    EXPECT_EQ(options->pool->max_volume_wei, 250000000000000001ULL);
    EXPECT_EQ(options->pool->ttl, 15s);
    ExpectRequiredFields(document, "/publication/pool");
    ExpectInvalidValue(document, "/publication/pool", nullptr);
    ExpectInvalidValue(document, "/publication/pool/spread_bps", 0);
    ExpectInvalidValue(document, "/publication/pool/spread_bps", 10001);
    ExpectInvalidValue(document, "/publication/pool/ttl_seconds", 0);
    ExpectInvalidValue(document, "/publication/pool/ttl_seconds", 86401);
    ExpectInvalidValue(document, "/publication/pool/max_volume_weth", 1);
    for (const auto* value :
         {"0", "-1", "0.0000000000000000001", "340282366920938463463.374607431768211456"}) {
        ExpectInvalidValue(document, "/publication/pool/max_volume_weth", value);
    }
    auto& pool = publication.at("pool").as_object();
    pool["spread_bps"] = 10000;
    pool["ttl_seconds"] = 86400;
    pool["max_volume_weth"] = "340282366920938463463.374607431768211455";
    EXPECT_NO_THROW(Load(document));
    pool["unexpected"] = 123;
    ExpectInvalid(document, "/publication/pool/unexpected");
}

TEST_F(ConfigFile, LoadsOptionalAccountAddress)
{
    auto document = json::parse(valid_config);
    document.at("base").as_object()["account_address"] = nullptr;
    EXPECT_FALSE(Load(document).base_account_address.has_value());
    document.at_pointer("/base/account_address") = "0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266";
    EXPECT_EQ(Load(document).base_account_address, "0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266");
    ExpectInvalidValue(document, "/base/account_address", "0x1");
    ExpectInvalidValue(document, "/base/account_address", 42);
}

} // namespace
