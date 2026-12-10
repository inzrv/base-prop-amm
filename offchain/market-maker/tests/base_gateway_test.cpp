#include "chains/base/base_gateway.hpp"
#include "gateways/events.hpp"
#include "chains/base/rpc_error.hpp"

#include <gtest/gtest.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
namespace json = boost::json;
using asio::ip::tcp;
using market_maker::chains::base::BaseEvent;
using market_maker::chains::base::BaseGateway;
using market_maker::chains::base::BaseGatewayOptions;
using market_maker::evm::BlockHeader;
using market_maker::gateways::ConnectionEvent;
using market_maker::gateways::GatewayState;
using market_maker::network::HttpEndpoint;
using market_maker::network::WsEndpoint;
using namespace std::chrono_literals;

namespace {

using ServerStream = websocket::stream<tcp::socket>;

std::string acknowledgement(const std::string& subscription = "first-subscription")
{
    return R"({"jsonrpc":"2.0","id":1,"result":")" + subscription + R"("})";
}

std::string notification(const std::string& subscription = "first-subscription",
                         const std::string& number = "0x64", char hash_digit = 'a')
{
    return R"({"jsonrpc":"2.0","method":"eth_subscription","params":{"subscription":")" +
           subscription + R"(","result":{"number":")" + number + R"(","hash":"0x)" +
           std::string(64, hash_digit) + R"(","parentHash":"0x)" + std::string(64, 'b') +
           R"(","timestamp":"0x6553f100","extra":"ignored"}}})";
}

BaseGatewayOptions test_options()
{
    BaseGatewayOptions options;
    options.http_options.connect_timeout = 2s;
    options.ws_options.connect_timeout = 2s;
    options.ws_options.idle_timeout = 2s;
    options.subscribe_timeout = 2s;
    options.reconnect.initial_delay = 1ms;
    options.reconnect.max_delay = 4ms;
    return options;
}

void run_gateway(asio::io_context& context, BaseGateway& gateway)
{
    std::exception_ptr failure;
    bool completed = false;
    context.restart();
    asio::co_spawn(context, gateway.run(), [&](std::exception_ptr error) {
        failure = error;
        completed = true;
    });
    // Drain cancelled subscription timers as well as the gateway coroutine.
    context.run();
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!completed) {
        throw std::logic_error("Gateway completion handler was not called");
    }
}

