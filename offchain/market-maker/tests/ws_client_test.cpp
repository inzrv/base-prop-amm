#include "network/ws_client.hpp"

#include <gtest/gtest.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using asio::ip::tcp;
using market_maker::network::WsClient;
using market_maker::network::WsClientOptions;
using market_maker::network::WsEndpoint;
using market_maker::network::WsMessage;
using namespace std::chrono_literals;

namespace {

void run_operation(asio::io_context& context, asio::awaitable<void> operation)
{
    std::exception_ptr failure;
    bool completed = false;
    context.restart();
    asio::co_spawn(context, std::move(operation), [&](std::exception_ptr error) {
        completed = true;
        failure = error;
        // An open WebSocket may retain an idle timer between operations.
        context.stop();
    });
    context.run();
    EXPECT_TRUE(completed) << "Client completion handler was not called";
    if (failure) {
        std::rethrow_exception(failure);
    }
}

template <typename T> T run_operation(asio::io_context& context, asio::awaitable<T> operation)
{
    std::exception_ptr failure;
    std::optional<T> result;
    context.restart();
    asio::co_spawn(context, std::move(operation), [&](std::exception_ptr error, T value) {
        failure = error;
        result = std::move(value);
        context.stop();
    });
    context.run();
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!result) {
        throw std::logic_error("Client completion handler was not called");
    }
    return std::move(result.value());
}

void connect_client(WsEndpoint endpoint)
{
    asio::io_context context;
    WsClient client(std::move(endpoint));
    run_operation(context, client.connect());
    client.close();
}

void expect_error(const std::function<void()>& operation, beast::error_code expected)
{
    try {
        operation();
        ADD_FAILURE() << "Expected error: " << expected.message();
    } catch (const boost::system::system_error& error) {
        EXPECT_EQ(error.code(), expected);
    }
}

void expect_peer_closed(tcp::socket& socket)
{
    char byte = 0;
    beast::error_code error;
    socket.read_some(asio::buffer(&byte, 1), error);
    EXPECT_TRUE(error == asio::error::eof || error == asio::error::connection_reset)
        << "Client did not close TCP: " << error.message();
}

void ping_and_expect_pong(websocket::stream<tcp::socket>& stream)
{
    stream.ping(websocket::ping_data("probe"));
    // A pong confirms that the client's WebSocket read operation is active.
    std::array<unsigned char, 2> header{};
    asio::read(stream.next_layer(), asio::buffer(header));
    EXPECT_EQ(header[0], 0x8a);
    EXPECT_EQ(header[1], 0x85);
    std::array<unsigned char, 9> payload{};
    asio::read(stream.next_layer(), asio::buffer(payload));
    std::string pong;
    for (std::size_t i = 0; i < 5; ++i) {
        pong.push_back(static_cast<char>(payload[4 + i] ^ payload[i % 4]));
    }
    EXPECT_EQ(pong, "probe");
}

asio::awaitable<void> close_and_reject_early_reconnect(WsClient& client)
{
    client.close();
    bool rejected = false;
    try {
        co_await client.connect();
    } catch (const std::logic_error&) {
        rejected = true;
    }
    EXPECT_TRUE(rejected) << "Reconnected before the cancelled receive completed";
}

TEST(WsClientValidation, RejectsInvalidEndpoint)
{
    EXPECT_THROW(connect_client({"", "80", "/", false}), std::invalid_argument);
    for (const std::string port : {"", "abc", "0", "65536", "-1"}) {
        SCOPED_TRACE("Port: " + port);
        EXPECT_THROW(connect_client({"127.0.0.1", port, "/", false}), std::invalid_argument);
    }
    for (const std::string target : {"", "feed", "/bad path", "/feed#fragment"}) {
        SCOPED_TRACE("Target: " + target);
        EXPECT_THROW(connect_client({"127.0.0.1", "80", target, false}), std::invalid_argument);
    }
}

