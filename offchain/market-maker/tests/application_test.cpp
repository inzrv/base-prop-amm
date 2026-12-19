#include "application.hpp"
#include "evm/encoding.hpp"
#include "evm/transaction.hpp"
#include "support/loopback.hpp"
#include "support/network.hpp"

#include <gtest/gtest.h>

#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/ostream_sink.h>

#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/json.hpp>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using asio::ip::tcp;
using market_maker::Application;
using market_maker::ApplicationOptions;
using namespace std::chrono_literals;

namespace {

namespace support = market_maker::test_support;
using support::drain_until_peer_closed;
using support::ping_and_expect_pong;
using support::read_request;

using ServerStream = websocket::stream<tcp::socket>;

constexpr char quote_message[] =
    R"({"u":100,"s":"ETHUSDT","b":"3456.123456789012345678","B":"2.50000000","a":"3456.20000000","A":"3.00000000"})";

class MessageObserver : public spdlog::sinks::base_sink<std::mutex> {
public:
    explicit MessageObserver(std::function<void(std::string_view)> observer)
        : observer_(std::move(observer))
    {
    }

private:
    void sink_it_(const spdlog::details::log_msg& message) override
    {
        observer_({message.payload.data(), message.payload.size()});
    }

    void flush_() override {}

    std::function<void(std::string_view)> observer_;
};

std::shared_ptr<spdlog::logger> test_logger(std::ostream& output,
                                            spdlog::level::level_enum level = spdlog::level::debug)
{
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
    auto logger = std::make_shared<spdlog::logger>("application", sink);
    logger->set_pattern("[%l] [%n] %v");
    logger->set_level(level);
    return logger;
}

void await_publication(std::future<void>& notification, Application& application)
{
    if (notification.wait_for(2s) != std::future_status::ready) {
        application.stop();
        throw std::runtime_error("Timed out waiting for the publication step");
    }
    notification.get();
}

ApplicationOptions test_options(const std::string& port)
{
    ApplicationOptions options;
    options.binance_endpoint = {"127.0.0.1", port, "/ws/ethusdt@bookTicker", false};
    options.base_endpoint = {"127.0.0.1", port, "/", false};
    options.base_ws_endpoint = {"127.0.0.1", port, "/", false};
    options.binance_options.ws_options.connect_timeout = 2s;
    options.binance_options.ws_options.idle_timeout = 2s;
    options.binance_options.reconnect.initial_delay = 1ms;
    options.binance_options.reconnect.max_delay = 4ms;
    options.base_options.ws_options.connect_timeout = 2s;
    options.base_options.ws_options.idle_timeout = 2s;
    options.base_options.subscribe_timeout = 2s;
    options.base_options.reconnect.initial_delay = 1ms;
    options.base_options.reconnect.max_delay = 4ms;
    return options;
}

void accept_feed(ServerStream& stream, std::string_view target = "/ws/ethusdt@bookTicker")
{
    const auto request = read_request(stream.next_layer());
    EXPECT_EQ(request.target(), target);
    EXPECT_TRUE(websocket::is_upgrade(request));
    stream.accept(request);
}

void accept_base_feed(ServerStream& stream, bool acknowledge = true)
{
    const auto request = read_request(stream.next_layer());
    EXPECT_EQ(request.target(), "/");
    EXPECT_TRUE(websocket::is_upgrade(request));
    stream.accept(request);
    beast::flat_buffer buffer;
    stream.read(buffer);
    const auto message = boost::json::parse(beast::buffers_to_string(buffer.data()));
    const auto& subscription = message.as_object();
    EXPECT_EQ(subscription.at("jsonrpc").as_string(), "2.0");
    EXPECT_EQ(subscription.at("id").as_int64(), 1);
    EXPECT_EQ(subscription.at("method").as_string(), "eth_subscribe");
    ASSERT_EQ(subscription.at("params").as_array().size(), 1u);
    EXPECT_EQ(subscription.at("params").as_array().front().as_string(), "newHeads");
    if (acknowledge) {
        stream.write(asio::buffer(std::string(R"({"jsonrpc":"2.0","id":1,"result":"0xfeed"})")));
    }
}

std::string block_message(const std::string& number, char hash, char parent,
                          const std::string& timestamp = "0x64")
{
    return R"({"jsonrpc":"2.0","method":"eth_subscription","params":{"subscription":"0xfeed","result":{"number":")" +
           number + R"(","hash":"0x)" + std::string(64, hash) + R"(","parentHash":"0x)" +
           std::string(64, parent) + R"(","timestamp":")" + timestamp + R"("}}})";
}

TEST(ApplicationLifecycle, StopBeforeRunPreventsStartupAndRunIsOneShot)
{
    std::ostringstream logs;
    Application application(test_options("1"), test_logger(logs));
    application.stop();
    EXPECT_EQ(application.run(), EXIT_SUCCESS);
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_FALSE(application.latest_block().has_value());
    EXPECT_FALSE(application.pending_publication().has_value());
    EXPECT_EQ(logs.str().find("[binance]"), std::string::npos);
    EXPECT_EQ(logs.str().find("[base]"), std::string::npos);
    EXPECT_EQ(logs.str().find("[error]"), std::string::npos);
    EXPECT_EQ(logs.str().find("Publication "), std::string::npos);
    EXPECT_THROW(application.run(), std::logic_error);
}