void accept_subscription(ServerStream& stream)
{
    beast::flat_buffer buffer;
    http::request<http::string_body> request;
    http::read(stream.next_layer(), buffer, request);
    EXPECT_EQ(request.target(), "/base-ws");
    EXPECT_TRUE(websocket::is_upgrade(request));
    stream.accept(request);
    stream.read(buffer);
    EXPECT_TRUE(stream.got_text());
    EXPECT_EQ(
        json::parse(beast::buffers_to_string(buffer.data())),
        json::parse(R"({"jsonrpc":"2.0","id":1,"method":"eth_subscribe","params":["newHeads"]})"));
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
    // A pong proves that subscription/message callbacks finished and receive resumed.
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

void deny_upgrade(tcp::socket& socket)
{
    beast::flat_buffer buffer;
    http::request<http::string_body> request;
    http::read(socket, buffer, request);
    http::response<http::string_body> response{http::status::forbidden, 11};
    response.body() = "Block feed access denied";
    response.keep_alive(false);
    response.prepare_payload();
    http::write(socket, response);
}

void record_state(const BaseEvent& event, std::vector<GatewayState>& states)
{
    if (const auto* connection = std::get_if<ConnectionEvent>(&event)) {
        states.push_back(connection->state);
    }
}

TEST(BaseGatewayValidation, RejectsInvalidOptionsAndMissingHandler)
{
    const HttpEndpoint http_endpoint{"127.0.0.1", "80", "/", false};
    const WsEndpoint ws_endpoint{"127.0.0.1", "80", "/base-ws", false};
    const auto handler = [](BaseEvent) {};
    EXPECT_THROW(BaseGateway(http_endpoint, ws_endpoint, {}), std::invalid_argument);
    for (const auto delay : {0ms, -1ms}) {
        auto options = test_options();
        options.reconnect.initial_delay = delay;
        EXPECT_THROW(BaseGateway(http_endpoint, ws_endpoint, handler, options),
                     std::invalid_argument);
        options = test_options();
        options.subscribe_timeout = delay;
        EXPECT_THROW(BaseGateway(http_endpoint, ws_endpoint, handler, options),
                     std::invalid_argument);
    }
    auto options = test_options();
    options.reconnect.max_delay = 0ms;
    EXPECT_THROW(BaseGateway(http_endpoint, ws_endpoint, handler, options), std::invalid_argument);
    BaseGateway gateway(http_endpoint, ws_endpoint, handler, test_options());
    EXPECT_FALSE(gateway.is_running());
    EXPECT_FALSE(gateway.is_connected());
    gateway.stop();
    gateway.stop();
    EXPECT_FALSE(gateway.is_running());
}

class BaseGatewayLoopback : public testing::Test {
protected:
    void SetUp() override
    {
        beast::error_code error;
        try {
            acceptor_.open(tcp::v4());
            acceptor_.bind({asio::ip::address_v4::loopback(), 0});
            acceptor_.listen(asio::socket_base::max_listen_connections);
        } catch (const boost::system::system_error& failure) {
            error = failure.code();
        }
        if (error.value() == EPERM || error.value() == EACCES) {
            GTEST_SKIP() << "Loopback sockets unavailable: " << error.message();
        }
        ASSERT_FALSE(error) << error.message();
        port_ = std::to_string(acceptor_.local_endpoint().port());
    }

    WsEndpoint ws_endpoint() const
    {
        return {"127.0.0.1", port_, "/base-ws", false};
    }

    HttpEndpoint http_endpoint() const
    {
        // run() must not open the HTTP transport until an explicit connect().
        return {"127.0.0.1", "1", "/", false};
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

    asio::io_context server_context_;
    tcp::acceptor acceptor_{server_context_};
    std::string port_;
};

TEST_F(BaseGatewayLoopback, SubscribesAndDeliversOwningHeadersOnTheRunThread)
{
    std::vector<BlockHeader> blocks;
    std::vector<GatewayState> states;
    const auto started = std::chrono::steady_clock::now();
    const auto run_thread = std::this_thread::get_id();
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            stream.write(asio::buffer(acknowledgement()));
            stream.write(asio::buffer(notification()));
            // Same/lower heights and gaps must reach the consumer for reconciliation.
            stream.write(asio::buffer(notification("first-subscription", "0x64", 'c')));
            stream.write(asio::buffer(notification("first-subscription", "0x63", 'd')));
            stream.write(asio::buffer(notification("first-subscription", "0x69", 'e')));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BaseGateway gateway(
                http_endpoint(), ws_endpoint(),
                [&](BaseEvent event) {
                    EXPECT_EQ(std::this_thread::get_id(), run_thread);
                    EXPECT_TRUE(gateway.is_running());
                    EXPECT_FALSE(gateway.is_connected());
                    record_state(event, states);
                    if (auto* block = std::get_if<BlockHeader>(&event)) {
                        blocks.push_back(std::move(*block));
                        if (blocks.size() == 4) {
                            gateway.stop();
                        }
                    }
                },
                test_options());
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    ASSERT_EQ(blocks.size(), 4u);
    EXPECT_EQ(blocks[0].number, 100u);
    EXPECT_EQ(blocks[0].hash, "0x" + std::string(64, 'a'));
    EXPECT_EQ(blocks[0].parent_hash, "0x" + std::string(64, 'b'));
    EXPECT_EQ(blocks[0].timestamp, 1700000000u);
    EXPECT_EQ(blocks[1].number, 100u);
    EXPECT_EQ(blocks[1].hash, "0x" + std::string(64, 'c'));
    EXPECT_EQ(blocks[2].number, 99u);
    EXPECT_EQ(blocks[3].number, 105u);
    EXPECT_GE(blocks.front().received_at, started);
    EXPECT_LE(blocks.back().received_at, std::chrono::steady_clock::now());
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::stopped}));
}

class BaseGatewayReconnect : public BaseGatewayLoopback,
                             public testing::WithParamInterface<bool> {};

TEST_P(BaseGatewayReconnect, ReconnectsAndUsesTheNewSubscriptionId)
{
    std::vector<GatewayState> states;
    std::vector<BlockHeader> blocks;
    WithServer(
        [&] {
            {
                ServerStream stream(acceptor_.accept());
                accept_subscription(stream);
                stream.write(asio::buffer(acknowledgement()));
                stream.write(asio::buffer(notification()));
                if (GetParam()) {
                    stream.close(websocket::close_code::normal);
                } else {
                    stream.next_layer().shutdown(tcp::socket::shutdown_send);
                    stream.next_layer().close();
                }
            }
            ServerStream stream(acceptor_.accept());
            accept_subscription(stream);
            stream.write(asio::buffer(acknowledgement("second-subscription")));
            stream.write(asio::buffer(notification("second-subscription", "0x66", 'c')));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BaseGateway gateway(
                http_endpoint(), ws_endpoint(),
                [&](BaseEvent event) {
                    record_state(event, states);
                    if (auto* block = std::get_if<BlockHeader>(&event)) {
                        blocks.push_back(std::move(*block));
                        if (blocks.size() == 2) {
                            gateway.stop();
                        }
                    }
                },
                test_options());
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    ASSERT_EQ(blocks.size(), 2u);
    EXPECT_EQ(blocks[0].number, 100u);
    EXPECT_EQ(blocks[1].number, 102u);
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::disconnected, GatewayState::connecting,
                                   GatewayState::connected, GatewayState::stopped}));
}

