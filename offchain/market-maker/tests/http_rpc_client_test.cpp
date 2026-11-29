#include "network/http_rpc_client.hpp"

#include <gtest/gtest.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <cerrno>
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
using market_maker::network::HttpRpcClient;
using market_maker::network::HttpRpcEndpoint;

namespace {

const std::string rpc_request =
    R"({"jsonrpc":"2.0","id":1,"method":"eth_blockNumber","params":[]})";
const std::string rpc_response = R"({"jsonrpc":"2.0","id":1,"result":"0x123"})";

std::string run_operation(asio::io_context& context, asio::awaitable<std::string> operation)
{
    std::exception_ptr failure;
    std::string response;
    bool completed = false;
    context.restart();
    asio::co_spawn(context, std::move(operation), [&](std::exception_ptr error, std::string body) {
        completed = true;
        failure = error;
        response = std::move(body);
    });
    context.run();
    EXPECT_TRUE(completed) << "Client completion handler was not called";
    if (failure) {
        std::rethrow_exception(failure);
    }
    return response;
}

std::string run_client(HttpRpcEndpoint endpoint)
{
    asio::io_context context;
    HttpRpcClient client(std::move(endpoint));
    return run_operation(context, client.request(rpc_request));
}

http::request<http::string_body> read_request(tcp::socket& socket)
{
    beast::flat_buffer buffer;
    http::request<http::string_body> request;
    http::read(socket, buffer, request);
    return request;
}

void reply(tcp::socket& socket, http::status status, const std::string& body)
{
    http::response<http::string_body> response{status, 11};
    response.set(http::field::content_type, "application/json");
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

TEST(HttpRpcClientValidation, RejectsInvalidEndpoint)
{
    for (const std::string host : {"", "bad host", "host\r\nInjected: value", "[::1]"}) {
        SCOPED_TRACE("Host: " + host);
        EXPECT_THROW(run_client({host, "80", "/", false}), std::invalid_argument);
    }
    for (const std::string port : {"", "abc", "0", "65536", "-1"}) {
        SCOPED_TRACE("Port: " + port);
        EXPECT_THROW(run_client({"127.0.0.1", port, "/", false}), std::invalid_argument);
    }
    for (const std::string target : {"", "rpc", "/bad path", "/rpc#fragment", "/rpc\r\n"}) {
        SCOPED_TRACE("Target: " + target);
        EXPECT_THROW(run_client({"127.0.0.1", "80", target, false}), std::invalid_argument);
    }
}

class HttpRpcClientLoopback : public testing::Test {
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

    HttpRpcEndpoint endpoint() const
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

TEST_F(HttpRpcClientLoopback, PostsJsonAndReturnsResponse)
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
            reply(socket, http::status::ok, rpc_response);
            expect_peer_closed(socket);
        },
        [&] { EXPECT_EQ(run_client(endpoint()), rpc_response); });
}

TEST_F(HttpRpcClientLoopback, ReturnsJsonRpcErrorBodyUnchanged)
{
    const std::string body =
        R"({"jsonrpc":"2.0","id":1,"error":{"code":-32601,"message":"Method not found"}})";
    WithPeer(
        [&](tcp::socket socket) {
            read_request(socket);
            reply(socket, http::status::ok, body);
        },
        [&] { EXPECT_EQ(run_client(endpoint()), body); });
}

TEST_F(HttpRpcClientLoopback, ReportsHttpStatusWithBoundedBody)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            reply(socket, http::status::forbidden,
                  "Access denied\r\n\t\x1b" + std::string(2048, 'x') + "omitted-tail");
            expect_peer_closed(socket);
        },
        [&] {
            try {
                run_client(endpoint());
                ADD_FAILURE() << "HTTP failure was reported as successful";
            } catch (const std::exception& error) {
                const std::string message = error.what();
                EXPECT_NE(message.find("HTTP 403"), std::string::npos);
                EXPECT_NE(message.find("Access denied"), std::string::npos);
                EXPECT_EQ(message.find("omitted-tail"), std::string::npos);
                EXPECT_EQ(message.find_first_of("\r\n\t\x1b"), std::string::npos);
                EXPECT_LT(message.size(), 2048u);
            }
        });
}