class ApplicationLoopback : public support::LoopbackTest {
protected:
    void SetUp() override
    {
        LoopbackTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        OpenListener(base_acceptor_, base_port_);
    }

    ApplicationOptions options() const
    {
        auto result = test_options(port_);
        result.base_ws_endpoint.port = base_port_;
        return result;
    }

    void WithFeeds(const std::function<void(ServerStream&, ServerStream&)>& server_action,
                   const std::function<void()>& client_action)
    {
        WithServer(
            [&] {
                ServerStream binance(acceptor_.accept());
                accept_feed(binance, binance_target_);
                ServerStream base(base_acceptor_.accept());
                accept_base_feed(base);
                server_action(binance, base);
            },
            client_action);
    }

    tcp::acceptor base_acceptor_{server_context_};
    std::string base_port_;
    std::string binance_target_ = "/ws/ethusdt@bookTicker";
};

TEST_F(ApplicationLoopback, StoresQuoteOnRunThreadAndClearsItOnStop)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    const auto run_thread = std::this_thread::get_id();
    bool inspected = false;
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(stream);
            asio::post(application.executor(), [&] {
                EXPECT_EQ(std::this_thread::get_id(), run_thread);
                if (const auto& quote = application.latest_quote(); quote.has_value()) {
                    EXPECT_EQ(quote->symbol, "ETHUSDT");
                    EXPECT_EQ(quote->update_id, 100u);
                    EXPECT_EQ(quote->bid_price, "3456.123456789012345678");
                    EXPECT_EQ(quote->ask_quantity, "3.00000000");
                    inspected = true;
                } else {
                    ADD_FAILURE() << "Received quote was not retained";
                }
                application.stop();
            });
            drain_until_peer_closed(stream.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(inspected);
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_NE(logs.str().find("[debug] [binance] ETHUSDT bid=3456.123456789012345678"),
              std::string::npos);
    EXPECT_NE(logs.str().find("[info] [binance]"), std::string::npos);
    EXPECT_EQ(logs.str().find("Publication "), std::string::npos);
    EXPECT_FALSE(application.pending_publication().has_value());
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, PublicationUsesLatestQuoteWhenBlockArrives)
{
    std::ostringstream logs;
    std::promise<void> processed;
    auto processing = processed.get_future();
    bool observed = false;
    auto logger = test_logger(logs);
    logger->sinks().push_back(std::make_shared<MessageObserver>([&](std::string_view message) {
        if (!observed && message.starts_with("Publication deferred: block=100 ")) {
            observed = true;
            processed.set_value();
        }
    }));
    Application application(options(), logger);
    WithFeeds(
        [&](ServerStream& binance, ServerStream& base) {
            binance.write(asio::buffer(std::string(quote_message)));
            auto next_quote = boost::json::parse(quote_message);
            next_quote.as_object()["u"] = 101;
            binance.write(asio::buffer(boost::json::serialize(next_quote)));
            ping_and_expect_pong(binance);
            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            await_publication(processing, application);

            // A newer quote is retained but must not start another block-driven step.
            next_quote.as_object()["u"] = 102;
            binance.write(asio::buffer(boost::json::serialize(next_quote)));
            ping_and_expect_pong(binance);
            application.stop();
            drain_until_peer_closed(binance.next_layer());
            drain_until_peer_closed(base.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(observed);
    EXPECT_FALSE(application.pending_publication().has_value());
    const auto output = logs.str();
    const auto marker = "[debug] [application] Publication deferred: block=100 hash=0x" +
                        std::string(64, 'a') +
                        " symbol=ETHUSDT update=101 "
                        "reason=publication is disabled";
    const auto first_step = output.find(marker);
    ASSERT_NE(first_step, std::string::npos);
    EXPECT_EQ(output.find("[application] Publication ", first_step + marker.size()),
              std::string::npos);
    EXPECT_EQ(output.find("[error]"), std::string::npos);
}

TEST_F(ApplicationLoopback, PublicationSkipsBlockWithoutQuote)
{
    std::ostringstream logs;
    std::promise<void> processed;
    auto processing = processed.get_future();
    bool observed = false;
    auto logger = test_logger(logs);
    logger->sinks().push_back(std::make_shared<MessageObserver>([&](std::string_view message) {
        if (!observed && message.starts_with("Publication skipped: block=100 ")) {
            observed = true;
            processed.set_value();
        }
    }));
    Application application(options(), logger);
    WithFeeds(
        [&](ServerStream& binance, ServerStream& base) {
            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            await_publication(processing, application);
            application.stop();
            drain_until_peer_closed(binance.next_layer());
            drain_until_peer_closed(base.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(observed);
    EXPECT_FALSE(application.pending_publication().has_value());
    EXPECT_NE(logs.str().find("Publication skipped: block=100 hash=0x" + std::string(64, 'a') +
                              " reason=no quote"),
              std::string::npos);
    EXPECT_EQ(logs.str().find("Publication deferred:"), std::string::npos);
    EXPECT_EQ(logs.str().find("[error]"), std::string::npos);
}

TEST_F(ApplicationLoopback, PublicationIgnoresExactDuplicateAndProcessesReplacementHeader)
{
    std::ostringstream logs;
    std::promise<void> original_processed;
    std::promise<void> replacement_processed;
    std::promise<void> duplicate_inspected;
    auto original = original_processed.get_future();
    auto replacement = replacement_processed.get_future();
    auto inspection = duplicate_inspected.get_future();
    std::size_t original_steps = 0;
    std::size_t replacement_steps = 0;
    const auto original_message =
        "Publication deferred: block=100 hash=0x" + std::string(64, 'a') + " ";
    const auto replacement_message =
        "Publication deferred: block=100 hash=0x" + std::string(64, 'b') + " ";
    auto logger = test_logger(logs);
    logger->sinks().push_back(std::make_shared<MessageObserver>([&](std::string_view message) {
        if (message.starts_with(original_message) && ++original_steps == 1) {
            original_processed.set_value();
        }
        if (message.starts_with(replacement_message) && ++replacement_steps == 1) {
            replacement_processed.set_value();
        }
    }));
    Application application(options(), logger);
    WithFeeds(
        [&](ServerStream& binance, ServerStream& base) {
            binance.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(binance);
            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            await_publication(original, application);

            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            ping_and_expect_pong(base);
            asio::post(application.executor(), [&] {
                EXPECT_EQ(original_steps, 1u);
                duplicate_inspected.set_value();
            });
            await_publication(inspection, application);

            base.write(asio::buffer(block_message("0x64", 'b', '9')));
            await_publication(replacement, application);
            application.stop();
            drain_until_peer_closed(binance.next_layer());
            drain_until_peer_closed(base.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_EQ(original_steps, 1u);
    EXPECT_EQ(replacement_steps, 1u);
    EXPECT_FALSE(application.pending_publication().has_value());
    EXPECT_NE(logs.str().find("[warning] [base] Block discontinuity:"), std::string::npos);
    EXPECT_EQ(logs.str().find("[error]"), std::string::npos);
}

TEST_F(ApplicationLoopback, InvalidatesQuoteBeforeReconnecting)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    std::promise<void> inspected_first_quote;
    auto inspection = inspected_first_quote.get_future();
    bool invalidated = false;
    WithServer(
        [&] {
            {
                ServerStream stream(acceptor_.accept());
                accept_feed(stream);
                stream.write(asio::buffer(std::string(quote_message)));
                ping_and_expect_pong(stream);
                asio::post(application.executor(), [&] {
                    EXPECT_TRUE(application.latest_quote().has_value());
                    inspected_first_quote.set_value();
                });
                inspection.get();
                stream.close(websocket::close_code::normal);
            }
            auto socket = acceptor_.accept();
            EXPECT_TRUE(websocket::is_upgrade(read_request(socket)));
            asio::post(application.executor(), [&] {
                invalidated = !application.latest_quote().has_value();
                application.stop();
            });
            drain_until_peer_closed(socket);
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(invalidated);
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, FatalGatewayErrorClearsQuoteAndReturnsFailure)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs, spdlog::level::info));
    std::promise<void> quote_inspected;
    auto inspection = quote_inspected.get_future();
    bool retained = false;
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(stream);
            asio::post(application.executor(), [&] {
                retained = application.latest_quote().has_value();
                quote_inspected.set_value();
            });
            inspection.get();
            stream.write(asio::buffer(std::string("not-json")));
            drain_until_peer_closed(stream.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_FAILURE); });
    EXPECT_TRUE(retained);
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_EQ(logs.str().find("ETHUSDT bid="), std::string::npos);
    EXPECT_EQ(logs.str().find("[debug]"), std::string::npos);
    EXPECT_NE(logs.str().find("[warning] [binance]"), std::string::npos);
    EXPECT_NE(logs.str().find("[error] [application] Application failed:"), std::string::npos);
    EXPECT_NE(logs.str().find("Invalid Binance JSON:"), std::string::npos);
}

TEST_F(ApplicationLoopback, StopCancelsPendingWebSocketHandshake)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    WithPeer(
        [&](tcp::socket socket) {
            EXPECT_TRUE(websocket::is_upgrade(read_request(socket)));
            // Stop from the server thread while the upgrade response is outstanding.
            application.stop();
            drain_until_peer_closed(socket);
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_EQ(logs.str().find("ETHUSDT bid="), std::string::npos);
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, HandlerFailureCancelsPendingReadAndReturnsFailure)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(stream);
            asio::post(application.executor(),
                       [] { throw std::runtime_error("Price processing failed"); });
            drain_until_peer_closed(stream.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_FAILURE); });
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_NE(logs.str().find("ETHUSDT bid="), std::string::npos);
    EXPECT_NE(logs.str().find("Price processing failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, SigintCancelsPendingWebSocketRead)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(stream);
            EXPECT_EQ(std::raise(SIGINT), 0);
            drain_until_peer_closed(stream.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_NE(logs.str().find("ETHUSDT bid="), std::string::npos);
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, StoresBlockAndQuoteOnRunThreadAndClearsBothOnStop)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    const auto run_thread = std::this_thread::get_id();
    const auto started_at = std::chrono::steady_clock::now();
    bool inspected = false;
    WithFeeds(
        [&](ServerStream& binance, ServerStream& base) {
            binance.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(binance);
            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            ping_and_expect_pong(base);
            asio::post(application.executor(), [&] {
                EXPECT_EQ(std::this_thread::get_id(), run_thread);
                EXPECT_TRUE(application.latest_quote().has_value());
                if (const auto& block = application.latest_block(); block.has_value()) {
                    EXPECT_EQ(block->number, 100u);
                    EXPECT_EQ(block->hash, "0x" + std::string(64, 'a'));
                    EXPECT_EQ(block->parent_hash, "0x" + std::string(64, '9'));
                    EXPECT_EQ(block->timestamp, 100u);
                    EXPECT_GE(block->received_at, started_at);
                    EXPECT_LE(block->received_at, std::chrono::steady_clock::now());
                    inspected = true;
                } else {
                    ADD_FAILURE() << "Received block was not retained";
                }
                application.stop();
            });
            drain_until_peer_closed(binance.next_layer());
            drain_until_peer_closed(base.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(inspected);
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_FALSE(application.latest_block().has_value());
    EXPECT_NE(logs.str().find("[debug] [base] Block number=100"), std::string::npos);
    EXPECT_NE(logs.str().find("[info] [base] connected"), std::string::npos);
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, BaseProtocolFailureCancelsBinanceAndClearsBothFeeds)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    WithFeeds(
        [&](ServerStream& binance, ServerStream& base) {
            binance.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(binance);
            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            ping_and_expect_pong(base);
            base.write(asio::buffer(std::string("not-json")));
            drain_until_peer_closed(base.next_layer());
            drain_until_peer_closed(binance.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_FAILURE); });
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_FALSE(application.latest_block().has_value());
    EXPECT_NE(logs.str().find("[debug] [base] Block number=100"), std::string::npos);
    EXPECT_NE(logs.str().find("[warning] [base]"), std::string::npos);
    EXPECT_NE(logs.str().find("[error] [application] Application failed:"), std::string::npos);
}

TEST_F(ApplicationLoopback, BinanceProtocolFailureCancelsBaseAndClearsBothFeeds)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    WithFeeds(
        [&](ServerStream& binance, ServerStream& base) {
            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            ping_and_expect_pong(base);
            binance.write(asio::buffer(std::string("not-json")));
            drain_until_peer_closed(binance.next_layer());
            drain_until_peer_closed(base.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_FAILURE); });
    EXPECT_FALSE(application.latest_block().has_value());
    EXPECT_NE(logs.str().find("[debug] [base] Block number=100"), std::string::npos);
    EXPECT_NE(logs.str().find("Invalid Binance JSON:"), std::string::npos);
}

TEST_F(ApplicationLoopback, StopCancelsPendingBaseSubscriptionAndBinanceRead)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    WithServer(
        [&] {
            ServerStream binance(acceptor_.accept());
            accept_feed(binance);
            ping_and_expect_pong(binance);
            ServerStream base(base_acceptor_.accept());
            accept_base_feed(base, false);
            application.stop();
            drain_until_peer_closed(base.next_layer());
            drain_until_peer_closed(binance.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_FALSE(application.latest_block().has_value());
    EXPECT_EQ(logs.str().find("[info] [base] connected"), std::string::npos);
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, DeliversGapAndReorgHeadersWithDiscontinuityWarnings)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    bool inspected = false;
    WithFeeds(
        [&](ServerStream& binance, ServerStream& base) {
            base.write(asio::buffer(block_message("0x64", 'a', '9')));
            base.write(asio::buffer(block_message("0x65", 'b', 'a')));
            base.write(asio::buffer(block_message("0x65", 'b', 'a')));
            base.write(asio::buffer(block_message("0x67", 'c', 'd')));
            base.write(asio::buffer(block_message("0x66", 'e', 'b')));
            ping_and_expect_pong(base);
            asio::post(application.executor(), [&] {
                if (const auto& block = application.latest_block(); block.has_value()) {
                    EXPECT_EQ(block->number, 102u);
                    EXPECT_EQ(block->hash, "0x" + std::string(64, 'e'));
                    inspected = true;
                } else {
                    ADD_FAILURE() << "Reorg header was not retained";
                }
                application.stop();
            });
            drain_until_peer_closed(base.next_layer());
            drain_until_peer_closed(binance.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(inspected);
    const auto output = logs.str();
    const auto first_warning = output.find("[warning] [base] Block discontinuity:");
    ASSERT_NE(first_warning, std::string::npos);
    const auto second_warning =
        output.find("[warning] [base] Block discontinuity:", first_warning + 1);
    ASSERT_NE(second_warning, std::string::npos);
    EXPECT_EQ(output.find("[warning] [base] Block discontinuity:", second_warning + 1),
              std::string::npos);
}

TEST_F(ApplicationLoopback, InvalidatesBlockBeforeResubscribing)
{
    std::ostringstream logs;
    Application application(options(), test_logger(logs));
    std::promise<void> block_inspected;
    auto inspection = block_inspected.get_future();
    bool invalidated = false;
    WithServer(
        [&] {
            ServerStream binance(acceptor_.accept());
            accept_feed(binance);
            {
                ServerStream base(base_acceptor_.accept());
                accept_base_feed(base);
                base.write(asio::buffer(block_message("0x64", 'a', '9')));
                ping_and_expect_pong(base);
                asio::post(application.executor(), [&] {
                    EXPECT_TRUE(application.latest_block().has_value());
                    block_inspected.set_value();
                });
                inspection.get();
                base.close(websocket::close_code::normal);
            }
            ServerStream base(base_acceptor_.accept());
            accept_base_feed(base, false);
            asio::post(application.executor(), [&] {
                invalidated = !application.latest_block().has_value();
                application.stop();
            });
            drain_until_peer_closed(base.next_layer());
            drain_until_peer_closed(binance.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(invalidated);
    EXPECT_FALSE(application.latest_block().has_value());
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

class ApplicationPublishing : public ApplicationLoopback {
protected:
    static constexpr auto test_address = "0x7e5f4552091a69125d5dfcb7b8c2659029395bdf";

    void SetUp() override
    {
        ApplicationLoopback::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        OpenListener(http_acceptor_, http_port_);
        if (const auto* old = std::getenv("MM_TEST_PRIVATE_KEY")) {
            previous_key_ = old;
        }
        ASSERT_EQ(::setenv("MM_TEST_PRIVATE_KEY",
                           "0x0000000000000000000000000000000000000000000000000000000000000001", 1),
                  0);
    }

    void TearDown() override
    {
        if (previous_key_) {
            ::setenv("MM_TEST_PRIVATE_KEY", previous_key_->c_str(), 1);
        } else {
            ::unsetenv("MM_TEST_PRIVATE_KEY");
        }
    }

    ApplicationOptions publishing_options() const
    {
        auto result = options();
        result.binance_endpoint.target = binance_target_;
        result.base_endpoint.port = http_port_;
        result.base_options.http_options.request_timeout = 2s;
        result.publication = market_maker::publication::Options{
            .contract_address = "0x1111111111111111111111111111111111111111",
            .chain_id = 31337,
            .private_key_env = "MM_TEST_PRIVATE_KEY",
            .symbol = quote_symbol_,
        };
        return result;
    }

    boost::json::object Read(tcp::socket& socket, std::string_view method)
    {
        auto request = boost::json::parse(read_request(socket).body()).as_object();
        EXPECT_EQ(request.at("method").as_string(), method);
        return request;
    }

    void Respond(tcp::socket& socket, const boost::json::object& request, boost::json::value result)
    {
        http::response<http::string_body> response{http::status::ok, 11};
        response.body() = boost::json::serialize(boost::json::object{
            {"jsonrpc", "2.0"}, {"id", request.at("id")}, {"result", std::move(result)}});
        response.prepare_payload();
        http::write(socket, response);
    }

    void Reply(tcp::socket& socket, std::string_view method, boost::json::value result)
    {
        Respond(socket, Read(socket, method), std::move(result));
    }

    void VerifyPublisher(tcp::socket& socket)
    {
        Reply(socket, "eth_getTransactionCount", "0x7");
        Reply(socket, "eth_chainId", "0x7a69");
        Reply(
            socket, "eth_call",
            boost::json::value("0x" + std::string(24, '0') + std::string(test_address).substr(2)));
        Reply(socket, "eth_call", boost::json::value("0x" + std::string(63, '0') + "8"));
    }

    void Quote(ServerStream& binance, std::uint64_t update)
    {
        auto quote = boost::json::parse(quote_message);
        quote.as_object()["s"] = quote_symbol_;
        quote.as_object()["u"] = update;
        quote.as_object()["b"] = std::to_string(update);
        quote.as_object()["a"] = std::to_string(update + 2);
        binance.write(asio::buffer(boost::json::serialize(quote)));
        ping_and_expect_pong(binance);
    }

    std::string Submission(tcp::socket& socket, Application& application, std::uint64_t nonce,
                           std::uint64_t update, std::size_t attempt_count = 1, bool respond = true)
    {
        const auto request = Read(socket, "eth_sendRawTransaction");
        std::promise<std::string> inspected;
        auto inspection = inspected.get_future();
        asio::post(application.executor(), [&] {
            const auto& pending = application.pending_publication();
            if (!pending || pending->attempts.size() != attempt_count) {
                ADD_FAILURE() << "Submission was not retained before the RPC await";
                inspected.set_value("");
                return;
            }
            const auto& attempt = pending->attempts.back();
            EXPECT_EQ(pending->nonce, nonce);
            EXPECT_EQ(attempt.source_quote.update_id, update);
            EXPECT_EQ(attempt.signed_transaction, request.at("params").as_array()[0].as_string());
            inspected.set_value(attempt.transaction_hash);
        });
        const auto hash = inspection.get();
        if (respond) {
            Respond(socket, request, boost::json::value(hash));
        }
        return hash;
    }

    boost::json::value Receipt(const std::string& hash, bool succeeded)
    {
        return boost::json::object{{"transactionHash", hash},
                                   {"blockHash", "0x" + std::string(64, 'c')},
                                   {"blockNumber", "0x66"},
                                   {"status", succeeded ? "0x1" : "0x0"}};
    }

    void ReplyReceipt(tcp::socket& socket, const std::string& hash, boost::json::value result)
    {
        const auto request = Read(socket, "eth_getTransactionReceipt");
        EXPECT_EQ(request.at("params").as_array()[0].as_string(), hash);
        Respond(socket, request, std::move(result));
    }

    void RejectSubmission(tcp::socket& socket, std::string_view message)
    {
        const auto request = Read(socket, "eth_sendRawTransaction");
        http::response<http::string_body> response{http::status::ok, 11};
        response.body() = boost::json::serialize(boost::json::object{
            {"jsonrpc", "2.0"},
            {"id", request.at("id")},
            {"error", boost::json::object{{"code", -32000}, {"message", message}}}});
        response.prepare_payload();
        http::write(socket, response);
    }

    void
    WithPublishing(Application& application,
                   const std::function<void(ServerStream&, ServerStream&, tcp::socket&)>& action,
                   int expected = EXIT_SUCCESS)
    {
        WithFeeds(
            [&](ServerStream& binance, ServerStream& base) {
                struct StopOnExit {
                    Application& application;
                    ~StopOnExit()
                    {
                        application.stop();
                    }
                } cleanup{application};
                Quote(binance, 100);
                base.write(asio::buffer(block_message("0x64", 'a', '9')));
                auto socket = http_acceptor_.accept();
                action(binance, base, socket);
            },
            [&] { EXPECT_EQ(application.run(), expected); });
    }

    tcp::acceptor http_acceptor_{server_context_};
    std::string http_port_;
    std::string quote_symbol_ = "ETHUSDT";
    std::optional<std::string> previous_key_;
};

TEST_F(ApplicationPublishing, UnchangedQuoteWaitsForReceiptAndUsesLatestQuoteAfterRpcWaits)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    WithPublishing(application,
                   [&](ServerStream& binance, ServerStream& base, tcp::socket& socket) {
                       VerifyPublisher(socket);
                       const auto nonce_request = Read(socket, "eth_getTransactionCount");
                       EXPECT_EQ(nonce_request.at("params").as_array()[1], "pending");
                       Quote(binance, 101); // Arrives during the pending nonce RPC.
                       Respond(socket, nonce_request, "0x7");
                       const auto first = Submission(socket, application, 7, 101);
                       base.write(asio::buffer(block_message("0x65", 'b', 'a')));
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       // The next RPC must belong to the next head, not a second submission.
                       base.write(asio::buffer(block_message("0x66", 'c', 'b')));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       Quote(binance, 102);
                       ReplyReceipt(socket, first, Receipt(first, true));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       Submission(socket, application, 8, 102, 1, false);
                       // Cancellation after writing the request must retain its signed bytes/hash.
                       application.stop();
                       drain_until_peer_closed(socket);
                   });
    ASSERT_TRUE(application.pending_publication().has_value());
    EXPECT_EQ(application.pending_publication()->nonce, 8u);
    EXPECT_NE(logs.str().find("Publication included: block=102 nonce=7"), std::string::npos);
}

TEST_F(ApplicationPublishing, LostResponseRetainsOriginalHashAcrossReplacements)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    std::string first;
    WithPublishing(application,
                   [&](ServerStream& binance, ServerStream& base, tcp::socket& socket) {
                       VerifyPublisher(socket);
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       first = Submission(socket, application, 7, 100, 1, false);
                       socket.close();
                       Quote(binance, 101);
                       base.write(asio::buffer(block_message("0x65", 'b', 'a')));
                       auto reconnected = http_acceptor_.accept();
                       const auto nonce = Read(reconnected, "eth_getTransactionCount");
                       EXPECT_EQ(nonce.at("params").as_array()[1], "0x65");
                       Quote(binance, 102);
                       Respond(reconnected, nonce, "0x7");
                       Submission(reconnected, application, 7, 102, 2);
                       Quote(binance, 103);
                       base.write(asio::buffer(block_message("0x66", 'c', 'b')));
                       Reply(reconnected, "eth_getTransactionCount", "0x7");
                       Submission(reconnected, application, 7, 103, 3, false);
                       application.stop();
                       drain_until_peer_closed(reconnected);
                   });
    ASSERT_TRUE(application.pending_publication().has_value());
    const auto& attempts = application.pending_publication()->attempts;
    ASSERT_EQ(attempts.size(), 3u);
    EXPECT_EQ(attempts.front().transaction_hash, first);
    EXPECT_EQ(attempts[1].fees.max_fee_per_gas, 2'200'000'000u);
    EXPECT_EQ(attempts[1].fees.max_priority_fee_per_gas, 1'100'000u);
    EXPECT_EQ(attempts[2].fees.max_fee_per_gas, 2'420'000'000u);
    EXPECT_EQ(attempts[2].fees.max_priority_fee_per_gas, 1'210'000u);
    EXPECT_EQ(application.pending_publication()->nonce, 7u);
    EXPECT_NE(logs.str().find("Publication submission uncertain:"), std::string::npos);
}

TEST_F(ApplicationPublishing, EarlierAttemptWinsAfterReplacementAndDelayedReceipts)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    WithPublishing(application,
                   [&](ServerStream& binance, ServerStream& base, tcp::socket& socket) {
                       VerifyPublisher(socket);
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       const auto first = Submission(socket, application, 7, 100);
                       Quote(binance, 101);
                       base.write(asio::buffer(block_message("0x65", 'b', 'a')));
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       const auto replacement = Submission(socket, application, 7, 101, 2);
                       EXPECT_NE(first, replacement);

                       base.write(asio::buffer(block_message("0x66", 'c', 'b')));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       ReplyReceipt(socket, replacement, nullptr);
                       ReplyReceipt(socket, first, nullptr);
                       // A consumed nonce alone must not trigger another submission.
                       base.write(asio::buffer(block_message("0x67", 'd', 'c')));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       ReplyReceipt(socket, replacement, nullptr);
                       ReplyReceipt(socket, first, Receipt(first, true));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       Submission(socket, application, 8, 101, 1, false);
                       application.stop();
                       drain_until_peer_closed(socket);
                   });
    const auto& next = application.pending_publication();
    ASSERT_TRUE(next.has_value());
    ASSERT_EQ(next->attempts.size(), 1u);
    EXPECT_EQ(next->attempts.front().fees.max_fee_per_gas, 2'000'000'000u);
    EXPECT_EQ(next->attempts.front().fees.max_priority_fee_per_gas, 1'000'000u);
    EXPECT_NE(logs.str().find("Publication awaiting receipt:"), std::string::npos);
}

TEST_F(ApplicationPublishing, NonceTooLowDuringReplacementStillConfirmsOriginal)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    WithPublishing(application,
                   [&](ServerStream& binance, ServerStream& base, tcp::socket& socket) {
                       VerifyPublisher(socket);
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       const auto first = Submission(socket, application, 7, 100);
                       Quote(binance, 101);
                       base.write(asio::buffer(block_message("0x65", 'b', 'a')));
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       RejectSubmission(socket, "nonce too low: next nonce 8, tx nonce 7");
                       base.write(asio::buffer(block_message("0x66", 'c', 'b')));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       Reply(socket, "eth_getTransactionReceipt", nullptr);
                       ReplyReceipt(socket, first, Receipt(first, true));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       Submission(socket, application, 8, 101, 1, false);
                       application.stop();
                       drain_until_peer_closed(socket);
                   });
    EXPECT_NE(logs.str().find("Replacement rejected:"), std::string::npos);
    EXPECT_NE(logs.str().find("Publication included: block=102 nonce=7"), std::string::npos);
}

TEST_F(ApplicationPublishing, FeeCapPreventsReplacementButAllowsConfirmation)
{
    std::ostringstream logs;
    auto options = publishing_options();
    ASSERT_TRUE(options.publication.has_value());
    options.publication->replacement_fee_cap_per_gas = 2'199'999'999;
    std::promise<void> skipped;
    auto notification = skipped.get_future();
    auto logger = test_logger(logs);
    logger->sinks().push_back(std::make_shared<MessageObserver>([&](std::string_view message) {
        if (message.find("reason=fee cap") != std::string_view::npos) {
            skipped.set_value();
        }
    }));
    Application application(std::move(options), logger);
    WithPublishing(application,
                   [&](ServerStream& binance, ServerStream& base, tcp::socket& socket) {
                       VerifyPublisher(socket);
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       const auto first = Submission(socket, application, 7, 100);
                       Quote(binance, 101);
                       base.write(asio::buffer(block_message("0x65", 'b', 'a')));
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       await_publication(notification, application);
                       base.write(asio::buffer(block_message("0x66", 'c', 'b')));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       ReplyReceipt(socket, first, Receipt(first, true));
                       Reply(socket, "eth_getTransactionCount", "0x8");
                       Submission(socket, application, 8, 101, 1, false);
                       application.stop();
                       drain_until_peer_closed(socket);
                   });
}

TEST_F(ApplicationPublishing, RevertedReceiptStopsWithoutAdvancingNonce)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    WithPublishing(
        application,
        [&](ServerStream&, ServerStream& base, tcp::socket& socket) {
            VerifyPublisher(socket);
            Reply(socket, "eth_getTransactionCount", "0x7");
            const auto hash = Submission(socket, application, 7, 100);
            base.write(asio::buffer(block_message("0x66", 'c', 'b')));
            Reply(socket, "eth_getTransactionCount", "0x8");
            Reply(socket, "eth_getTransactionReceipt", Receipt(hash, false));
            drain_until_peer_closed(socket);
        },
        EXIT_FAILURE);
    ASSERT_TRUE(application.pending_publication().has_value());
    EXPECT_EQ(application.pending_publication()->nonce, 7u);
    EXPECT_NE(logs.str().find("PriceFeed transaction reverted"), std::string::npos);
}

class PoolPublishing : public ApplicationPublishing {
protected:
    ApplicationOptions pool_options()
    {
        binance_target_ = "/ws/ethusdc@bookTicker";
        quote_symbol_ = "ETHUSDC";
        auto settings = publishing_options();
        settings.publication.value().pool = market_maker::publication::PoolOptions{
            .spread_bps = 10, .max_volume_wei = 1'000'000'000'000'000'000ULL, .ttl = 10s};
        return settings;
    }

    void VerifyPoolPublisher(tcp::socket& socket, std::uint64_t current_id)
    {
        VerifyPublisher(socket);
        const auto call = Read(socket, "eth_call");
        EXPECT_EQ(call.at("params").as_array()[0].as_object().at("data").as_string(),
                  market_maker::evm::keccak256("quote()").substr(0, 10));
        auto id = market_maker::evm::format_quantity_u64(current_id).substr(2);
        id.insert(0, 64 - id.size(), '0');
        Respond(socket, call, boost::json::value("0x" + id + std::string(4 * 64, '0')));
    }
};

TEST_F(PoolPublishing, SkipsQuoteAlreadyStoredAtStartup)
{
    std::ostringstream logs;
    std::promise<void> skipped;
    auto notification = skipped.get_future();
    auto logger = test_logger(logs);
    logger->sinks().push_back(std::make_shared<MessageObserver>([&](std::string_view message) {
        if (message.find("reason=quote already processed") != std::string_view::npos) {
            skipped.set_value();
        }
    }));
    Application application(pool_options(), logger);
    WithPublishing(application,
                   [&](ServerStream& binance, ServerStream& base, tcp::socket& socket) {
                       VerifyPoolPublisher(socket, 100);
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       await_publication(notification, application);
                       Quote(binance, 101);
                       base.write(asio::buffer(block_message("0x65", 'b', 'a')));
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       Reply(socket, "eth_getTransactionCount", "0x7");
                       Submission(socket, application, 7, 101, 1, false);
                       application.stop();
                       drain_until_peer_closed(socket);
                   });
}

class DelayedPoolReceipt : public PoolPublishing, public testing::WithParamInterface<bool> {};

TEST_P(DelayedPoolReceipt, ClassifiesRevertUsingInclusionTimeInsteadOfLatestHead)
{
    const bool expired_at_inclusion = GetParam();
    std::ostringstream logs;
    Application application(pool_options(), test_logger(logs));
    WithPublishing(
        application,
        [&](ServerStream&, ServerStream& base, tcp::socket& socket) {
            VerifyPoolPublisher(socket, 0);
            Reply(socket, "eth_getTransactionCount", "0x7");
            const auto hash = Submission(socket, application, 7, 100);

            // The quote was sent at t=100. Only the later head (t=120) is guaranteed
            // to be past its deadline when the indexed receipt becomes available.
            const auto included_at = expired_at_inclusion ? "0x70" : "0x66";
            base.write(asio::buffer(block_message("0x66", 'c', 'b', included_at)));
            Reply(socket, "eth_getTransactionCount", "0x8");
            ReplyReceipt(socket, hash, nullptr);
            base.write(asio::buffer(block_message("0x67", 'd', 'c', "0x78")));
            Reply(socket, "eth_getTransactionCount", "0x8");
            ReplyReceipt(socket, hash, Receipt(hash, false));
            const auto block = Read(socket, "eth_getBlockByHash");
            const auto block_hash = "0x" + std::string(64, 'c');
            EXPECT_EQ(block.at("params").as_array(), (boost::json::array{block_hash, false}));
            Respond(socket, block,
                    boost::json::object{{"hash", block_hash}, {"timestamp", included_at}});
            if (expired_at_inclusion) {
                const auto nonce = Read(socket, "eth_getTransactionCount");
                EXPECT_EQ(nonce.at("params").as_array()[1], "pending");
                application.stop();
            }
            drain_until_peer_closed(socket);
        },
        expired_at_inclusion ? EXIT_SUCCESS : EXIT_FAILURE);
    EXPECT_EQ(application.pending_publication().has_value(), !expired_at_inclusion);
    EXPECT_NE(logs.str().find(expired_at_inclusion ? "Publication reverted after expiry:"
                                                   : "FixedPricePool transaction reverted"),
              std::string::npos);
}

INSTANTIATE_TEST_SUITE_P(Expiry, DelayedPoolReceipt, testing::Bool());

TEST_F(ApplicationPublishing, RejectsWrongChainBeforeAnySubmission)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    WithPublishing(
        application,
        [&](ServerStream&, ServerStream&, tcp::socket& socket) {
            Reply(socket, "eth_getTransactionCount", "0x7");
            Reply(socket, "eth_chainId", "0x1");
            drain_until_peer_closed(socket);
        },
        EXIT_FAILURE);
    EXPECT_FALSE(application.pending_publication().has_value());
    EXPECT_NE(logs.str().find("chain ID does not match"), std::string::npos);
}

TEST_F(ApplicationPublishing, RejectsWrongPublisherBeforeAnySubmission)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    WithPublishing(
        application,
        [&](ServerStream&, ServerStream&, tcp::socket& socket) {
            Reply(socket, "eth_getTransactionCount", "0x7");
            Reply(socket, "eth_chainId", "0x7a69");
            Reply(socket, "eth_call", boost::json::value("0x" + std::string(64, '0')));
            drain_until_peer_closed(socket);
        },
        EXIT_FAILURE);
    EXPECT_FALSE(application.pending_publication().has_value());
    EXPECT_NE(logs.str().find("publisher does not match"), std::string::npos);
}

TEST_F(ApplicationPublishing, StaleQuoteDoesNotProduceATransaction)
{
    std::ostringstream logs;
    auto settings = publishing_options();
    ASSERT_TRUE(settings.publication.has_value());
    settings.publication->max_quote_age = 1ms;
    std::promise<void> skipped;
    auto notification = skipped.get_future();
    auto logger = test_logger(logs);
    logger->sinks().push_back(std::make_shared<MessageObserver>([&](std::string_view message) {
        if (message.find("reason=stale quote") != std::string_view::npos) {
            skipped.set_value();
        }
    }));
    Application application(std::move(settings), logger);
    WithPublishing(application, [&](ServerStream&, ServerStream&, tcp::socket& socket) {
        VerifyPublisher(socket);
        const auto request = Read(socket, "eth_getTransactionCount");
        std::this_thread::sleep_for(5ms);
        Respond(socket, request, "0x7");
        await_publication(notification, application);
    });
    EXPECT_FALSE(application.pending_publication().has_value());
}

TEST_F(ApplicationPublishing, NodeRejectionStopsAndRetainsTheAttempt)
{
    std::ostringstream logs;
    Application application(publishing_options(), test_logger(logs));
    WithPublishing(
        application,
        [&](ServerStream&, ServerStream&, tcp::socket& socket) {
            VerifyPublisher(socket);
            Reply(socket, "eth_getTransactionCount", "0x7");
            RejectSubmission(socket, "nonce too low");
            drain_until_peer_closed(socket);
        },
        EXIT_FAILURE);
    ASSERT_TRUE(application.pending_publication().has_value());
    EXPECT_EQ(application.pending_publication()->nonce, 7u);
    EXPECT_NE(logs.str().find("nonce too low"), std::string::npos);
}

} // namespace