INSTANTIATE_TEST_SUITE_P(ConnectionLoss, BaseGatewayReconnect, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                             return info.param ? "CloseFrame" : "TransportLoss";
                         });

enum class StopPhase { handshake, subscription, receive, backoff };

class BaseGatewayStop : public BaseGatewayLoopback,
                        public testing::WithParamInterface<StopPhase> {};

TEST_P(BaseGatewayStop, StopCancelsPendingOperationsAndDrainsTimers)
{
    asio::io_context context;
    std::vector<GatewayState> states;
    auto options = test_options();
    options.subscribe_timeout = 1min;
    options.reconnect.initial_delay = 1min;
    options.reconnect.max_delay = 1min;
    BaseGateway gateway(
        http_endpoint(), ws_endpoint(),
        [&](BaseEvent event) {
            record_state(event, states);
            if (const auto* connection = std::get_if<ConnectionEvent>(&event);
                connection && connection->state == GatewayState::disconnected) {
                asio::post(context, [&] { gateway.stop(); });
            }
        },
        options);
    WithPeer(
        [&](tcp::socket socket) {
            if (GetParam() == StopPhase::handshake) {
                beast::flat_buffer buffer;
                http::request<http::string_body> request;
                http::read(socket, buffer, request);
                EXPECT_TRUE(websocket::is_upgrade(request));
                asio::post(context, [&] { gateway.stop(); });
                expect_peer_closed(socket);
                return;
            }
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            if (GetParam() != StopPhase::subscription) {
                stream.write(asio::buffer(acknowledgement()));
                ping_and_expect_pong(stream);
            }
            if (GetParam() == StopPhase::backoff) {
                stream.close(websocket::close_code::normal);
            } else {
                asio::post(context, [&] { gateway.stop(); });
                expect_peer_closed(stream.next_layer());
            }
        },
        [&] { run_gateway(context, gateway); });
    EXPECT_FALSE(gateway.is_running());
    std::vector<GatewayState> expected{GatewayState::connecting};
    if (GetParam() == StopPhase::receive || GetParam() == StopPhase::backoff) {
        expected.push_back(GatewayState::connected);
    }
    if (GetParam() == StopPhase::backoff) {
        expected.push_back(GatewayState::disconnected);
    }
    expected.push_back(GatewayState::stopped);
    EXPECT_EQ(states, expected);
}

INSTANTIATE_TEST_SUITE_P(PendingOperations, BaseGatewayStop,
                         testing::Values(StopPhase::handshake, StopPhase::subscription,
                                         StopPhase::receive, StopPhase::backoff),
                         [](const testing::TestParamInfo<StopPhase>& info) {
                             switch (info.param) {
                             case StopPhase::handshake:
                                 return "Handshake";
                             case StopPhase::subscription:
                                 return "Subscription";
                             case StopPhase::receive:
                                 return "Receive";
                             case StopPhase::backoff:
                                 return "Backoff";
                             }
                             return "Unknown";
                         });

TEST_F(BaseGatewayLoopback, SubscriptionAcknowledgementHasAnIndependentDeadline)
{
    asio::io_context context;
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    auto options = test_options();
    options.subscribe_timeout = 25ms;
    options.ws_options.idle_timeout = 1min;
    BaseGateway gateway(
        http_endpoint(), ws_endpoint(),
        [&](BaseEvent event) {
            record_state(event, states);
            if (auto* connection = std::get_if<ConnectionEvent>(&event);
                connection && connection->state == GatewayState::disconnected) {
                failures.push_back(std::move(*connection));
                gateway.stop();
            }
        },
        options);
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            expect_peer_closed(stream.next_layer());
        },
        [&] { run_gateway(context, gateway); });
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().error, asio::error::timed_out);
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::disconnected,
                                   GatewayState::stopped}));
}

