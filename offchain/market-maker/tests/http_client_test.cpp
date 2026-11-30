#include "network/http_client.hpp"

#include <gtest/gtest.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <exception>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using asio::ip::tcp;
using market_maker::network::HttpClient;
using market_maker::network::HttpClientOptions;
using market_maker::network::HttpEndpoint;
using market_maker::network::HttpRequest;
using market_maker::network::HttpResponse;
using namespace std::chrono_literals;

namespace {

constexpr char rpc_request[] = R"({"jsonrpc":"2.0","id":1,"method":"eth_blockNumber","params":[]})";
constexpr char rpc_response[] = R"({"jsonrpc":"2.0","id":1,"result":"0x123"})";

HttpRequest make_request()
{
    HttpRequest request;
    request.headers.set(http::field::content_type, "application/json");
    request.body = rpc_request;
    return request;
}

template <typename Result>
Result run_operation(asio::io_context& context, asio::awaitable<Result> operation)
{
    context.restart();
    auto completion = asio::co_spawn(context, std::move(operation), asio::use_future);
    context.run();
    return completion.get();
}

void expect_error(const std::function<void()>& action, const beast::error_code& expected)
{
    try {
        action();
        ADD_FAILURE() << "Operation unexpectedly succeeded";
    } catch (const boost::system::system_error& error) {
        EXPECT_EQ(error.code(), expected);
    }
}

void connect_client(HttpEndpoint endpoint)
{
    asio::io_context context;
    HttpClient client(std::move(endpoint));
    run_operation(context, client.connect());
}

http::request<http::string_body> read_request(tcp::socket& socket)
{
    beast::flat_buffer buffer;
    http::request_parser<http::string_body> parser;
    http::read(socket, buffer, parser);
    return parser.release();
}

void reply(tcp::socket& socket, http::status status, const std::string& body,
           bool keep_alive = true)
{
    http::response<http::string_body> response{status, 11};
    response.set(http::field::content_type, "application/json");
    response.keep_alive(keep_alive);
    response.body() = body;
    response.prepare_payload();
    http::write(socket, response);
}

void expect_peer_closed(tcp::socket& socket)
{
    char byte = 0;
    beast::error_code error;
    socket.read_some(asio::buffer(&byte, 1), error);
    EXPECT_TRUE(error == asio::error::eof || error == asio::error::connection_reset)
        << "Client did not close TCP: " << error.message();
}

asio::awaitable<void> close_and_try_connect(HttpClient& client, bool& rejected)
{
    client.close();
    try {
        co_await client.connect();
        ADD_FAILURE() << "Reconnected before the cancelled operation completed";
    } catch (const std::logic_error&) {
        rejected = true;
    }
}

TEST(HttpClientValidation, RejectsInvalidEndpoint)
{
    for (const std::string host : {"", "bad host", "host\r\nInjected: value", "[::1]"}) {
        SCOPED_TRACE("Host: " + host);
        EXPECT_THROW(connect_client({host, "80", "/", false}), std::invalid_argument);
    }
    for (const std::string port : {"", "abc", "0", "65536", "-1"}) {
        SCOPED_TRACE("Port: " + port);
        EXPECT_THROW(connect_client({"127.0.0.1", port, "/", false}), std::invalid_argument);
    }
    for (const std::string target : {"", "rpc", "/bad path", "/rpc#fragment", "/rpc\r\n"}) {
        SCOPED_TRACE("Target: " + target);
        EXPECT_THROW(connect_client({"127.0.0.1", "80", target, false}), std::invalid_argument);
    }
}

TEST(HttpClientValidation, RequestRequiresExplicitConnection)
{
    asio::io_context context;
    HttpClient client({"127.0.0.1", "80", "/", false});
    EXPECT_FALSE(client.is_connected());
    expect_error([&] { run_operation(context, client.request(make_request())); },
                 asio::error::not_connected);
    client.close();
    client.close();
    expect_error([&] { run_operation(context, client.request(make_request())); },
                 asio::error::not_connected);
}

class HttpClientLoopback : public testing::Test {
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