TEST(WsClientValidation, RequiresConnectionBeforeSendingOrReceiving)
{
    asio::io_context context;
    WsClient client({"127.0.0.1", "80", "/", false});
    EXPECT_FALSE(client.is_connected());
    expect_error([&] { run_operation(context, client.send("request")); },
                 asio::error::not_connected);
    expect_error([&] { run_operation(context, client.receive()); }, asio::error::not_connected);
    client.close();
    client.close();
    EXPECT_FALSE(client.is_connected());
}

class WsClientLoopback : public testing::Test {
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
        return {"127.0.0.1", port_, "/feed?pair=ETHUSD", false};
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
        // CTest's per-case timeout bounds blocked I/O when the client is broken.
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

TEST_F(WsClientLoopback, ConnectsBeforeReadingAndReturnsCompleteMessages)
{
    WithPeer(
        [](tcp::socket socket) {
            const auto authority = "127.0.0.1:" + std::to_string(socket.local_endpoint().port());
            websocket::stream<tcp::socket> stream(std::move(socket));
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(stream.next_layer(), buffer, request);
            EXPECT_EQ(std::string(request.target()), "/feed?pair=ETHUSD");
            EXPECT_EQ(std::string(request[http::field::host]), authority);
            stream.accept(request);
            // The peer waits for an explicit subscription after connect().
            stream.read(buffer);
            EXPECT_EQ(beast::buffers_to_string(buffer.data()), "subscribe");
            EXPECT_FALSE(stream.got_binary());
            ping_and_expect_pong(stream);
            stream.text(true);
            stream.write_some(false, asio::buffer(std::string("first-")));
            stream.write_some(true, asio::buffer(std::string("message")));
            stream.binary(true);
            stream.write(asio::buffer(std::string("\0\1", 2)));
            stream.close(websocket::close_reason{websocket::close_code::normal, "finished"});
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            client.close();
            run_operation(context, client.connect());
            EXPECT_TRUE(client.is_connected());
            EXPECT_THROW(run_operation(context, client.connect()), std::logic_error);
            run_operation(context, client.send("subscribe"));
            const auto first = run_operation(context, client.receive());
            ASSERT_TRUE(first);
            EXPECT_EQ(first->payload, "first-message");
            EXPECT_FALSE(first->binary);
            const auto second = run_operation(context, client.receive());
            ASSERT_TRUE(second);
            EXPECT_EQ(second->payload, std::string("\0\1", 2));
            EXPECT_TRUE(second->binary);
            EXPECT_FALSE(run_operation(context, client.receive()));
            EXPECT_FALSE(client.is_connected());
            EXPECT_EQ(client.close_reason().code, websocket::close_code::normal);
            EXPECT_EQ(std::string(client.close_reason().reason), "finished");
        });
}

TEST_F(WsClientLoopback, ReceivedPayloadsRemainIndependentAcrossMessageSizes)
{
    const std::array<WsMessage, 5> expected{
        WsMessage{"short", false}, WsMessage{std::string(65536, 'x'), false},
        WsMessage{std::string("\0\1\0", 3), true}, WsMessage{"", false},
        WsMessage{std::string(8192, 'y'), true}};
    std::vector<WsMessage> received;
    WithPeer(
        [&](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            for (const auto& message : expected) {
                stream.binary(message.binary);
                stream.write(asio::buffer(message.payload));
            }
            stream.close(websocket::close_code::normal);
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            run_operation(context, client.connect());
            for (const auto& message : expected) {
                auto result = run_operation(context, client.receive());
                ASSERT_TRUE(result);
                EXPECT_EQ(result->payload, message.payload);
                EXPECT_EQ(result->binary, message.binary);
                received.push_back(std::move(*result));
            }
            EXPECT_FALSE(run_operation(context, client.receive()));
        });
    // Returned messages retain their own storage after later reads and destruction.
    ASSERT_EQ(received.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(received[i].payload, expected[i].payload);
        EXPECT_EQ(received[i].binary, expected[i].binary);
    }
}

TEST_F(WsClientLoopback, SendsBinaryMessageWhileReceiving)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            beast::flat_buffer buffer;
            stream.read(buffer);
            EXPECT_TRUE(stream.got_binary());
            EXPECT_EQ(beast::buffers_to_string(buffer.data()), std::string("\0\2", 2));
            stream.text(true);
            stream.write(asio::buffer(std::string("received")));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            run_operation(context, client.connect());
            unsigned completed = 0;
            std::exception_ptr send_failure;
            std::exception_ptr receive_failure;
            std::optional<WsMessage> message;
            const auto complete = [&] {
                if (++completed == 2) {
                    context.stop();
                }
            };
            context.restart();
            asio::co_spawn(context, client.receive(),
                           [&](std::exception_ptr error, std::optional<WsMessage> value) {
                               receive_failure = error;
                               message = std::move(value);
                               complete();
                           });
            asio::co_spawn(context, client.send(std::string("\0\2", 2), true),
                           [&](std::exception_ptr error) {
                               send_failure = error;
                               complete();
                           });
            context.run();
            client.close();
            EXPECT_EQ(completed, 2u);
            EXPECT_FALSE(send_failure);
            EXPECT_FALSE(receive_failure);
            ASSERT_TRUE(message);
            EXPECT_EQ(message->payload, "received");
        });
}