TEST_F(BaseGatewayLoopback, ExternalCancellationDrainsSubscriptionTimerBeforeDestruction)
{
    asio::io_context context;
    asio::cancellation_signal cancellation;
    auto gateway = std::make_unique<BaseGateway>(
        http_endpoint(), ws_endpoint(), [](BaseEvent) {}, test_options());
    bool completed = false;
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            asio::post(context, [&] { cancellation.emit(asio::cancellation_type::terminal); });
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::co_spawn(
                context, gateway->run(),
                asio::bind_cancellation_slot(cancellation.slot(), [&](std::exception_ptr failure) {
                    completed = true;
                    EXPECT_FALSE(gateway->is_running());
                    // No deadline callback may refer to this object after completion.
                    gateway.reset();
                    ASSERT_TRUE(failure);
                    try {
                        std::rethrow_exception(failure);
                    } catch (const boost::system::system_error& error) {
                        EXPECT_EQ(error.code(), asio::error::operation_aborted);
                    }
                }));
            context.run();
        });
    EXPECT_TRUE(completed);
    EXPECT_FALSE(gateway);
}

TEST_F(BaseGatewayLoopback, StopFromConnectedCallbackAllowsExplicitRestart)
{
    asio::io_context context;
    std::vector<GatewayState> states;
    BaseGateway gateway(
        http_endpoint(), ws_endpoint(),
        [&](BaseEvent event) {
            record_state(event, states);
            if (const auto* connection = std::get_if<ConnectionEvent>(&event);
                connection && connection->state == GatewayState::connected) {
                gateway.stop();
            }
        },
        test_options());
    WithServer(
        [&] {
            for (unsigned i = 0; i < 2; ++i) {
                ServerStream stream(acceptor_.accept());
                accept_subscription(stream);
                stream.write(asio::buffer(acknowledgement()));
                expect_peer_closed(stream.next_layer());
            }
        },
        [&] {
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::stopped, GatewayState::connecting,
                                   GatewayState::connected, GatewayState::stopped}));
}

TEST_F(BaseGatewayLoopback, ConcurrentRunIsRejectedWithoutDisruptingActiveRun)
{
    asio::io_context context;
    std::exception_ptr duplicate_failure;
    std::promise<void> duplicate_finished;
    auto duplicate_completion = duplicate_finished.get_future();
    unsigned blocks = 0;
    std::vector<GatewayState> states;
    BaseGateway gateway(
        http_endpoint(), ws_endpoint(),
        [&](BaseEvent event) {
            record_state(event, states);
            if (std::holds_alternative<BlockHeader>(event)) {
                ++blocks;
                gateway.stop();
            }
        },
        test_options());
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            stream.write(asio::buffer(acknowledgement()));
            ping_and_expect_pong(stream);
            asio::post(context, [&] {
                asio::co_spawn(context, gateway.run(), [&](std::exception_ptr error) {
                    duplicate_failure = error;
                    duplicate_finished.set_value();
                });
            });
            duplicate_completion.get();
            stream.write(asio::buffer(notification()));
            expect_peer_closed(stream.next_layer());
        },
        [&] { run_gateway(context, gateway); });
    ASSERT_TRUE(duplicate_failure);
    EXPECT_THROW(std::rethrow_exception(duplicate_failure), std::logic_error);
    EXPECT_EQ(blocks, 1u);
    EXPECT_EQ(std::count(states.begin(), states.end(), GatewayState::connecting), 1);
}

struct InvalidMessage {
    const char* name;
    bool after_ack;
    std::string payload;
    bool binary = false;
};

class BaseGatewayProtocolFailure : public BaseGatewayLoopback,
                                   public testing::WithParamInterface<InvalidMessage> {};

TEST_P(BaseGatewayProtocolFailure, FailsWithoutReconnecting)
{
    const auto& invalid = GetParam();
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    unsigned connection_attempts = 0;
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            if (invalid.after_ack) {
                stream.write(asio::buffer(acknowledgement()));
            }
            stream.binary(invalid.binary);
            stream.write(asio::buffer(invalid.payload));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BaseGateway gateway(
                http_endpoint(), ws_endpoint(),
                [&](BaseEvent event) {
                    record_state(event, states);
                    EXPECT_FALSE(std::holds_alternative<BlockHeader>(event));
                    if (auto* connection = std::get_if<ConnectionEvent>(&event)) {
                        if (connection->state == GatewayState::connecting &&
                            ++connection_attempts > 1) {
                            gateway.stop();
                            ADD_FAILURE() << "Protocol failure triggered a reconnect";
                        }
                        if (connection->state == GatewayState::disconnected) {
                            failures.push_back(std::move(*connection));
                        }
                    }
                },
                test_options());
            EXPECT_THROW(run_gateway(context, gateway), std::runtime_error);
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(connection_attempts, 1u);
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().error,
              boost::system::errc::make_error_code(boost::system::errc::protocol_error));
    EXPECT_FALSE(failures.front().message.empty());
    std::vector<GatewayState> expected{GatewayState::connecting};
    if (invalid.after_ack) {
        expected.push_back(GatewayState::connected);
    }
    expected.push_back(GatewayState::disconnected);
    EXPECT_EQ(states, expected);
}

