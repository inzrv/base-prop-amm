#include "exchanges/binance/binance_gateway.hpp"
#include "gateways/events.hpp"

#include <gtest/gtest.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <exception>
#include <functional>
#include <future>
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
using asio::ip::tcp;
using market_maker::exchanges::binance::BinanceGateway;
using market_maker::exchanges::binance::BinanceGatewayOptions;
using market_maker::gateways::ConnectionEvent;
using market_maker::gateways::GatewayState;
using market_maker::market_data::MarketDataEvent;
using market_maker::market_data::QuoteUpdate;
using market_maker::network::WsEndpoint;
using namespace std::chrono_literals;

namespace {

using ServerStream = websocket::stream<tcp::socket>;

constexpr char first_quote[] =
    R"({"u":100,"s":"ETHUSDT","b":"3456.123456789012345678","B":"2.50000000","a":"3456.20000000","A":"3.00000000"})";
constexpr char next_quote[] =
    R"({"u":107,"s":"ETHUSDT","b":"3457.00000000","B":"4.00000000","a":"3457.10000000","A":"5.00000000"})";

BinanceGatewayOptions test_options()
{
    BinanceGatewayOptions options;
    options.ws_options.connect_timeout = 2s;
    options.ws_options.idle_timeout = 2s;
    options.reconnect.initial_delay = 1ms;
    options.reconnect.max_delay = 4ms;
    return options;
}

void run_gateway(asio::io_context& context, BinanceGateway& gateway)
{
    std::exception_ptr failure;
    bool completed = false;
    context.restart();
    asio::co_spawn(context, gateway.run(), [&](std::exception_ptr error) {
        failure = error;
        completed = true;
        context.stop();
    });
    context.run();
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!completed) {
        throw std::logic_error("Gateway completion handler was not called");
    }
}

void accept_feed(ServerStream& stream)
{
    beast::flat_buffer buffer;
    http::request<http::string_body> request;
    http::read(stream.next_layer(), buffer, request);
    EXPECT_EQ(request.target(), "/ws/ethusdt@bookTicker");
    EXPECT_TRUE(websocket::is_upgrade(request));
    stream.accept(request);
}

void deny_upgrade(tcp::socket& socket)
{
    beast::flat_buffer buffer;
    http::request<http::string_body> request;
    http::read(socket, buffer, request);
    http::response<http::string_body> response{http::status::forbidden, 11};
    response.body() = "Feed access denied";
    response.keep_alive(false);
    response.prepare_payload();
    http::write(socket, response);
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
    // A pong proves that the gateway has entered the client's receive operation.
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

void record_state(const MarketDataEvent& event, std::vector<GatewayState>& states)
{
    if (const auto* connection = std::get_if<ConnectionEvent>(&event)) {
        states.push_back(connection->state);
    }
}

TEST(BinanceGatewayValidation, RejectsInvalidOptionsAndMissingHandler)
{
    const WsEndpoint endpoint{"127.0.0.1", "80", "/ws/ethusdt@bookTicker", false};
    const auto handler = [](MarketDataEvent) {};
    EXPECT_THROW(BinanceGateway(endpoint, {}), std::invalid_argument);
    for (const auto delay : {0ms, -1ms}) {
        auto options = test_options();
        options.reconnect.initial_delay = delay;
        EXPECT_THROW(BinanceGateway(endpoint, handler, options), std::invalid_argument);
    }
    auto options = test_options();
    options.reconnect.max_delay = 0ms;
    EXPECT_THROW(BinanceGateway(endpoint, handler, options), std::invalid_argument);

    BinanceGateway gateway(endpoint, handler, test_options());
    EXPECT_FALSE(gateway.is_running());
    gateway.stop();
    gateway.stop();
    EXPECT_FALSE(gateway.is_running());
}

class BinanceGatewayLoopback : public testing::Test {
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

    WsEndpoint endpoint() const
    {
        return {"127.0.0.1", port_, "/ws/ethusdt@bookTicker", false};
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

TEST_F(BinanceGatewayLoopback, DeliversOwningQuotesWithNoncontiguousUpdateIds)
{
    std::vector<QuoteUpdate> quotes;
    std::vector<GatewayState> states;
    const auto started = std::chrono::steady_clock::now();
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(first_quote)));
            stream.write(asio::buffer(std::string(next_quote)));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
                    EXPECT_TRUE(gateway.is_running());
                    record_state(event, states);
                    if (auto* quote = std::get_if<QuoteUpdate>(&event)) {
                        quotes.push_back(std::move(*quote));
                        if (quotes.size() == 2) {
                            gateway.stop();
                        }
                    }
                },
                test_options());
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    ASSERT_EQ(quotes.size(), 2u);
    EXPECT_EQ(quotes[0].symbol, "ETHUSDT");
    EXPECT_EQ(quotes[0].update_id, 100u);
    EXPECT_EQ(quotes[0].bid_price, "3456.123456789012345678");
    EXPECT_EQ(quotes[0].bid_quantity, "2.50000000");
    EXPECT_EQ(quotes[0].ask_price, "3456.20000000");
    EXPECT_EQ(quotes[0].ask_quantity, "3.00000000");
    EXPECT_EQ(quotes[1].update_id, 107u);
    EXPECT_EQ(quotes[1].bid_price, "3457.00000000");
    EXPECT_GE(quotes[0].received_at, started);
    EXPECT_GE(quotes[1].received_at, quotes[0].received_at);
    EXPECT_LE(quotes[1].received_at, std::chrono::steady_clock::now());
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::stopped}));
}

