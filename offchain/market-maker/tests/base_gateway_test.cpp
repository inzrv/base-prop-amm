#include "chains/base/base_gateway.hpp"
#include "gateways/events.hpp"
#include "chains/base/rpc_error.hpp"
#include "support/io.hpp"
#include "support/loopback.hpp"
#include "support/network.hpp"

#include <gtest/gtest.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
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
using market_maker::network::Endpoint;
using namespace std::chrono_literals;

namespace {

namespace support = market_maker::test_support;
using support::drain_until_peer_closed;
using support::ping_and_expect_pong;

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
    support::run_until_idle(context, gateway.run());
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

void deny_upgrade(tcp::socket& socket)
{
    (void)support::read_request(socket);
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
    const Endpoint http_endpoint{"127.0.0.1", "80", "/", false};
    const Endpoint ws_endpoint{"127.0.0.1", "80", "/base-ws", false};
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

class BaseGatewayLoopback : public support::LoopbackTest {
protected:
    Endpoint ws_endpoint() const
    {
        return {"127.0.0.1", port_, "/base-ws", false};
    }

    Endpoint http_endpoint() const
    {
        // run() must not open the HTTP transport until an explicit connect().
        return {"127.0.0.1", "1", "/", false};
    }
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
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
                drain_until_peer_closed(socket);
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
                drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
                drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(socket);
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
            drain_until_peer_closed(socket);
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
    WithPeer([](tcp::socket socket) { drain_until_peer_closed(socket); },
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
    support::run_until_idle(context, std::move(operation));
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
            drain_until_peer_closed(socket);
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

TEST_F(BaseGatewayLoopback, BlockTimestampRequiresMatchingHashAndCanonicalQuantity)
{
    asio::io_context context;
    BaseGateway gateway(
        {"127.0.0.1", port_, "/", false}, ws_endpoint(), [](BaseEvent) {}, test_options());
    const std::string hash = "0x" + std::string(64, 'a');
    const std::string uppercase = "0x" + std::string(64, 'A');
    const std::vector<json::value> invalid = {
        nullptr,
        json::object{{"timestamp", "0x1"}},
        json::object{{"hash", "0x" + std::string(64, 'b')}, {"timestamp", "0x1"}},
        json::object{{"hash", hash}},
        json::object{{"hash", hash}, {"timestamp", 1}},
        json::object{{"hash", hash}, {"timestamp", "0x01"}},
        json::object{{"hash", hash}, {"timestamp", "0x10000000000000000"}}};
    WithPeer(
        [&](tcp::socket socket) {
            const auto respond = [&](const json::value& result) {
                const auto body = json::parse(support::read_request(socket).body()).as_object();
                EXPECT_EQ(body.at("method").as_string(), "eth_getBlockByHash");
                EXPECT_EQ(body.at("params").as_array(), (json::array{hash, false}));
                http::response<http::string_body> response{http::status::ok, 11};
                response.body() = json::serialize(
                    json::object{{"jsonrpc", "2.0"}, {"id", body.at("id")}, {"result", result}});
                response.prepare_payload();
                http::write(socket, response);
            };
            respond(json::object{{"hash", uppercase}, {"timestamp", "0x6553f100"}});
            for (const auto& result : invalid) {
                respond(result);
            }
            drain_until_peer_closed(socket);
        },
        [&] {
            auto operation = [&]() -> asio::awaitable<void> {
                co_await gateway.connect();
                EXPECT_EQ(co_await gateway.block_timestamp(uppercase), 1700000000u);
                for (const auto& result : invalid) {
                    bool rejected = false;
                    try {
                        (void)co_await gateway.block_timestamp(hash);
                    } catch (const std::runtime_error&) {
                        rejected = true;
                    }
                    EXPECT_TRUE(rejected) << "Accepted invalid block " << json::serialize(result);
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
            drain_until_peer_closed(socket);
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
            drain_until_peer_closed(socket);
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
            drain_until_peer_closed(socket);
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
        bool invalid_address = false, invalid_hash = false, invalid_block_hash = false,
             invalid_bytes = false, empty_transaction = false, disconnected = false;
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
            (void)co_await gateway.block_timestamp("0x01");
        } catch (const std::runtime_error&) {
            invalid_block_hash = true;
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
        EXPECT_TRUE(invalid_block_hash);
        EXPECT_TRUE(invalid_bytes);
        EXPECT_TRUE(empty_transaction);
        EXPECT_TRUE(disconnected);
    };
    run_rpc(context, operation());
}

} // namespace