TEST_F(HttpRpcClientLoopback, SupportsSequentialRequestsOnNewConnections)
{
    WithServer(
        [&] {
            for (int i = 0; i < 2; ++i) {
                auto socket = acceptor_.accept();
                EXPECT_EQ(read_request(socket).body(), rpc_request);
                reply(socket, http::status::accepted, std::to_string(i));
                expect_peer_closed(socket);
            }
        },
        [&] {
            asio::io_context context;
            HttpRpcClient client(endpoint());
            EXPECT_EQ(run_operation(context, client.request(rpc_request)), "0");
            EXPECT_EQ(run_operation(context, client.request(rpc_request)), "1");
        });
}

TEST_F(HttpRpcClientLoopback, CanRequestAgainAfterHttpFailure)
{
    WithServer(
        [&] {
            for (const auto status : {http::status::service_unavailable, http::status::ok}) {
                auto socket = acceptor_.accept();
                read_request(socket);
                reply(socket, status, rpc_response);
            }
        },
        [&] {
            asio::io_context context;
            HttpRpcClient client(endpoint());
            EXPECT_THROW(run_operation(context, client.request(rpc_request)), std::exception);
            EXPECT_EQ(run_operation(context, client.request(rpc_request)), rpc_response);
        });
}

TEST_F(HttpRpcClientLoopback, RejectsConcurrentRequestWithoutDisruptingFirst)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            reply(socket, http::status::ok, rpc_response);
        },
        [&] {
            asio::io_context context;
            HttpRpcClient client(endpoint());
            std::array<std::exception_ptr, 2> failures{};
            std::array<std::string, 2> responses;
            std::array<bool, 2> completed{};
            for (std::size_t i = 0; i < failures.size(); ++i) {
                asio::co_spawn(context, client.request(rpc_request),
                               [&, i](std::exception_ptr error, std::string response) {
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
                    EXPECT_EQ(responses[i], rpc_response);
                    ++succeeded;
                }
            }
            EXPECT_EQ(rejected, 1u);
            EXPECT_EQ(succeeded, 1u);
        });
}

TEST_F(HttpRpcClientLoopback, StopBeforeRequestPreventsConnection)
{
    asio::io_context context;
    HttpRpcClient client(endpoint());
    auto operation = client.request(rpc_request);
    client.stop();
    client.stop();
    try {
        run_operation(context, std::move(operation));
        ADD_FAILURE() << "Stopped request was reported as successful";
    } catch (const boost::system::system_error& error) {
        EXPECT_EQ(error.code(), asio::error::operation_aborted);
    }

    acceptor_.non_blocking(true);
    tcp::socket socket(server_context_);
    beast::error_code error;
    acceptor_.accept(socket, error);
    EXPECT_TRUE(error == asio::error::would_block || error == asio::error::try_again)
        << "Stopped client initiated a TCP connection";
}

TEST_F(HttpRpcClientLoopback, StopsPendingResponseAndRejectsFutureRequests)
{
    asio::io_context context;
    HttpRpcClient client(endpoint());
    WithPeer(
        [&](tcp::socket socket) {
            read_request(socket);
            // Leave the response pending and cancel on the client's I/O thread.
            asio::post(context, [&] { client.stop(); });
            expect_peer_closed(socket);
        },
        [&] {
            for (int i = 0; i < 2; ++i) {
                try {
                    run_operation(context, client.request(rpc_request));
                    ADD_FAILURE() << "Stopped request was reported as successful";
                } catch (const boost::system::system_error& error) {
                    EXPECT_EQ(error.code(), asio::error::operation_aborted);
                }
            }
        });
}

TEST_F(HttpRpcClientLoopback, RejectsOversizedResponse)
{
    WithPeer(
        [](tcp::socket socket) {
            read_request(socket);
            const std::string headers = "HTTP/1.1 200 OK\r\nContent-Length: 1048577\r\n\r\n";
            asio::write(socket, asio::buffer(headers));
            expect_peer_closed(socket);
        },
        [&] {
            try {
                run_client(endpoint());
                ADD_FAILURE() << "Oversized response was accepted";
            } catch (const boost::system::system_error& error) {
                EXPECT_EQ(error.code(), http::error::body_limit);
            }
        });
}

} // namespace
