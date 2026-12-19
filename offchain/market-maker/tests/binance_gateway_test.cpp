#include "exchanges/binance/binance_gateway.hpp"
#include "gateways/events.hpp"
#include "support/io.hpp"
#include "support/loopback.hpp"
#include "support/network.hpp"

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <chrono>
#include <stdexcept>
#include <string>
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
using market_maker::network::Endpoint;
using namespace std::chrono_literals;

namespace {

namespace support = market_maker::test_support;
using support::drain_until_peer_closed;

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
    support::run_operation(context, gateway.run());
}

void accept_feed(ServerStream& stream)
{
    const auto request = support::read_request(stream.next_layer());
    EXPECT_EQ(request.target(), "/ws/ethusdt@bookTicker");
    EXPECT_TRUE(websocket::is_upgrade(request));
    stream.accept(request);
}

void deny_upgrade(tcp::socket& socket)
{
    (void)support::read_request(socket);
    http::response<http::string_body> response{http::status::forbidden, 11};
    response.body() = "Feed access denied";
    response.keep_alive(false);
    response.prepare_payload();
    http::write(socket, response);
}

void record_state(const MarketDataEvent& event, std::vector<GatewayState>& states)
{
    if (const auto* connection = std::get_if<ConnectionEvent>(&event)) {
        states.push_back(connection->state);
    }
}

TEST(BinanceGatewayValidation, RejectsInvalidOptionsAndMissingHandler)
{
    const Endpoint endpoint{"127.0.0.1", "80", "/ws/ethusdt@bookTicker", false};
    const auto handler = [](MarketDataEvent) {};
    EXPECT_THROW(BinanceGateway(endpoint, {}), std::invalid_argument);
    auto options = test_options();
    options.reconnect.max_delay = 0ms;
    EXPECT_THROW(BinanceGateway(endpoint, handler, options), std::invalid_argument);

    BinanceGateway gateway(endpoint, handler, test_options());
    EXPECT_FALSE(gateway.is_running());
}

class BinanceGatewayLoopback : public support::LoopbackTest {
protected:
    Endpoint endpoint() const
    {
        return {"127.0.0.1", port_, "/ws/ethusdt@bookTicker", false};
    }
};

TEST_F(BinanceGatewayLoopback, DeliversOwningQuotesWithNoncontiguousUpdateIds)
{
    std::vector<QuoteUpdate> quotes;
    std::vector<GatewayState> states;
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(first_quote)));
            stream.write(asio::buffer(std::string(next_quote)));
            drain_until_peer_closed(stream.next_layer());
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
    EXPECT_EQ(quotes[1].update_id, 107u);
    EXPECT_EQ(quotes[1].bid_price, "3457.00000000");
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
                    drain_until_peer_closed(stream.next_layer());
                    break;
                }
            }
            ServerStream stream(acceptor_.accept());
            accept_feed(stream);
            stream.write(asio::buffer(std::string(next_quote)));
            drain_until_peer_closed(stream.next_layer());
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

TEST_F(BinanceGatewayLoopback, MalformedMessagesFailWithoutReconnect)
{
    std::vector<GatewayState> states;
    std::vector<ConnectionEvent> failures;
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string("not-json")));
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(stream.next_layer());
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
            drain_until_peer_closed(socket);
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
            drain_until_peer_closed(socket);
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

} // namespace