INSTANTIATE_TEST_SUITE_P(
    InvalidMessages, BaseGatewayProtocolFailure,
    testing::Values(
        InvalidMessage{
            "RpcRejected", false,
            R"({"jsonrpc":"2.0","id":1,"error":{"code":-32601,"message":"Subscriptions disabled"}})"},
        InvalidMessage{"WrongRequestId", false,
                       R"({"jsonrpc":"2.0","id":2,"result":"first-subscription"})"},
        InvalidMessage{"MalformedAcknowledgement", false, "not-json"},
        InvalidMessage{"BinaryAcknowledgement", false, acknowledgement(), true},
        InvalidMessage{"MalformedNotification", true, "not-json"},
        InvalidMessage{"WrongSubscriptionId", true, notification("other-subscription")},
        InvalidMessage{"BinaryNotification", true, notification(), true}),
    [](const testing::TestParamInfo<InvalidMessage>& info) { return info.param.name; });

TEST_F(BaseGatewayLoopback, SubscriptionRpcErrorPreservesCodeAndDataWithoutReconnect)
{
    asio::io_context context;
    unsigned connection_attempts = 0;
    BaseGateway gateway(
        http_endpoint(), ws_endpoint(),
        [&](BaseEvent event) {
            if (const auto* connection = std::get_if<ConnectionEvent>(&event);
                connection && connection->state == GatewayState::connecting &&
                ++connection_attempts > 1) {
                gateway.stop();
                ADD_FAILURE() << "RPC rejection triggered a reconnect";
            }
        },
        test_options());
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            const std::string response =
                R"({"jsonrpc":"2.0","id":1,"error":{"code":-32601,"message":"Subscriptions disabled","data":{"reason":"disabled"}}})";
            stream.write(asio::buffer(response));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            try {
                run_gateway(context, gateway);
                ADD_FAILURE() << "Expected subscription RPC rejection";
            } catch (const market_maker::chains::base::RpcError& error) {
                EXPECT_EQ(error.code(), -32601);
                EXPECT_NE(std::string(error.what()).find("Subscriptions disabled"),
                          std::string::npos);
                EXPECT_EQ(error.data(), R"({"reason":"disabled"})");
            }
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(connection_attempts, 1u);
}

class BaseGatewaySizeLimit : public BaseGatewayLoopback,
                             public testing::WithParamInterface<bool> {};

TEST_P(BaseGatewaySizeLimit, OversizedMessageFailsWithoutReconnecting)
{
    const bool after_ack = GetParam();
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    unsigned connection_attempts = 0;
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            stream.write(asio::buffer(acknowledgement()));
            if (after_ack) {
                stream.write(asio::buffer(notification()));
            }
            beast::flat_buffer buffer;
            beast::error_code error;
            // Answer the close handshake initiated by the client's size limit.
            stream.read(buffer, error);
            EXPECT_TRUE(error == websocket::error::closed || error == asio::error::eof ||
                        error == asio::error::connection_reset);
        },
        [&] {
            asio::io_context context;
            auto options = test_options();
            options.ws_options.max_message_size = after_ack ? 128 : 1;
            BaseGateway gateway(
                http_endpoint(), ws_endpoint(),
                [&](BaseEvent event) {
                    record_state(event, states);
                    EXPECT_FALSE(std::holds_alternative<BlockHeader>(event));
                    if (auto* connection = std::get_if<ConnectionEvent>(&event)) {
                        if (connection->state == GatewayState::connecting &&
                            ++connection_attempts > 1) {
                            gateway.stop();
                            ADD_FAILURE() << "Message size violation triggered a reconnect";
                        }
                        if (connection->state == GatewayState::disconnected) {
                            failures.push_back(std::move(*connection));
                        }
                    }
                },
                options);
            try {
                run_gateway(context, gateway);
                ADD_FAILURE() << "Message size violation did not terminate the gateway";
            } catch (const boost::system::system_error& error) {
                EXPECT_EQ(error.code(), websocket::error::message_too_big);
            }
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(connection_attempts, 1u);
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().error, websocket::error::message_too_big);
    std::vector<GatewayState> expected{GatewayState::connecting};
    if (after_ack) {
        expected.push_back(GatewayState::connected);
    }
    expected.push_back(GatewayState::disconnected);
    EXPECT_EQ(states, expected);
}

