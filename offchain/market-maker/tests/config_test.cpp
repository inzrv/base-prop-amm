#include "config.hpp"

#include <gtest/gtest.h>

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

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
constexpr std::array number_paths{"/binance/websocket/port",
                                  "/binance/websocket/connect_timeout_ms",
                                  "/binance/websocket/idle_timeout_ms",
                                  "/binance/websocket/max_message_size_bytes",
                                  "/binance/reconnect/initial_delay_ms",
                                  "/binance/reconnect/max_delay_ms",
                                  "/base/http/port",
                                  "/base/http/connect_timeout_ms",
                                  "/base/http/request_timeout_ms",
                                  "/base/http/max_response_body_size_bytes",
                                  "/base/websocket/port",
                                  "/base/websocket/connect_timeout_ms",
                                  "/base/websocket/idle_timeout_ms",
                                  "/base/websocket/max_message_size_bytes",
                                  "/base/websocket/subscribe_timeout_ms",
                                  "/base/reconnect/initial_delay_ms",
                                  "/base/reconnect/max_delay_ms",
                                  "/logging/max_file_size_bytes",
                                  "/logging/max_files"};
constexpr std::array duration_paths{
    "/binance/websocket/connect_timeout_ms", "/binance/websocket/idle_timeout_ms",
    "/binance/reconnect/initial_delay_ms",   "/binance/reconnect/max_delay_ms",
    "/base/http/connect_timeout_ms",         "/base/http/request_timeout_ms",
    "/base/websocket/connect_timeout_ms",    "/base/websocket/idle_timeout_ms",
    "/base/websocket/subscribe_timeout_ms",  "/base/reconnect/initial_delay_ms",
    "/base/reconnect/max_delay_ms"};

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
    void SetUp() override
    {
        const auto pattern = (fs::temp_directory_path() / "market-maker-config-XXXXXX").string();
        std::vector<char> name(pattern.begin(), pattern.end());
        name.push_back('\0');
        const char* created = ::mkdtemp(name.data());
        ASSERT_NE(created, nullptr) << "Cannot create temporary directory: " << errno;
        directory_ = created;
        path_ = directory_ / "market-maker.json";
    }

    void TearDown() override
    {
        if (!directory_.empty()) {
            std::error_code ignored;
            fs::remove_all(directory_, ignored);
        }
    }

    void Write(std::string_view contents) const
    {
        std::ofstream output;
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output.open(path_, std::ios::binary | std::ios::trunc);
        output << contents;
        output.close();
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

    fs::path directory_;
    fs::path path_;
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
}

TEST(Config, LoadsShippedConfiguration)
{
    EXPECT_NO_THROW(config::load(MARKET_MAKER_TEST_CONFIG_FILE));
}

TEST_F(ConfigFile, RejectsMissingFilesAndDirectories)
{
    ExpectError(path_, "$");
    ExpectError(directory_, "$");
}