TEST_F(WsClientLoopback, RejectsConcurrentReceiveWithoutDisruptingFirst)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            ping_and_expect_pong(stream);
            stream.write(asio::buffer(std::string("original")));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            run_operation(context, client.connect());
            unsigned completed = 0;
            std::array<std::exception_ptr, 2> failures{};
            std::array<std::optional<WsMessage>, 2> messages;
            context.restart();
            asio::post(context, [&] {
                for (std::size_t i = 0; i < failures.size(); ++i) {
                    asio::co_spawn(
                        context, client.receive(),
                        [&, i](std::exception_ptr error, std::optional<WsMessage> value) {
                            failures[i] = error;
                            messages[i] = std::move(value);
                            if (++completed == 2) {
                                context.stop();
                            }
                        });
                }
            });
            context.run();
            client.close();
            EXPECT_EQ(completed, 2u);
            unsigned rejected = 0;
            unsigned received = 0;
            for (std::size_t i = 0; i < failures.size(); ++i) {
                if (failures[i]) {
                    try {
                        std::rethrow_exception(failures[i]);
                    } catch (const std::logic_error&) {
                        ++rejected;
                    }
                } else {
                    ASSERT_TRUE(messages[i]);
                    EXPECT_EQ(messages[i]->payload, "original");
                    ++received;
                }
            }
            EXPECT_EQ(rejected, 1u);
            EXPECT_EQ(received, 1u);
        });
}

TEST_F(WsClientLoopback, RejectsConcurrentSendWithoutDisruptingFirst)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            beast::flat_buffer buffer;
            stream.read(buffer);
            EXPECT_EQ(beast::buffers_to_string(buffer.data()), "original");
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            run_operation(context, client.connect());
            unsigned completed = 0;
            std::array<std::exception_ptr, 2> failures{};
            context.restart();
            asio::post(context, [&] {
                for (std::size_t i = 0; i < failures.size(); ++i) {
                    asio::co_spawn(context, client.send("original"),
                                   [&, i](std::exception_ptr error) {
                                       failures[i] = error;
                                       if (++completed == 2) {
                                           context.stop();
                                       }
                                   });
                }
            });
            context.run();
            client.close();
            EXPECT_EQ(completed, 2u);
            EXPECT_FALSE(failures[0]);
            ASSERT_TRUE(failures[1]);
            EXPECT_THROW(std::rethrow_exception(failures[1]), std::logic_error);
        });
}

TEST_F(WsClientLoopback, ReportsRejectedHandshake)
{
    WithPeer(
        [](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
            http::response<http::string_body> response{http::status::forbidden, 11};
            response.body() = "Upgrade rejected";
            response.prepare_payload();
            http::write(socket, response);
        },
        [&] {
            try {
                connect_client(endpoint());
                ADD_FAILURE() << "Rejected handshake was reported as successful";
            } catch (const boost::system::system_error& error) {
                EXPECT_EQ(error.code(), websocket::error::upgrade_declined);
                const std::string message = error.what();
                EXPECT_NE(message.find("HTTP 403 Forbidden"), std::string::npos);
                EXPECT_NE(message.find("Upgrade rejected"), std::string::npos);
            }
        });
}