INSTANTIATE_TEST_SUITE_P(MessagePhase, BaseGatewaySizeLimit, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                             return info.param ? "Notification" : "Acknowledgement";
                         });

TEST_F(BaseGatewayLoopback, CallbackSystemErrorPropagatesWithoutReconnect)
{
    std::vector<GatewayState> states;
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_subscription(stream);
            stream.write(asio::buffer(acknowledgement()));
            stream.write(asio::buffer(notification()));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BaseGateway gateway(
                http_endpoint(), ws_endpoint(),
                [&](BaseEvent event) {
                    record_state(event, states);
                    if (std::holds_alternative<BlockHeader>(event)) {
                        throw boost::system::system_error(asio::error::connection_reset,
                                                          "Block consumer failed");
                    }
                },
                test_options());
            try {
                run_gateway(context, gateway);
                ADD_FAILURE() << "Consumer failure was swallowed";
            } catch (const boost::system::system_error& error) {
                EXPECT_EQ(error.code(), asio::error::connection_reset);
                EXPECT_NE(std::string(error.what()).find("Block consumer failed"),
                          std::string::npos);
            }
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected}));
}

TEST_F(BaseGatewayLoopback, UpgradeRefusalFailsWithoutReconnect)
{
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    WithPeer(
        [](tcp::socket socket) {
            deny_upgrade(socket);
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            BaseGateway gateway(
                http_endpoint(), ws_endpoint(),
                [&](BaseEvent event) {
                    record_state(event, states);
                    if (auto* connection = std::get_if<ConnectionEvent>(&event);
                        connection && connection->state == GatewayState::disconnected) {
                        failures.push_back(std::move(*connection));
                    }
                },
                test_options());
            try {
                run_gateway(context, gateway);
                ADD_FAILURE() << "WebSocket upgrade refusal was ignored";
            } catch (const boost::system::system_error& error) {
                EXPECT_EQ(error.code(), websocket::error::upgrade_declined);
            }
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::disconnected}));
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().error, websocket::error::upgrade_declined);
    EXPECT_NE(failures.front().message.find("403"), std::string::npos);
    EXPECT_NE(failures.front().message.find("Block feed access denied"), std::string::npos);
}

TEST_F(BaseGatewayLoopback, StopFromDisconnectedCallbackOverridesFatalError)
{
    std::vector<GatewayState> states;
    WithPeer(
        [](tcp::socket socket) {
            deny_upgrade(socket);
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            BaseGateway gateway(
                http_endpoint(), ws_endpoint(),
                [&](BaseEvent event) {
                    record_state(event, states);
                    if (const auto* connection = std::get_if<ConnectionEvent>(&event);
                        connection && connection->state == GatewayState::disconnected) {
                        gateway.stop();
                    }
                },
                test_options());
            EXPECT_NO_THROW(run_gateway(context, gateway));
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::disconnected,
                                   GatewayState::stopped}));
}

asio::awaitable<void> connect_and_stop_http(BaseGateway& gateway)
{
    co_await gateway.connect();
    EXPECT_TRUE(gateway.is_connected());
    EXPECT_FALSE(gateway.is_running());
    gateway.stop();
    EXPECT_FALSE(gateway.is_connected());
}

TEST_F(BaseGatewayLoopback, StopClosesHttpWhileWebSocketIsIdle)
{
    asio::io_context context;
    bool completed = false;
    std::exception_ptr failure;
    BaseGateway gateway(
        {"127.0.0.1", port_, "/", false}, ws_endpoint(),
        [](BaseEvent) { ADD_FAILURE() << "HTTP connect started the block feed"; }, test_options());
    WithPeer([](tcp::socket socket) { expect_peer_closed(socket); },
             [&] {
                 asio::co_spawn(context, connect_and_stop_http(gateway),
                                [&](std::exception_ptr error) {
                                    failure = error;
                                    completed = true;
                                });
                 context.run();
             });
    EXPECT_TRUE(completed);
    EXPECT_FALSE(failure);
    EXPECT_FALSE(gateway.is_connected());
    EXPECT_FALSE(gateway.is_running());
}

void run_rpc(asio::io_context& context, asio::awaitable<void> operation)
{
    std::exception_ptr failure;
    asio::co_spawn(context, std::move(operation),
                   [&](std::exception_ptr error) { failure = error; });
    context.run();
    if (failure) {
        std::rethrow_exception(failure);
    }
}

