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
#include <future>
#include <memory>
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
using market_maker::network::MessageHandler;
using market_maker::network::WsClient;
using market_maker::network::WsEndpoint;

namespace {

void run_operation(asio::io_context& context, asio::awaitable<void> operation)
{
    std::exception_ptr failure;
    bool completed = false;
    asio::co_spawn(context, std::move(operation), [&](std::exception_ptr error) {
        completed = true;
        failure = error;
    });
    context.run();
    EXPECT_TRUE(completed) << "Client completion handler was not called";
    if (failure) {
        std::rethrow_exception(failure);
    }
}

void run_client(WsEndpoint endpoint, MessageHandler callback)
{
    asio::io_context context;
    WsClient client(std::move(endpoint));
    run_operation(context, client.run(std::move(callback)));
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
    // A pong confirms that the client's WebSocket read operation has started.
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

TEST(WsClientValidation, RejectsInvalidEndpointAndHandler)
{
    const MessageHandler callback = [](std::string) {};
    EXPECT_THROW(run_client({"", "80", "/", false}, callback), std::invalid_argument);
    for (const std::string port : {"", "abc", "0", "65536", "-1"}) {
        SCOPED_TRACE("Port: " + port);
        EXPECT_THROW(run_client({"127.0.0.1", port, "/", false}, callback), std::invalid_argument);
    }
    EXPECT_THROW(run_client({"127.0.0.1", "80", "feed", false}, callback), std::invalid_argument);
    EXPECT_THROW(run_client({"127.0.0.1", "80", "", false}, callback), std::invalid_argument);
    EXPECT_THROW(run_client({"127.0.0.1", "80", "/", false}, {}), std::invalid_argument);
}

class WsClientLoopback : public testing::Test {
protected:
    void SetUp() override
    {
        beast::error_code error;
        acceptor_.open(tcp::v4(), error);
        if (!error) {
            acceptor_.bind({asio::ip::address_v4::loopback(), 0}, error);
        }
        if (!error) {
            acceptor_.listen(asio::socket_base::max_listen_connections, error);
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

    void WithPeer(const std::function<void(tcp::socket)>& server_action,
                  const std::function<void()>& client_action)
    {
        std::exception_ptr server_failure;
        std::thread server([&] {
            try {
                server_action(acceptor_.accept());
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
        // CTest's per-case timeout bounds a blocked accept/read on a broken client.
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

    void CheckStopWhilePending(bool reading)
    {
        asio::io_context context;
        auto client = std::make_unique<WsClient>(endpoint());
        bool stop_requested = false;
        const auto stop_client = [&] {
            stop_requested = true;
            client->stop();
        };
        WithPeer(
            [&](tcp::socket socket) {
                if (reading) {
                    websocket::stream<tcp::socket> stream(std::move(socket));
                    stream.accept();
                    ping_and_expect_pong(stream);
                    asio::post(context, stop_client);
                    expect_peer_closed(stream.next_layer());
                } else {
                    beast::flat_buffer buffer;
                    http::request<http::string_body> request;
                    http::read(socket, buffer, request);
                    // Leave the upgrade unanswered, then stop on the client's I/O thread.
                    asio::post(context, stop_client);
                    expect_peer_closed(socket);
                }
            },
            [&] {
                EXPECT_NO_THROW(run_operation(context, client->run([](std::string) {
                    ADD_FAILURE() << "Unexpected message while waiting for stop";
                })));
                // The coroutine has completed, so the owner may now be destroyed.
                client.reset();
                EXPECT_TRUE(stop_requested);
            });
    }

    asio::io_context server_context_;
    tcp::acceptor acceptor_{server_context_};
    std::string port_;
};

TEST_F(WsClientLoopback, StopBeforeStartPreventsConnection)
{
    asio::io_context context;
    WsClient client(endpoint());
    bool received_message = false;
    auto operation = client.run([&](std::string) { received_message = true; });
    client.stop();
    EXPECT_NO_THROW(run_operation(context, std::move(operation)));
    EXPECT_FALSE(received_message);

    acceptor_.non_blocking(true);
    tcp::socket socket(server_context_);
    beast::error_code error;
    acceptor_.accept(socket, error);
    EXPECT_TRUE(error == asio::error::would_block || error == asio::error::try_again)
        << "Stopped client initiated a TCP connection";
}

TEST_F(WsClientLoopback, ReadsMessagesAndHandlesControlFrames)
{
    std::vector<std::string> messages;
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
            ping_and_expect_pong(stream);
            stream.text(true);
            stream.write_some(false, asio::buffer(std::string("first-")));
            stream.write_some(true, asio::buffer(std::string("message")));
            stream.write(asio::buffer(std::string("second-message")));
            stream.close(websocket::close_code::normal);
        },
        [&] {
            run_client(endpoint(),
                       [&](std::string message) { messages.push_back(std::move(message)); });
        });
    EXPECT_EQ(messages, (std::vector<std::string>{"first-message", "second-message"}));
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
                run_client(endpoint(), [](std::string) {
                    ADD_FAILURE() << "Unexpected message after rejected upgrade";
                });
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
                run_client(endpoint(), [](std::string) { ADD_FAILURE() << "Unexpected message"; });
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

TEST_F(WsClientLoopback, DoesNotInventHttpStatusWhenPeerDisconnects)
{
    WithPeer(
        [](tcp::socket socket) {
            beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request);
        },
        [&] {
            try {
                run_client(endpoint(), [](std::string) { ADD_FAILURE() << "Unexpected message"; });
                ADD_FAILURE() << "Disconnected peer was reported as successful";
            } catch (const boost::system::system_error& error) {
                EXPECT_NE(error.code(), websocket::error::upgrade_declined);
                EXPECT_EQ(std::string(error.what()).find("HTTP "), std::string::npos);
            }
        });
}

TEST_F(WsClientLoopback, CallbackFailureClosesConnection)
{
    std::promise<void> peer_closed;
    auto closed = peer_closed.get_future();
    WithPeer(
        [&](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            stream.write(asio::buffer(std::string("trigger")));
            expect_peer_closed(stream.next_layer());
            peer_closed.set_value();
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            try {
                run_operation(context, client.run([](std::string) {
                    throw std::runtime_error("Callback failed");
                }));
                ADD_FAILURE() << "Callback exception was swallowed";
            } catch (const std::runtime_error& error) {
                EXPECT_STREQ(error.what(), "Callback failed");
            }
            // Completion must close TCP even while the owner remains alive.
            EXPECT_EQ(closed.wait_for(std::chrono::seconds(5)), std::future_status::ready);
        });
}

TEST_F(WsClientLoopback, RejectsRepeatedRunWithoutDisruptingConnection)
{
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            stream.write(asio::buffer(std::string("original")));
            stream.close(websocket::close_code::normal);
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            std::vector<std::string> messages;
            std::array<std::exception_ptr, 2> failures{};
            std::array<bool, 2> completed{};
            for (std::size_t i = 0; i < failures.size(); ++i) {
                asio::co_spawn(context, client.run([&](std::string message) {
                    messages.push_back(std::move(message));
                }),
                               [&, i](std::exception_ptr error) {
                                   failures[i] = error;
                                   completed[i] = true;
                               });
            }
            context.run();
            EXPECT_TRUE(completed[0] && completed[1]);
            unsigned rejected = 0;
            for (const auto& failure : failures) {
                if (failure) {
                    try {
                        std::rethrow_exception(failure);
                    } catch (const std::logic_error&) {
                        ++rejected;
                    }
                }
            }
            EXPECT_EQ(rejected, 1u);
            EXPECT_EQ(messages, (std::vector<std::string>{"original"}));
        });
}

TEST_F(WsClientLoopback, StopsPendingHandshake)
{
    CheckStopWhilePending(false);
}

TEST_F(WsClientLoopback, StopsPendingRead)
{
    CheckStopWhilePending(true);
}

TEST_F(WsClientLoopback, StopInCallbackSuppressesBufferedMessages)
{
    std::vector<std::string> messages;
    WithPeer(
        [](tcp::socket socket) {
            websocket::stream<tcp::socket> stream(std::move(socket));
            stream.accept();
            // Send both messages together so the second may already be buffered.
            const std::array<unsigned char, 10> frames{0x81, 0x03, 'o', 'n', 'e',
                                                       0x81, 0x03, 't', 'w', 'o'};
            asio::write(stream.next_layer(), asio::buffer(frames));
            expect_peer_closed(stream.next_layer());
        },
        [&] {
            asio::io_context context;
            WsClient client(endpoint());
            run_operation(context, client.run([&](std::string message) {
                messages.push_back(std::move(message));
                client.stop();
            }));
        });
    EXPECT_EQ(messages, (std::vector<std::string>{"one"}));
}

} // namespace