    HttpEndpoint endpoint() const
    {
        return {"127.0.0.1", port_, "/rpc?chain=base", false};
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
        // CTest's per-case timeout bounds blocked I/O if the client is broken.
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

TEST_F(HttpClientLoopback, ConnectDoesNotSendRequest)
{
    asio::io_context context;
    HttpClient client(endpoint());
    client.close();
    run_operation(context, client.connect());
    EXPECT_TRUE(client.is_connected());
    EXPECT_THROW(run_operation(context, client.connect()), std::logic_error);

    auto socket = acceptor_.accept();
    socket.non_blocking(true);
    char byte = 0;
    beast::error_code error;
    socket.read_some(asio::buffer(&byte, 1), error);
    EXPECT_TRUE(error == asio::error::would_block || error == asio::error::try_again)
        << "connect() sent application data";
    socket.non_blocking(false);
    client.close();
    EXPECT_FALSE(client.is_connected());
    expect_peer_closed(socket);
}

TEST_F(HttpClientLoopback, CloseCancelsConnectBeforeReconnect)
{
    asio::io_context context;
    HttpClient client(endpoint());
    bool early_connect_rejected = false;
    unsigned completed = 0;
    std::exception_ptr connect_failure;
    std::exception_ptr close_failure;
    asio::post(context, [&] {
        // Start resolving, then close before its queued completion can resume
        // the connection coroutine on this I/O thread.
        asio::co_spawn(context, client.connect(), [&](std::exception_ptr error) {
            connect_failure = error;
            ++completed;
        });
        asio::co_spawn(context, close_and_try_connect(client, early_connect_rejected),
                       [&](std::exception_ptr error) {
                           close_failure = error;
                           ++completed;
                       });
    });
    context.run();
    ASSERT_EQ(completed, 2u);
    ASSERT_TRUE(connect_failure);
    expect_error([&] { std::rethrow_exception(connect_failure); }, asio::error::operation_aborted);
    EXPECT_FALSE(close_failure);
    EXPECT_TRUE(early_connect_rejected);
    EXPECT_FALSE(client.is_connected());

    WithPeer(
        [](tcp::socket socket) {
            EXPECT_EQ(read_request(socket).body(), rpc_request);
            reply(socket, http::status::ok, rpc_response);
            expect_peer_closed(socket);
        },
        [&] {
            run_operation(context, client.connect());
            EXPECT_EQ(run_operation(context, client.request(make_request())).body, rpc_response);
            client.close();
        });
}

TEST_F(HttpClientLoopback, PostsJsonOnAnExistingConnection)
{
    WithPeer(
        [&](tcp::socket socket) {
            const auto request = read_request(socket);
            EXPECT_EQ(request.method(), http::verb::post);
            EXPECT_EQ(request.version(), 11);
            EXPECT_EQ(std::string(request.target()), "/rpc?chain=base");
            EXPECT_EQ(std::string(request[http::field::host]), "127.0.0.1:" + port_);
            EXPECT_EQ(std::string(request[http::field::content_type]), "application/json");
            EXPECT_EQ(request.body(), rpc_request);
            EXPECT_TRUE(request.keep_alive());
            reply(socket, http::status::ok, rpc_response);
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            const auto response = run_operation(context, client.request(make_request()));
            EXPECT_EQ(response.status, 200u);
            EXPECT_EQ(response.body, rpc_response);
            EXPECT_TRUE(client.is_connected());
            client.close();
        });
}

TEST_F(HttpClientLoopback, PreservesErrorStatusHeadersAndBody)
{
    const std::string error_body =
        R"({"jsonrpc":"2.0","id":1,"error":{"code":-32005,"message":"Rate limit"}})";
    WithPeer(
        [&](tcp::socket socket) {
            for (const auto status :
                 {http::status::too_many_requests, http::status::internal_server_error}) {
                read_request(socket);
                http::response<http::string_body> response{status, 11};
                response.set(http::field::retry_after, "3");
                response.insert(http::field::set_cookie, "first=1");
                response.insert(http::field::set_cookie, "second=2");
                response.body() = error_body;
                response.prepare_payload();
                http::write(socket, response);
            }
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            for (const unsigned status : {429u, 500u}) {
                const auto response = run_operation(context, client.request(make_request()));
                EXPECT_EQ(response.status, status);
                EXPECT_EQ(std::string(response.headers[http::field::retry_after]), "3");
                EXPECT_EQ(response.headers.count(http::field::set_cookie), 2u);
                EXPECT_EQ(response.body, error_body);
            }
            client.close();
        });
}

TEST_F(HttpClientLoopback, ReusesConnectionForSequentialRequests)
{
    WithPeer(
        [](tcp::socket socket) {
            for (int i = 0; i < 2; ++i) {
                EXPECT_EQ(read_request(socket).body(), rpc_request);
                reply(socket, http::status::accepted, std::to_string(i));
            }
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            for (int i = 0; i < 2; ++i) {
                EXPECT_EQ(run_operation(context, client.request(make_request())).body,
                          std::to_string(i));
            }
            client.close();
        });
}

TEST_F(HttpClientLoopback, ServerCloseRequiresExplicitReconnect)
{
    WithServer(
        [&] {
            for (int i = 0; i < 2; ++i) {
                auto socket = acceptor_.accept();
                read_request(socket);
                reply(socket, http::status::ok, std::to_string(i), false);
                expect_peer_closed(socket);
            }
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            for (int i = 0; i < 2; ++i) {
                run_operation(context, client.connect());
                EXPECT_EQ(run_operation(context, client.request(make_request())).body,
                          std::to_string(i));
                EXPECT_FALSE(client.is_connected());
                expect_error([&] { run_operation(context, client.request(make_request())); },
                             asio::error::not_connected);
            }
        });
}

TEST_F(HttpClientLoopback, RejectsConcurrentRequestWithoutDisruptingFirst)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            reply(socket, http::status::ok, rpc_response);
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            context.restart();
            std::array<std::exception_ptr, 2> failures{};
            std::array<HttpResponse, 2> responses;
            std::array<bool, 2> completed{};
            for (std::size_t i = 0; i < failures.size(); ++i) {
                asio::co_spawn(context, client.request(make_request()),
                               [&, i](std::exception_ptr error, HttpResponse response) {
                                   completed[i] = true;
                                   failures[i] = error;
                                   responses[i] = std::move(response);
                               });
            }
            context.run();
            EXPECT_TRUE(completed[0] && completed[1]);
            unsigned rejected = 0;
            unsigned succeeded = 0;
            for (std::size_t i = 0; i < failures.size(); ++i) {
                if (failures[i]) {
                    try {
                        std::rethrow_exception(failures[i]);
                    } catch (const std::logic_error&) {
                        ++rejected;
                    }
                } else {
                    EXPECT_EQ(responses[i].body, rpc_response);
                    ++succeeded;
                }
            }
            EXPECT_EQ(rejected, 1u);
            EXPECT_EQ(succeeded, 1u);
            client.close();
        });
}