TEST_F(WsClientLoopback, BoundsAndFlattensHandshakeErrorBody)
{
    WithPeer(
        [](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
            http::response<http::string_body> response{http::status::forbidden, 11};
            response.body() = "Access denied\r\n\t\x1b" + std::string(2048, 'x') + "omitted-tail";
            response.prepare_payload();
            http::write(socket, response);
        },
        [&] {
            try {
                connect_client(endpoint());
                ADD_FAILURE() << "Rejected handshake was reported as successful";
            } catch (const boost::system::system_error& error) {
                const std::string message = error.what();
                EXPECT_NE(message.find("Access denied"), std::string::npos);
                EXPECT_NE(message.find("..."), std::string::npos);
                EXPECT_EQ(message.find("omitted-tail"), std::string::npos);
                EXPECT_EQ(message.find_first_of("\r\n\t\x1b"), std::string::npos);
                EXPECT_LT(message.size(), 2048u);
            }
        });
}

TEST_F(WsClientLoopback, ReportsAbruptDisconnectAsError)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            run_operation(context, client.connect());
            EXPECT_THROW(run_operation(context, client.receive()), boost::system::system_error);
            EXPECT_FALSE(client.is_connected());
        });
}

TEST_F(WsClientLoopback, CloseCancelsPendingHandshake)
{
    asio::io_context context;
    WsClient client(endpoint());
    WithPeer(
        [&](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
            asio::post(context, [&] { client.close(); });
            expect_peer_closed(socket);
        },
        [&] {
            expect_error([&] { run_operation(context, client.connect()); },
                         asio::error::operation_aborted);
            EXPECT_FALSE(client.is_connected());
        });
}

TEST_F(WsClientLoopback, CloseCancelsPartialReadAndAllowsReconnectAfterCompletion)
{
    asio::io_context context;
    WsClient client(endpoint());
    unsigned completed = 0;
    std::exception_ptr receive_failure;
    std::exception_ptr reconnect_failure;
    const auto complete = [&] {
        if (++completed == 2) {
            context.stop();
        }
    };
    WithServer(
        [&] {
            {
                websocket::stream<tcp::socket> stream(acceptor_.accept());
                stream.accept();
                stream.write_some(false, asio::buffer(std::string("discarded-partial-message")));
                ping_and_expect_pong(stream);
                asio::post(context, [&] {
                    asio::co_spawn(context, close_and_reject_early_reconnect(client),
                                   [&](std::exception_ptr error) {
                                       reconnect_failure = error;
                                       complete();
                                   });
                });
                expect_peer_closed(stream.next_layer());
            }
            websocket::stream<tcp::socket> stream(acceptor_.accept());
            stream.accept();
            stream.write(asio::buffer(std::string("reconnected")));
            stream.close(websocket::close_code::normal);
        },
        [&] {
            run_operation(context, client.connect());
            context.restart();
            asio::co_spawn(context, client.receive(),
                           [&](std::exception_ptr error, std::optional<WsMessage>) {
                               receive_failure = error;
                               complete();
                           });
            context.run();
            EXPECT_EQ(completed, 2u);
            EXPECT_FALSE(reconnect_failure);
            ASSERT_TRUE(receive_failure);
            expect_error([&] { std::rethrow_exception(receive_failure); },
                         asio::error::operation_aborted);
            EXPECT_FALSE(client.is_connected());
            run_operation(context, client.connect());
            EXPECT_TRUE(client.is_connected());
            const auto message = run_operation(context, client.receive());
            ASSERT_TRUE(message);
            EXPECT_EQ(message->payload, "reconnected");
            EXPECT_FALSE(run_operation(context, client.receive()));
        });
}