TEST_F(BaseGatewayLoopback, RpcMethodsReuseConnectionAndValidateParameters)
{
    asio::io_context context;
    BaseGateway gateway(
        {"127.0.0.1", port_, "/rpc", false}, ws_endpoint(), [](BaseEvent) {}, test_options());
    const std::string hash = "0x" + std::string(64, 'a');
    const std::string address = "0x" + std::string(40, 'b');
    WithPeer(
        [&](tcp::socket socket) {
            beast::flat_buffer buffer;
            const std::vector<std::string> methods = {"eth_chainId",
                                                      "eth_getTransactionCount",
                                                      "eth_call",
                                                      "eth_sendRawTransaction",
                                                      "eth_getTransactionReceipt",
                                                      "eth_getTransactionReceipt",
                                                      "eth_getTransactionReceipt"};
            for (std::size_t i = 0; i < methods.size(); ++i) {
                http::request<http::string_body> request;
                http::read(socket, buffer, request);
                EXPECT_EQ(request.target(), "/rpc");
                EXPECT_EQ(request.method(), http::verb::post);
                EXPECT_EQ(request[http::field::content_type], "application/json");
                const auto body = json::parse(request.body()).as_object();
                EXPECT_EQ(body.at("method").as_string(), methods[i]);
                EXPECT_EQ(body.at("id").as_int64(), i + 1);
                const auto& params = body.at("params").as_array();
                json::value result;
                if (i == 0) {
                    EXPECT_TRUE(params.empty());
                    result = "0x2105";
                }
                if (i == 1) {
                    EXPECT_EQ(params, (json::array{address, "pending"}));
                    result = "0x2";
                }
                if (i == 2) {
                    EXPECT_EQ(params, (json::array{json::object{{"to", address}, {"data", "0x"}},
                                                   "latest"}));
                    result = "0x00ff";
                }
                if (i == 3) {
                    EXPECT_EQ(params, (json::array{"0x01ab"}));
                    result = hash;
                }
                if (i >= 4) {
                    EXPECT_EQ(params, (json::array{hash}));
                }
                if (i >= 5) {
                    result = json::object{{"transactionHash", hash},
                                          {"blockHash", hash},
                                          {"blockNumber", "0x10"},
                                          {"status", i == 5 ? "0x1" : "0x0"}};
                }
                http::response<http::string_body> response{http::status::ok, 11};
                response.body() = json::serialize(
                    json::object{{"jsonrpc", "2.0"}, {"id", body.at("id")}, {"result", result}});
                response.prepare_payload();
                http::write(socket, response);
            }
            expect_peer_closed(socket);
        },
        [&] {
            auto operation = [&]() -> asio::awaitable<void> {
                co_await gateway.connect();
                EXPECT_EQ(co_await gateway.chain_id(), 8453u);
                EXPECT_EQ(co_await gateway.get_transaction_count(address), 2u);
                market_maker::evm::ContractCall call{address, "0x"};
                EXPECT_EQ(co_await gateway.call(call), "0x00ff");
                EXPECT_EQ(co_await gateway.send_raw_transaction("0x01AB"), hash);
                EXPECT_FALSE((co_await gateway.get_transaction_receipt(hash)).has_value());
                const auto success = co_await gateway.get_transaction_receipt(hash);
                if (success) {
                    EXPECT_TRUE(success->succeeded);
                    EXPECT_EQ(success->block_number, 16u);
                } else {
                    ADD_FAILURE();
                }
                const auto reverted = co_await gateway.get_transaction_receipt(hash);
                if (reverted) {
                    EXPECT_FALSE(reverted->succeeded);
                } else {
                    ADD_FAILURE();
                }
                gateway.stop();
            };
            run_rpc(context, operation());
        });
}

class BaseRpcInvalidResponse : public BaseGatewayLoopback,
                               public testing::WithParamInterface<std::string> {};
TEST_P(BaseRpcInvalidResponse, RejectsInvalidResponseWithoutRetry)
{
    asio::io_context context;
    BaseGateway gateway(
        {"127.0.0.1", port_, "/", false}, ws_endpoint(), [](BaseEvent) {}, test_options());
    WithPeer(
        [&](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
            http::response<http::string_body> response{http::status::ok, 11};
            response.body() = GetParam();
            response.prepare_payload();
            http::write(socket, response);
            expect_peer_closed(socket);
        },
        [&] {
            auto operation = [&]() -> asio::awaitable<void> {
                co_await gateway.connect();
                bool rejected = false;
                try {
                    (void)co_await gateway.chain_id();
                } catch (const std::runtime_error&) {
                    rejected = true;
                }
                EXPECT_TRUE(rejected);
                gateway.stop();
            };
            run_rpc(context, operation());
        });
}
INSTANTIATE_TEST_SUITE_P(
    RpcValidation, BaseRpcInvalidResponse,
    testing::Values("not-json", "[]", R"({"jsonrpc":"2.0","id":2,"result":"0x1"})",
                    R"({"jsonrpc":"2.0","id":"1","result":"0x1"})",
                    R"({"jsonrpc":"1.0","id":1,"result":"0x1"})", R"({"jsonrpc":"2.0","id":1})",
                    R"({"jsonrpc":"2.0","id":1,"result":"0x1","error":{}})",
                    R"({"jsonrpc":"2.0","id":1,"result":"0x01"})",
                    R"({"jsonrpc":"2.0","id":1,"result":"0x10000000000000000"})",
                    R"({"jsonrpc":"2.0","id":1,"result":null})"));