TEST_F(HttpClientLoopback, CloseCancelsRequestBeforeReconnect)
{
    asio::io_context context;
    HttpClient client(endpoint());
    bool early_connect_rejected = false;
    std::exception_ptr close_failure;
    WithServer(
        [&] {
            auto first = acceptor_.accept();
            read_request(first);
            asio::post(context, [&] {
                asio::co_spawn(context, close_and_try_connect(client, early_connect_rejected),
                               [&](std::exception_ptr error) { close_failure = error; });
            });
            expect_peer_closed(first);
            auto second = acceptor_.accept();
            read_request(second);
            reply(second, http::status::ok, rpc_response);
            expect_peer_closed(second);
        },
        [&] {
            run_operation(context, client.connect());
            expect_error([&] { run_operation(context, client.request(make_request())); },
                         asio::error::operation_aborted);
            EXPECT_TRUE(early_connect_rejected);
            if (close_failure) {
                std::rethrow_exception(close_failure);
            }
            EXPECT_FALSE(client.is_connected());
            run_operation(context, client.connect());
            EXPECT_EQ(run_operation(context, client.request(make_request())).body, rpc_response);
            client.close();
        });
}

TEST_F(HttpClientLoopback, RejectsConflictingRequestFramingWithoutDisconnecting)
{
    WithPeer(
        [](tcp::socket socket) {
            EXPECT_EQ(read_request(socket).body(), rpc_request);
            reply(socket, http::status::ok, rpc_response);
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            for (const auto* name : {"Host", "Content-Length", "Transfer-Encoding", "Connection",
                                     "Upgrade", "Expect", "Trailer", "TE", "Proxy-Connection"}) {
                SCOPED_TRACE(name);
                auto request = make_request();
                request.headers.set(name, "unexpected");
                EXPECT_THROW(run_operation(context, client.request(std::move(request))),
                             std::invalid_argument);
                EXPECT_TRUE(client.is_connected());
            }
            EXPECT_EQ(run_operation(context, client.request(make_request())).body, rpc_response);
            client.close();
        });
}