TEST_F(WsClientLoopback, CloseCancelsSendAndReceiveBeforeReconnect)
{
    asio::io_context context;
    WsClient client(endpoint());
    unsigned completed = 0;
    std::array<std::exception_ptr, 2> failures{};
    std::exception_ptr reconnect_failure;
    const auto complete = [&] {
        if (++completed == 3) {
            context.stop();
        }
    };
    WithServer(
        [&] {
            {
                websocket::stream<tcp::socket> stream(acceptor_.accept());
                stream.accept();
                // The send may have reached TCP before local cancellation.
                std::array<char, 128> bytes{};
                beast::error_code error;
                while (!error) {
                    stream.next_layer().read_some(asio::buffer(bytes), error);
                }
                EXPECT_TRUE(error == asio::error::eof || error == asio::error::connection_reset);
            }
            websocket::stream<tcp::socket> stream(acceptor_.accept());
            stream.accept();
            stream.write(asio::buffer(std::string("reconnected")));
            stream.close(websocket::close_code::normal);
        },
        [&] {
            run_operation(context, client.connect());
            context.restart();
            asio::post(context, [&] {
                // Start both operations and close before their queued I/O
                // completions can resume either coroutine on this thread.
                asio::co_spawn(context, client.receive(),
                               [&](std::exception_ptr error, std::optional<WsMessage>) {
                                   failures[0] = error;
                                   complete();
                               });
                asio::co_spawn(context, client.send("pending"), [&](std::exception_ptr error) {
                    failures[1] = error;
                    complete();
                });
                asio::co_spawn(context, close_and_reject_early_reconnect(client),
                               [&](std::exception_ptr error) {
                                   reconnect_failure = error;
                                   complete();
                               });
            });
            context.run();
            EXPECT_EQ(completed, 3u);
            EXPECT_FALSE(reconnect_failure);
            for (const auto& failure : failures) {
                ASSERT_TRUE(failure);
                expect_error([&] { std::rethrow_exception(failure); },
                             asio::error::operation_aborted);
            }
            EXPECT_FALSE(client.is_connected());
            run_operation(context, client.connect());
            const auto message = run_operation(context, client.receive());
            ASSERT_TRUE(message);
            EXPECT_EQ(message->payload, "reconnected");
            EXPECT_FALSE(run_operation(context, client.receive()));
        });
}

TEST_F(WsClientLoopback, CloseDiscardsBufferedMessages)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            const std::array<unsigned char, 10> frames{0x81, 0x03, 'o', 'n', 'e',
                                                       0x81, 0x03, 't', 'w', 'o'};
            asio::write(stream.next_layer(), asio::buffer(frames));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            run_operation(context, client.connect());
            const auto first = run_operation(context, client.receive());
            ASSERT_TRUE(first);
            EXPECT_EQ(first->payload, "one");
            client.close();
            expect_error([&] { run_operation(context, client.receive()); },
                         asio::error::not_connected);
        });
}

TEST_F(WsClientLoopback, EnforcesIncomingMessageLimit)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            stream.write(asio::buffer(std::string("oversized")));
            beast::flat_buffer buffer;
            beast::error_code error;
            stream.read(buffer, error);
            EXPECT_TRUE(error == websocket::error::closed || error == asio::error::eof ||
                        error == asio::error::connection_reset);
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint(), {.max_message_size = 4});
            run_operation(context, client.connect());
            expect_error([&] { run_operation(context, client.receive()); },
                         websocket::error::message_too_big);
            EXPECT_FALSE(client.is_connected());
        });
}

TEST_F(WsClientLoopback, TimesOutWhenPeerIgnoresIdlePing)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            // Consume raw bytes without replying to WebSocket pings.
            std::array<char, 128> bytes{};
            beast::error_code error;
            while (!error) {
                stream.next_layer().read_some(asio::buffer(bytes), error);
            }
            EXPECT_TRUE(error == asio::error::eof || error == asio::error::connection_reset);
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint(), {.idle_timeout = 40ms});
            run_operation(context, client.connect());
            expect_error([&] { run_operation(context, client.receive()); }, beast::error::timeout);
            EXPECT_FALSE(client.is_connected());
        });
}

} // namespace