enum class DisconnectMode { close_frame, transport_loss, server_shutdown };

class BinanceGatewayReconnect : public BinanceGatewayLoopback,
                                public testing::WithParamInterface<DisconnectMode> {};

TEST_P(BinanceGatewayReconnect, ReconnectsAndRestoresUrlSubscription)
{
    std::vector<GatewayState> states;
    std::vector<QuoteUpdate> quotes;
    WithServer(
        [&] {
            {
                ServerStream stream(acceptor_.accept());
                accept_feed(stream);
                stream.write(asio::buffer(std::string(first_quote)));
                switch (GetParam()) {
                case DisconnectMode::close_frame:
                    stream.close(websocket::close_code::normal);
                    break;
                case DisconnectMode::transport_loss:
                    stream.next_layer().shutdown(tcp::socket::shutdown_send);
                    stream.next_layer().close();
                    break;
                case DisconnectMode::server_shutdown:
                    stream.write(asio::buffer(std::string(R"({"e":"serverShutdown","E":1})")));
                    expect_peer_closed(stream.next_layer());
                    break;
                }
            }
            ServerStream stream(acceptor_.accept());
            accept_feed(stream);
            stream.write(asio::buffer(std::string(next_quote)));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
                    record_state(event, states);
                    if (auto* quote = std::get_if<QuoteUpdate>(&event)) {
                        quotes.push_back(std::move(*quote));
                        if (quotes.size() == 2) {
                            gateway.stop();
                        }
                    }
                },
                test_options());
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    ASSERT_EQ(quotes.size(), 2u);
    EXPECT_EQ(quotes[0].update_id, 100u);
    EXPECT_EQ(quotes[1].update_id, 107u);
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::disconnected, GatewayState::connecting,
                                   GatewayState::connected, GatewayState::stopped}));
}

INSTANTIATE_TEST_SUITE_P(ConnectionLoss, BinanceGatewayReconnect,
                         testing::Values(DisconnectMode::close_frame,
                                         DisconnectMode::transport_loss,
                                         DisconnectMode::server_shutdown),
                         [](const testing::TestParamInfo<DisconnectMode>& info) {
                             switch (info.param) {
                             case DisconnectMode::close_frame:
                                 return "CloseFrame";
                             case DisconnectMode::transport_loss:
                                 return "TransportLoss";
                             case DisconnectMode::server_shutdown:
                                 return "ServerShutdown";
                             }
                             return "Unknown";
                         });

