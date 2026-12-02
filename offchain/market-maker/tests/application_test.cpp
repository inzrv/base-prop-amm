#include "application.hpp"

#include <gtest/gtest.h>

#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <functional>
#include <future>
#include <sstream>
#include <stdexcept>
#include <string>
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

ApplicationOptions test_options(const std::string& port)
{
    ApplicationOptions options;
    options.binance_endpoint = {"127.0.0.1", port, "/ws/ethusdt@bookTicker", false};
    options.base_endpoint = {"127.0.0.1", port, "/", false};
    options.binance_options.ws_options.connect_timeout = 2s;
    options.binance_options.ws_options.idle_timeout = 2s;
    options.binance_options.reconnect_delay = 1ms;
    options.binance_options.max_reconnect_delay = 4ms;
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
    std::ostringstream output;
    std::ostringstream errors;
    Application application(test_options("1"), output, errors);
    application.stop();
    EXPECT_EQ(application.run(), EXIT_SUCCESS);
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_TRUE(output.str().empty());
    EXPECT_TRUE(errors.str().empty());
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
        } catch (const boost::system::system_error& failure) {
            error = failure.code();
        }
        if (error.value() == EPERM || error.value() == EACCES) {
            GTEST_SKIP() << "Loopback sockets unavailable: " << error.message();
        }
        ASSERT_FALSE(error) << error.message();
        port_ = std::to_string(acceptor_.local_endpoint().port());
    }

    ApplicationOptions options() const
    {
        return test_options(port_);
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

TEST_F(ApplicationLoopback, StoresQuoteOnRunThreadAndClearsItOnStop)
{
    std::ostringstream output;
    std::ostringstream errors;
    Application application(options(), output, errors);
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
    EXPECT_NE(output.str().find("ETHUSDT bid=3456.123456789012345678"), std::string::npos);
    EXPECT_EQ(errors.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, InvalidatesQuoteBeforeReconnecting)
{
    std::ostringstream output;
    std::ostringstream errors;
    Application application(options(), output, errors);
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
    EXPECT_EQ(errors.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, FatalGatewayErrorClearsQuoteAndReturnsFailure)
{
    std::ostringstream output;
    std::ostringstream errors;
    Application application(options(), output, errors);
    WithPeer(
        [](tcp::socket socket) {
            ServerStream stream(std::move(socket));
            accept_feed(stream);
            stream.write(asio::buffer(std::string(quote_message)));
            ping_and_expect_pong(stream);
            stream.write(asio::buffer(std::string("not-json")));
            expect_peer_closed(stream.next_layer());
        },
        [&] { EXPECT_EQ(application.run(), EXIT_FAILURE); });
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_NE(output.str().find("ETHUSDT bid="), std::string::npos);
    EXPECT_NE(errors.str().find("Binance gateway failed:"), std::string::npos);
    EXPECT_NE(errors.str().find("Invalid Binance JSON:"), std::string::npos);
}

TEST_F(ApplicationLoopback, StopCancelsPendingWebSocketHandshake)
{
    std::ostringstream output;
    std::ostringstream errors;
    Application application(options(), output, errors);
    WithPeer(
        [&](tcp::socket socket) {
            EXPECT_TRUE(websocket::is_upgrade(read_request(socket)));
            // Stop from the server thread while the upgrade response is outstanding.
            application.stop();
            expect_peer_closed(socket);
        },
        [&] { EXPECT_EQ(application.run(), EXIT_SUCCESS); });
    EXPECT_FALSE(application.latest_quote().has_value());
    EXPECT_TRUE(output.str().empty());
    EXPECT_EQ(errors.str().find("failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, HandlerFailureCancelsPendingReadAndReturnsFailure)
{
    std::ostringstream output;
    std::ostringstream errors;
    Application application(options(), output, errors);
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
    EXPECT_NE(output.str().find("ETHUSDT bid="), std::string::npos);
    EXPECT_NE(errors.str().find("Price processing failed"), std::string::npos);
}

TEST_F(ApplicationLoopback, SigintCancelsPendingWebSocketRead)
{
    std::ostringstream output;
    std::ostringstream errors;
    Application application(options(), output, errors);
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
    EXPECT_NE(output.str().find("ETHUSDT bid="), std::string::npos);
    EXPECT_EQ(errors.str().find("failed"), std::string::npos);
}

} // namespace