TEST_F(ConfigFile, RejectsUnreadableFile)
{
    Write(valid_config);
    fs::permissions(path_, fs::perms::none);
    if (std::ifstream probe(path_); probe.is_open()) {
        GTEST_SKIP() << "Current user can read files without read permissions";
    }
    ExpectError(path_, "$");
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

TEST_F(ConfigFile, RejectsUnknownFieldsAtEveryObjectLevel)
{
    for (const std::string pointer : object_paths) {
        SCOPED_TRACE(pointer);
        auto document = json::parse(valid_config);
        document.at_pointer(pointer).as_object()["unexpected"] = true;
        ExpectInvalid(document, pointer + "/unexpected");
    }
}

TEST_F(ConfigFile, RequiresEveryDeclaredField)
{
    for (const std::string pointer : {"/binance",
                                      "/binance/websocket",
                                      "/binance/reconnect",
                                      "/binance/websocket/host",
                                      "/binance/websocket/port",
                                      "/binance/websocket/target",
                                      "/binance/websocket/tls",
                                      "/binance/websocket/connect_timeout_ms",
                                      "/binance/websocket/idle_timeout_ms",
                                      "/binance/websocket/max_message_size_bytes",
                                      "/binance/reconnect/initial_delay_ms",
                                      "/binance/reconnect/max_delay_ms",
                                      "/base",
                                      "/base/http",
                                      "/base/http/host",
                                      "/base/http/port",
                                      "/base/http/target",
                                      "/base/http/tls",
                                      "/base/http/connect_timeout_ms",
                                      "/base/http/request_timeout_ms",
                                      "/base/http/max_response_body_size_bytes",
                                      "/base/websocket",
                                      "/base/websocket/host",
                                      "/base/websocket/port",
                                      "/base/websocket/target",
                                      "/base/websocket/tls",
                                      "/base/websocket/connect_timeout_ms",
                                      "/base/websocket/idle_timeout_ms",
                                      "/base/websocket/max_message_size_bytes",
                                      "/base/websocket/subscribe_timeout_ms",
                                      "/base/reconnect",
                                      "/base/reconnect/initial_delay_ms",
                                      "/base/reconnect/max_delay_ms",
                                      "/logging",
                                      "/logging/level",
                                      "/logging/console",
                                      "/logging/file",
                                      "/logging/max_file_size_bytes",
                                      "/logging/max_files"}) {
        SCOPED_TRACE(pointer);
        auto document = json::parse(valid_config);
        const auto separator = pointer.rfind('/');
        document.at_pointer(pointer.substr(0, separator))
            .as_object()
            .erase(pointer.substr(separator + 1));
        ExpectInvalid(document, pointer);
    }
}

TEST_F(ConfigFile, RequiresObjectsAtEverySchemaLevel)
{
    for (const std::string pointer : object_paths) {
        for (const std::string value : {"null", "[]", "true", "42", R"("object")"}) {
            SCOPED_TRACE(testing::Message() << pointer << " = " << value);
            auto document = json::parse(valid_config);
            document.at_pointer(pointer) = json::parse(value);
            ExpectInvalid(document, pointer);
        }
    }
}

TEST_F(ConfigFile, RejectsNonIntegerNumbersInsteadOfCoercingThem)
{
    for (const std::string pointer : number_paths) {
        for (const std::string value :
             {"true", "false", "1.0", "1.5", "1e3", R"("123")", "null", "[]", "{}"}) {
            SCOPED_TRACE(testing::Message() << pointer << " = " << value);
            auto document = json::parse(valid_config);
            document.at_pointer(pointer) = json::parse(value);
            ExpectInvalid(document, pointer);
        }
    }
}

TEST_F(ConfigFile, RequiresStringsAndAnActualBoolean)
{
    for (const std::string pointer :
         {"/binance/websocket/host", "/binance/websocket/target", "/base/http/host",
          "/base/http/target", "/base/websocket/host", "/base/websocket/target",
          "/logging/level"}) {
        for (const std::string value : {"true", "123", "null", "[]", "{}"}) {
            SCOPED_TRACE(testing::Message() << pointer << " = " << value);
            auto document = json::parse(valid_config);
            document.at_pointer(pointer) = json::parse(value);
            ExpectInvalid(document, pointer);
        }
    }
    for (const std::string pointer :
         {"/binance/websocket/tls", "/base/http/tls", "/base/websocket/tls", "/logging/console"}) {
        for (const std::string value : {R"("true")", "0", "1", "null", "[]", "{}"}) {
            SCOPED_TRACE(testing::Message() << pointer << " = " << value);
            auto document = json::parse(valid_config);
            document.at_pointer(pointer) = json::parse(value);
            ExpectInvalid(document, pointer);
        }
    }
}

TEST_F(ConfigFile, RejectsNonpositiveNumbersAndIntegerOverflow)
{
    for (const std::string pointer : number_paths) {
        for (const std::string value : {"0", "-1", "18446744073709551616"}) {
            SCOPED_TRACE(testing::Message() << pointer << " = " << value);
            auto document = json::parse(valid_config);
            document.at_pointer(pointer) = json::parse(value);
            ExpectInvalid(document, pointer);
        }
    }
}

TEST_F(ConfigFile, EnforcesPortTimeoutAndReconnectBounds)
{
    auto document = json::parse(valid_config);
    for (const std::string pointer :
         {"/binance/websocket/port", "/base/http/port", "/base/websocket/port"}) {
        SCOPED_TRACE(pointer);
        document = json::parse(valid_config);
        document.at_pointer(pointer) = 65536;
        ExpectInvalid(document, pointer);
    }
    for (const std::string pointer : duration_paths) {
        SCOPED_TRACE(pointer);
        document = json::parse(valid_config);
        document.at_pointer(pointer) = 86400001;
        ExpectInvalid(document, pointer);
    }
    document = json::parse(valid_config);
    document.at_pointer("/binance/reconnect/max_delay_ms") = 24;
    ExpectInvalid(document, "/binance/reconnect/max_delay_ms");
    document = json::parse(valid_config);
    document.at_pointer("/base/reconnect/max_delay_ms") = 34;
    ExpectInvalid(document, "/base/reconnect/max_delay_ms");
}

TEST_F(ConfigFile, AcceptsInclusiveNumericBounds)
{
    auto document = json::parse(valid_config);
    for (const auto* pointer : number_paths) {
        document.at_pointer(pointer) = 1;
    }
    Write(json::serialize(document));
    const auto minimum = config::load(path_);
    EXPECT_EQ(minimum.binance_endpoint.port, "1");
    EXPECT_EQ(minimum.binance_options.ws_options.connect_timeout, 1ms);
    EXPECT_EQ(minimum.binance_options.ws_options.idle_timeout, 1ms);
    EXPECT_EQ(minimum.binance_options.ws_options.max_message_size, 1u);
    EXPECT_EQ(minimum.binance_options.reconnect.initial_delay, 1ms);
    EXPECT_EQ(minimum.binance_options.reconnect.max_delay, 1ms);
    EXPECT_EQ(minimum.base_endpoint.port, "1");
    EXPECT_EQ(minimum.base_options.http_options.connect_timeout, 1ms);
    EXPECT_EQ(minimum.base_options.http_options.request_timeout, 1ms);
    EXPECT_EQ(minimum.base_options.http_options.max_response_body_size, 1u);
    EXPECT_EQ(minimum.base_ws_endpoint.port, "1");
    EXPECT_EQ(minimum.base_options.ws_options.connect_timeout, 1ms);
    EXPECT_EQ(minimum.base_options.ws_options.idle_timeout, 1ms);
    EXPECT_EQ(minimum.base_options.ws_options.max_message_size, 1u);
    EXPECT_EQ(minimum.base_options.subscribe_timeout, 1ms);
    EXPECT_EQ(minimum.base_options.reconnect.initial_delay, 1ms);
    EXPECT_EQ(minimum.base_options.reconnect.max_delay, 1ms);
    EXPECT_EQ(minimum.logging.max_file_size_bytes, 1u);
    EXPECT_EQ(minimum.logging.max_files, 1u);

    document.at_pointer("/binance/websocket/port") = 65535;
    document.at_pointer("/base/http/port") = 65535;
    document.at_pointer("/base/websocket/port") = 65535;
    for (const auto* pointer : duration_paths) {
        document.at_pointer(pointer) = 86400000;
    }
    document.at_pointer("/binance/websocket/max_message_size_bytes") =
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    document.at_pointer("/base/http/max_response_body_size_bytes") =
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    document.at_pointer("/base/websocket/max_message_size_bytes") =
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    document.at_pointer("/logging/max_file_size_bytes") =
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    document.at_pointer("/logging/max_files") = 200000;
    Write(json::serialize(document));
    const auto maximum = config::load(path_);
    EXPECT_EQ(maximum.binance_endpoint.port, "65535");
    EXPECT_EQ(maximum.binance_options.ws_options.connect_timeout, 24h);
    EXPECT_EQ(maximum.binance_options.ws_options.idle_timeout, 24h);
    EXPECT_EQ(maximum.binance_options.ws_options.max_message_size,
              std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(maximum.binance_options.reconnect.initial_delay, 24h);
    EXPECT_EQ(maximum.binance_options.reconnect.max_delay, 24h);
    EXPECT_EQ(maximum.base_endpoint.port, "65535");
    EXPECT_EQ(maximum.base_options.http_options.connect_timeout, 24h);
    EXPECT_EQ(maximum.base_options.http_options.request_timeout, 24h);
    EXPECT_EQ(maximum.base_options.http_options.max_response_body_size,
              std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(maximum.base_ws_endpoint.port, "65535");
    EXPECT_EQ(maximum.base_options.ws_options.connect_timeout, 24h);
    EXPECT_EQ(maximum.base_options.ws_options.idle_timeout, 24h);
    EXPECT_EQ(maximum.base_options.ws_options.max_message_size,
              std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(maximum.base_options.subscribe_timeout, 24h);
    EXPECT_EQ(maximum.base_options.reconnect.initial_delay, 24h);
    EXPECT_EQ(maximum.base_options.reconnect.max_delay, 24h);
    EXPECT_EQ(maximum.logging.max_file_size_bytes, std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(maximum.logging.max_files, 200000u);
}

TEST_F(ConfigFile, AcceptsConsoleOnlyLogging)
{
    auto document = json::parse(valid_config);
    document.at_pointer("/logging/console") = true;
    document.at_pointer("/logging/file") = nullptr;
    document.at_pointer("/logging/level") = "off";
    Write(json::serialize(document));
    const auto options = config::load(path_);
    EXPECT_TRUE(options.logging.console);
    EXPECT_FALSE(options.logging.file.has_value());
    EXPECT_EQ(options.logging.level, spdlog::level::off);
}

TEST_F(ConfigFile, RejectsInvalidLoggingSettings)
{
    for (const std::string level : {"", "verbose", "INFO", "warning", "err"}) {
        SCOPED_TRACE(level);
        auto document = json::parse(valid_config);
        document.at_pointer("/logging/level") = level;
        ExpectInvalid(document, "/logging/level");
    }
    for (const std::string file : {"true", "123", "[]", "{}", R"("")", R"("logs/a\u0000b.log")"}) {
        SCOPED_TRACE(file);
        auto document = json::parse(valid_config);
        document.at_pointer("/logging/file") = json::parse(file);
        ExpectInvalid(document, "/logging/file");
    }
    auto document = json::parse(valid_config);
    document.at_pointer("/logging/file") = nullptr;
    ExpectInvalid(document, "/logging/console");
    document = json::parse(valid_config);
    document.at_pointer("/logging/max_files") = 200001;
    ExpectInvalid(document, "/logging/max_files");
}

TEST_F(ConfigFile, RejectsMalformedHostsAndTargets)
{
    for (const std::string pointer :
         {"/binance/websocket/host", "/base/http/host", "/base/websocket/host"}) {
        for (const std::string host :
             {"", "wss://localhost", "local host", "[::1]", "localhost/path", "localhost\n"}) {
            SCOPED_TRACE(testing::Message() << pointer << " = " << host);
            auto document = json::parse(valid_config);
            document.at_pointer(pointer) = host;
            ExpectInvalid(document, pointer);
        }
    }
    for (const std::string pointer :
         {"/binance/websocket/target", "/base/http/target", "/base/websocket/target"}) {
        for (const std::string target :
             {"", "ws/stream", "/ws/stream#fragment", "/bad path", "/\r\n"}) {
            SCOPED_TRACE(testing::Message() << pointer << " = " << target);
            auto document = json::parse(valid_config);
            document.at_pointer(pointer) = target;
            ExpectInvalid(document, pointer);
        }
    }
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
    Write(json::serialize(document));
    EXPECT_FALSE(config::load(path_).publication.has_value());
    document.as_object()["publication"] = nullptr;
    Write(json::serialize(document));
    EXPECT_FALSE(config::load(path_).publication.has_value());
    document.as_object()["publication"] = publication_config();
    Write(json::serialize(document));
    const auto options = config::load(path_).publication;
    ASSERT_TRUE(options.has_value());
    EXPECT_EQ(options->chain_id, 31337u);
    EXPECT_EQ(options->private_key_env, "MM_TEST_UNSET_KEY");
    EXPECT_EQ(options->max_quote_age, 5s);
    EXPECT_EQ(options->max_replacements, 3u);
    EXPECT_FALSE(options->pool.has_value());
    for (const auto& entry : document.at("publication").as_object()) {
        auto missing = document;
        missing.at("publication").as_object().erase(entry.key());
        ExpectInvalid(missing, "/publication/" + std::string(entry.key()));
    }
    auto& publication = document.at("publication").as_object();
    publication["max_replacements"] = 0;
    publication["replacement_fee_cap_per_gas"] = 2500000000ULL;
    Write(json::serialize(document));
    const auto limited = config::load(path_).publication;
    ASSERT_TRUE(limited.has_value());
    EXPECT_EQ(limited->max_replacements, 0u);
    EXPECT_EQ(limited->replacement_fee_cap_per_gas, 2500000000ULL);
    for (const json::value& value : {json::value(-1), json::value(false), json::value(1.5)}) {
        auto invalid = document;
        invalid.at("publication").as_object()["max_replacements"] = value;
        ExpectInvalid(invalid, "/publication/max_replacements");
    }
    auto invalid = document;
    invalid.at("publication").as_object()["replacement_fee_cap_per_gas"] = 1999999999;
    ExpectInvalid(invalid, "/publication/replacement_fee_cap_per_gas");
    invalid = document;
    invalid.at("publication").as_object()["max_priority_fee_per_gas"] = 2000000001;
    ExpectInvalid(invalid, "/publication");
    invalid = document;
    invalid.at("publication").as_object()["contract_address"] = "0x11";
    ExpectInvalid(invalid, "/publication");
    invalid = std::move(document);
    invalid.at("publication").as_object()["private_key"] = "do-not-store-keys-in-json";
    ExpectInvalid(invalid, "/publication/private_key");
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
    Write(json::serialize(document));
    const auto options = config::load(path_).publication;
    ASSERT_TRUE(options.has_value());
    ASSERT_TRUE(options->pool.has_value());
    EXPECT_EQ(options->pool->spread_bps, 10u);
    EXPECT_EQ(options->pool->max_volume_weth, "0.250000000000000001");
    EXPECT_EQ(options->pool->ttl, 15s);

    for (const auto* field : {"spread_bps", "max_volume_weth", "ttl_seconds"}) {
        auto missing = document;
        missing.at_pointer("/publication/pool").as_object().erase(field);
        ExpectInvalid(missing, std::string("/publication/pool/") + field);
    }
    auto& pool = publication.at("pool").as_object();
    pool["unexpected"] = 123;
    ExpectInvalid(document, "/publication/pool/unexpected");
    pool.erase("unexpected");
    for (const auto* value : {"0", "10001", "1.5"}) {
        pool["spread_bps"] = json::parse(value);
        ExpectInvalid(document, "/publication/pool/spread_bps");
    }
    pool["spread_bps"] = 10000;
    for (const auto* value : {"0", "86401", "false"}) {
        pool["ttl_seconds"] = json::parse(value);
        ExpectInvalid(document, "/publication/pool/ttl_seconds");
    }
    pool["ttl_seconds"] = 86400;
    pool["max_volume_weth"] = 1;
    ExpectInvalid(document, "/publication/pool/max_volume_weth");
    for (const auto* value : {"", "0", "-1", "1.2.3", "1e2", ".1", "0.0000000000000000001",
                              "340282366920938463463.374607431768211456"}) {
        pool["max_volume_weth"] = value;
        ExpectInvalid(document, "/publication/pool/max_volume_weth");
    }
    pool["max_volume_weth"] = "340282366920938463463.374607431768211455";
    Write(json::serialize(document));
    EXPECT_NO_THROW(config::load(path_));
    publication["pool"] = nullptr;
    ExpectInvalid(document, "/publication/pool");
}

} // namespace

TEST_F(ConfigFile, LoadsOptionalAccountAddress)
{
    auto document = json::parse(valid_config);
    Write(json::serialize(document));
    EXPECT_FALSE(config::load(path_).base_account_address.has_value());
    document.at("base").as_object()["account_address"] = nullptr;
    Write(json::serialize(document));
    EXPECT_FALSE(config::load(path_).base_account_address.has_value());
    document.at("base").as_object()["account_address"] =
        "0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266";
    Write(json::serialize(document));
    EXPECT_EQ(config::load(path_).base_account_address,
              "0xf39fd6e51aad88f6f4ce6ab8827279cfffb92266");
}

TEST_F(ConfigFile, RejectsInvalidAccountAddress)
{
    for (const auto* invalid : {"", "0x1", "0Xf39fd6e51aad88f6f4ce6ab8827279cfffb92266",
                                "0xg39fd6e51aad88f6f4ce6ab8827279cfffb92266"}) {
        auto document = json::parse(valid_config);
        document.at("base").as_object()["account_address"] = invalid;
        ExpectInvalid(document, "/base/account_address");
    }
    auto document = json::parse(valid_config);
    document.at("base").as_object()["account_address"] = 42;
    ExpectInvalid(document, "/base/account_address");
}