TEST_F(BinanceGatewayLoopback, StopCancelsPendingHandshake)
{
    asio::io_context context;
    std::vector<GatewayState> states;
    BinanceGateway gateway(
        endpoint(), [&](MarketDataEvent event) { record_state(event, states); }, test_options());
    WithPeer(
        [&](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
            EXPECT_TRUE(websocket::is_upgrade(request));
            EXPECT_EQ(request.target(), "/ws/ethusdt@bookTicker");
            // The request arrived, but the unanswered WebSocket handshake is pending.
            asio::post(context, [&] { gateway.stop(); });
            expect_peer_closed(socket);
        },
        [&] {
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::stopped}));
}

TEST_F(BinanceGatewayLoopback, StopCancelsPendingRead)
{
    asio::io_context context;
    std::vector<GatewayState> states;
    BinanceGateway gateway(
        endpoint(), [&](MarketDataEvent event) { record_state(event, states); }, test_options());
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            ping_and_expect_pong(stream);
            asio::post(context, [&] { gateway.stop(); });
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::stopped}));
}

TEST_F(BinanceGatewayLoopback, StopCancelsBackoffWithoutReconnecting)
{
    asio::io_context context;
    std::vector<GatewayState> states;
    auto options = test_options();
    // Missing timer cancellation would exceed CTest's timeout.
    options.reconnect.initial_delay = 1min;
    options.reconnect.max_delay = 1min;
    BinanceGateway gateway(
        endpoint(),
        [&](MarketDataEvent event) {
            record_state(event, states);
            if (const auto* connection = std::get_if<ConnectionEvent>(&event);
                connection && connection->state == GatewayState::disconnected) {
                asio::post(context, [&] { gateway.stop(); });
            }
        },
        options);
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.close(websocket::close_code::normal);
        },
        [&] {
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::disconnected, GatewayState::stopped}));
}

TEST_F(BinanceGatewayLoopback, StopFromConnectedCallbackAllowsExplicitRestart)
{
    asio::io_context context;
    std::vector<GatewayState> states;
    BinanceGateway gateway(
        endpoint(),
        [&](MarketDataEvent event) {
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
                accept_feed(stream);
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

TEST_F(BinanceGatewayLoopback, ConcurrentRunIsRejectedWithoutDisruptingActiveRun)
{
    asio::io_context context;
    std::exception_ptr duplicate_failure;
    std::promise<void> duplicate_finished;
    auto duplicate_completion = duplicate_finished.get_future();
    unsigned quotes = 0;
    std::vector<GatewayState> states;
    BinanceGateway gateway(
        endpoint(),
        [&](MarketDataEvent event) {
            record_state(event, states);
            if (std::holds_alternative<QuoteUpdate>(event)) {
                ++quotes;
                gateway.stop();
            }
        },
        test_options());
    WithPeer(
        [&](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            ping_and_expect_pong(stream);
            asio::post(context, [&] {
                asio::co_spawn(context, gateway.run(), [&](std::exception_ptr error) {
                    duplicate_failure = error;
                    duplicate_finished.set_value();
                });
            });
            duplicate_completion.get();
            stream.write(asio::buffer(std::string(first_quote)));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            run_gateway(context, gateway);
            EXPECT_FALSE(gateway.is_running());
        });
    ASSERT_TRUE(duplicate_failure);
    EXPECT_THROW(std::rethrow_exception(duplicate_failure), std::logic_error);
    EXPECT_EQ(quotes, 1u);
    EXPECT_EQ(std::count(states.begin(), states.end(), GatewayState::connecting), 1);
}

TEST_F(BinanceGatewayLoopback, MalformedMessagesFailWithoutReconnect)
{
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string("not-json")));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
                    record_state(event, states);
                    EXPECT_FALSE(std::holds_alternative<QuoteUpdate>(event));
                    if (auto* connection = std::get_if<ConnectionEvent>(&event);
                        connection && connection->state == GatewayState::disconnected) {
                        failures.push_back(std::move(*connection));
                    }
                },
                test_options());
            try {
                run_gateway(context, gateway);
                ADD_FAILURE() << "Malformed JSON was accepted";
            } catch (const std::runtime_error& error) {
                EXPECT_EQ(std::string(error.what()).find("Invalid Binance JSON:"), 0u);
            }
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::disconnected}));
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().error,
              boost::system::errc::make_error_code(boost::system::errc::protocol_error));
    EXPECT_EQ(failures.front().message.find("Invalid Binance JSON:"), 0u);
}