TEST_F(BaseGatewayLoopback, RpcErrorPreservesCodeAndData)
{
    asio::io_context context;
    BaseGateway gateway(
        {"127.0.0.1", port_, "/", false}, ws_endpoint(), [](BaseEvent) {}, test_options());
    WithPeer(
        [&](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
            http::response<http::string_body> response{http::status::ok, 11};
            response.body() =
                R"({"jsonrpc":"2.0","id":1,"error":{"code":-32000,"message":"rejected","data":"0xdead"}})";
            response.prepare_payload();
            http::write(socket, response);
            expect_peer_closed(socket);
        },
        [&] {
            auto operation = [&]() -> asio::awaitable<void> {
                co_await gateway.connect();
                bool rejected = false;
                try {
                    (void)co_await gateway.send_raw_transaction("0x01");
                } catch (const market_maker::chains::base::RpcError& error) {
                    rejected = true;
                    EXPECT_EQ(error.code(), -32000);
                    EXPECT_EQ(error.data(), R"("0xdead")");
                }
                EXPECT_TRUE(rejected);
                gateway.stop();
            };
            run_rpc(context, operation());
        });
}

class BaseRpcCancellation : public BaseGatewayLoopback, public testing::WithParamInterface<bool> {};
TEST_P(BaseRpcCancellation, CancelsOutstandingRpcWithoutRetry)
{
    asio::io_context context;
    auto options = test_options();
    options.http_options.request_timeout = 50ms;
    BaseGateway gateway({"127.0.0.1", port_, "/", false}, ws_endpoint(), [](BaseEvent) {}, options);
    WithPeer(
        [&](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
            if (GetParam()) {
                asio::post(context, [&] { gateway.stop(); });
            }
            expect_peer_closed(socket);
        },
        [&] {
            auto operation = [&]() -> asio::awaitable<void> {
                co_await gateway.connect();
                bool rejected = false;
                try {
                    (void)co_await gateway.chain_id();
                } catch (const boost::system::system_error& error) {
                    rejected = true;
                    if (GetParam()) {
                        EXPECT_EQ(error.code(), asio::error::operation_aborted);
                    } else {
                        EXPECT_EQ(error.code(), beast::error::timeout);
                    }
                }
                EXPECT_TRUE(rejected);
                EXPECT_FALSE(gateway.is_connected());
                gateway.stop();
            };
            run_rpc(context, operation());
        });
}
INSTANTIATE_TEST_SUITE_P(RpcStopAndTimeout, BaseRpcCancellation, testing::Bool());

TEST(BaseRpcValidation, RejectsInvalidInputsBeforeNetworkIo)
{
    asio::io_context context;
    BaseGateway gateway({"127.0.0.1", "1", "/", false}, {"127.0.0.1", "1", "/", false},
                        [](BaseEvent) {});
    auto operation = [&]() -> asio::awaitable<void> {
        bool invalid_address = false, invalid_hash = false, invalid_bytes = false,
             empty_transaction = false, disconnected = false;
        try {
            (void)co_await gateway.get_transaction_count("0x01");
        } catch (const std::runtime_error&) {
            invalid_address = true;
        }
        try {
            (void)co_await gateway.get_transaction_receipt("0x01");
        } catch (const std::runtime_error&) {
            invalid_hash = true;
        }
        try {
            (void)co_await gateway.send_raw_transaction("0x123");
        } catch (const std::runtime_error&) {
            invalid_bytes = true;
        }
        try {
            (void)co_await gateway.send_raw_transaction("0x");
        } catch (const std::invalid_argument&) {
            empty_transaction = true;
        }
        try {
            (void)co_await gateway.chain_id();
        } catch (const boost::system::system_error& error) {
            disconnected = true;
            EXPECT_EQ(error.code(), asio::error::not_connected);
        }
        EXPECT_TRUE(invalid_address);
        EXPECT_TRUE(invalid_hash);
        EXPECT_TRUE(invalid_bytes);
        EXPECT_TRUE(empty_transaction);
        EXPECT_TRUE(disconnected);
    };
    run_rpc(context, operation());
}

} // namespace
