#include "application.hpp"

#include <gtest/gtest.h>

#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/ostream_sink.h>

#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/json.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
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

http::request<http::string_body> read_request(tcp::socket& socket)
{
    beast::flat_buffer buffer;
    http::request<http::string_body> request;
    http::read(socket, buffer, request);
    return request;
}

void accept_feed(ServerStream& stream)
{
    const auto request = read_request(stream.next_layer());
    EXPECT_EQ(request.target(), "/ws/ethusdt@bookTicker");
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

std::string block_message(const std::string& number, char hash, char parent)
{
    return R"({"jsonrpc":"2.0","method":"eth_subscription","params":{"subscription":"0xfeed","result":{"number":")" +
           number + R"(","hash":"0x)" + std::string(64, hash) + R"(","parentHash":"0x)" +
           std::string(64, parent) + R"(","timestamp":"0x64"}}})";
}

void expect_peer_closed(tcp::socket& socket)
{
    std::array<char, 1024> bytes{};
    beast::error_code error;
    while (!error) {
        socket.read_some(asio::buffer(bytes), error);
    }
    EXPECT_TRUE(error == asio::error::eof || error == asio::error::connection_reset)
        << error.message();
}

void ping_and_expect_pong(ServerStream& stream)
{
    stream.ping(websocket::ping_data("probe"));
    // A pong after a quote proves that its callback returned and the next read started.
    std::array<unsigned char, 2> header{};
    asio::read(stream.next_layer(), asio::buffer(header));
    ASSERT_EQ(header[0], 0x8a);
    ASSERT_EQ(header[1], 0x85);
    std::array<unsigned char, 9> payload{};
    asio::read(stream.next_layer(), asio::buffer(payload));
    std::string pong;
    for (std::size_t i = 0; i < 5; ++i) {
        pong.push_back(static_cast<char>(payload[4 + i] ^ payload[i % 4]));
    }
    EXPECT_EQ(pong, "probe");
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

class ApplicationLoopback : public testing::Test {
protected:
    void SetUp() override
    {
        beast::error_code error;
        try {
            acceptor_.open(tcp::v4());
            acceptor_.bind({asio::ip::address_v4::loopback(), 0});
            acceptor_.listen(asio::socket_base::max_listen_connections);
            base_acceptor_.open(tcp::v4());
            base_acceptor_.bind({asio::ip::address_v4::loopback(), 0});
            base_acceptor_.listen(asio::socket_base::max_listen_connections);
        } catch (const boost::system::system_error& failure) {
            error = failure.code();
        }
        if (error.value() == EPERM || error.value() == EACCES) {
            GTEST_SKIP() << "Loopback sockets unavailable: " << error.message();
        }
        ASSERT_FALSE(error) << error.message();
        port_ = std::to_string(acceptor_.local_endpoint().port());
        base_port_ = std::to_string(base_acceptor_.local_endpoint().port());
    }

    ApplicationOptions options() const
    {
        auto result = test_options(port_);
        result.base_ws_endpoint.port = base_port_;
        return result;
    }

    void WithServer(const std::function<void()>& server_action,
                    const std::function<void()>& client_action)
    {
        std::exception_ptr server_failure;
        std::thread server([&] {
            try {
                server_action();
            } catch (...) {
                server_failure = std::current_exception();
            }
        });
        std::exception_ptr client_failure;
        try {
            client_action();
        } catch (...) {
            client_failure = std::current_exception();
        }
        // CTest's per-case timeout bounds blocked I/O on regressions.
        server.join();
        EXPECT_NO_THROW({
            if (server_failure) {
                std::rethrow_exception(server_failure);
            }
        });
        EXPECT_NO_THROW({
            if (client_failure) {
                std::rethrow_exception(client_failure);
            }
        });
    }

    void WithPeer(const std::function<void(tcp::socket)>& server_action,
                  const std::function<void()>& client_action)
    {
        WithServer([&] { server_action(acceptor_.accept()); }, client_action);
    }

    void WithFeeds(const std::function<void(ServerStream&, ServerStream&)>& server_action,
                   const std::function<void()>& client_action)
    {
        WithServer(
            [&] {
                ServerStream binance(acceptor_.accept());
                accept_feed(binance);
                ServerStream base(base_acceptor_.accept());
                accept_base_feed(base);
                server_action(binance, base);
            },
            client_action);
    }

    asio::io_context server_context_;
    tcp::acceptor acceptor_{server_context_};
    tcp::acceptor base_acceptor_{server_context_};
    std::string port_;
    std::string base_port_;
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
            expect_peer_closed(stream.next_layer());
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
            expect_peer_closed(binance.next_layer());
            expect_peer_closed(base.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(observed);
    EXPECT_FALSE(application.pending_publication().has_value());
    const auto output = logs.str();
    const auto marker = "[debug] [application] Publication deferred: block=100 hash=0x" +
                        std::string(64, 'a') +
                        " symbol=ETHUSDT update=101 "
                        "reason=transaction publishing is not implemented";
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
            expect_peer_closed(binance.next_layer());
            expect_peer_closed(base.next_layer());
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
            expect_peer_closed(binance.next_layer());
            expect_peer_closed(base.next_layer());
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
            expect_peer_closed(socket);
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
            expect_peer_closed(stream.next_layer());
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
            expect_peer_closed(socket);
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
            expect_peer_closed(stream.next_layer());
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
            expect_peer_closed(stream.next_layer());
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
            expect_peer_closed(binance.next_layer());
            expect_peer_closed(base.next_layer());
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
            expect_peer_closed(base.next_layer());
            expect_peer_closed(binance.next_layer());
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
            expect_peer_closed(binance.next_layer());
            expect_peer_closed(base.next_layer());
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
            expect_peer_closed(base.next_layer());
            expect_peer_closed(binance.next_layer());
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
            expect_peer_closed(base.next_layer());
            expect_peer_closed(binance.next_layer());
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
            expect_peer_closed(base.next_layer());
            expect_peer_closed(binance.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_TRUE(invalidated);
    EXPECT_FALSE(application.latest_block().has_value());
    EXPECT_EQ(logs.str().find("failed"), std::string::npos);
}

} // namespace