TEST_F(BinanceGatewayLoopback, CallbackSystemErrorPropagatesWithoutReconnect)
{
    std::vector<GatewayState> states;
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(first_quote)));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
                    record_state(event, states);
                    if (std::holds_alternative<QuoteUpdate>(event)) {
                        throw boost::system::system_error(asio::error::connection_reset,
                                                          "Consumer failed");
                    }
                },
                test_options());
            try {
                run_gateway(context, gateway);
                ADD_FAILURE() << "Consumer failure was swallowed";
            } catch (const boost::system::system_error& error) {
                EXPECT_EQ(error.code(), asio::error::connection_reset);
                EXPECT_NE(std::string(error.what()).find("Consumer failed"), std::string::npos);
            }
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected}));
}

TEST_F(BinanceGatewayLoopback, UpgradeRefusalFailsWithoutReconnect)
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
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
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
    EXPECT_NE(failures.front().message.find("Feed access denied"), std::string::npos);
}

TEST_F(BinanceGatewayLoopback, StopFromDisconnectedCallbackOverridesFatalError)
{
    std::vector<GatewayState> states;
    WithPeer(
        [](tcp::socket socket) {
            deny_upgrade(socket);
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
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

TEST_F(BinanceGatewayLoopback, MessageSizeViolationFailsWithoutReconnect)
{
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    unsigned connection_attempts = 0;
    unsigned quote_count = 0;
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(first_quote)));
            beast::flat_buffer buffer;
            beast::error_code error;
            // Complete the close handshake initiated by the client's size limit.
            stream.read(buffer, error);
            EXPECT_TRUE(error == websocket::error::closed || error == asio::error::eof ||
                        error == asio::error::connection_reset);
        },
        [&] {
            asio::io_context context;
            auto options = test_options();
            options.ws_options.max_message_size = 1;
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
                    record_state(event, states);
                    if (std::holds_alternative<QuoteUpdate>(event)) {
                        ++quote_count;
                    }
                    if (auto* connection = std::get_if<ConnectionEvent>(&event)) {
                        if (connection->state == GatewayState::connecting &&
                            ++connection_attempts > 1) {
                            // Fail promptly if the error is mistakenly retried.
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
    EXPECT_EQ(quote_count, 0u);
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::disconnected}));
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().error, websocket::error::message_too_big);
}

TEST_F(BinanceGatewayLoopback, RejectsBinaryMarketData)
{
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.binary(true);
            stream.write(asio::buffer(std::string(first_quote)));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            BinanceGateway gateway(
                endpoint(),
                [&](MarketDataEvent event) {
                    record_state(event, states);
                    EXPECT_FALSE(std::holds_alternative<QuoteUpdate>(event));
                    if (auto* connection = std::get_if<ConnectionEvent>(&event);
                        connection && connection->state == GatewayState::disconnected) {
                        failures.push_back(std::move(*connection));
                    }
                },
                test_options());
            EXPECT_THROW(run_gateway(context, gateway), std::runtime_error);
            EXPECT_FALSE(gateway.is_running());
        });
    EXPECT_EQ(states, (std::vector{GatewayState::connecting, GatewayState::connected,
                                   GatewayState::disconnected}));
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().error,
              boost::system::errc::make_error_code(boost::system::errc::protocol_error));
}

} // namespace