TEST_F(HttpClientLoopback, HeadResponseHasNoBodyAndConnectionRemainsUsable)
{
    WithPeer(
        [](tcp::socket socket) {
            EXPECT_EQ(read_request(socket).method(), http::verb::head);
            const std::string headers = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n";
            asio::write(socket, asio::buffer(headers));
            read_request(socket);
            reply(socket, http::status::ok, rpc_response);
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            HttpRequest request;
            request.method = http::verb::head;
            const auto response = run_operation(context, client.request(std::move(request)));
            EXPECT_EQ(response.status, 200u);
            EXPECT_TRUE(response.body.empty());
            EXPECT_EQ(run_operation(context, client.request(make_request())).body, rpc_response);
            client.close();
        });
}

TEST_F(HttpClientLoopback, HeadResponseWithoutContentLengthKeepsConnectionUsable)
{
    WithPeer(
        [](tcp::socket socket) {
            EXPECT_EQ(read_request(socket).method(), http::verb::head);
            const std::string headers = "HTTP/1.1 200 OK\r\n\r\n";
            asio::write(socket, asio::buffer(headers));
            EXPECT_EQ(read_request(socket).method(), http::verb::post);
            reply(socket, http::status::ok, rpc_response);
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            HttpRequest request;
            request.method = http::verb::head;
            const auto response = run_operation(context, client.request(std::move(request)));
            EXPECT_EQ(response.status, 200u);
            EXPECT_TRUE(response.body.empty());
            EXPECT_TRUE(client.is_connected());
            EXPECT_EQ(run_operation(context, client.request(make_request())).body, rpc_response);
            client.close();
        });
}

TEST_F(HttpClientLoopback, SkipsInformationalResponses)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            const std::string interim =
                "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 103 Early Hints\r\nLink: </feed>\r\n\r\n";
            asio::write(socket, asio::buffer(interim));
            reply(socket, http::status::ok, rpc_response);
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            const auto response = run_operation(context, client.request(make_request()));
            EXPECT_EQ(response.status, 200u);
            EXPECT_EQ(response.body, rpc_response);
            client.close();
        });
}

TEST_F(HttpClientLoopback, EnforcesConfiguredResponseLimit)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            const std::string headers = "HTTP/1.1 200 OK\r\nContent-Length: 33\r\n\r\n";
            asio::write(socket, asio::buffer(headers));
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            HttpClientOptions options;
            options.max_response_body_size = 32;
            HttpClient client(endpoint(), options);
            run_operation(context, client.connect());
            expect_error([&] { run_operation(context, client.request(make_request())); },
                         http::error::body_limit);
            EXPECT_FALSE(client.is_connected());
        });
}

TEST_F(HttpClientLoopback, RequestTimeoutClosesConnection)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            HttpClientOptions options;
            options.request_timeout = 100ms;
            HttpClient client(endpoint(), options);
            run_operation(context, client.connect());
            expect_error([&] { run_operation(context, client.request(make_request())); },
                         beast::error::timeout);
            EXPECT_FALSE(client.is_connected());
        });
}

TEST_F(HttpClientLoopback, RejectsTruncatedResponse)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            const std::string partial = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc";
            asio::write(socket, asio::buffer(partial));
        },
        [&] {
            asio::io_context context;
            HttpClient client(endpoint());
            run_operation(context, client.connect());
            expect_error([&] { run_operation(context, client.request(make_request())); },
                         http::error::partial_message);
            EXPECT_FALSE(client.is_connected());
        });
}

} // namespace
