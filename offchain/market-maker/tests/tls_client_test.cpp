#include "network/http_client.hpp"
#include "network/ws_client.hpp"

#include <gtest/gtest.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>

#include <openssl/err.h>
#include <openssl/sslerr.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
namespace websocket = beast::websocket;
using asio::ip::tcp;
using market_maker::network::HttpClient;
using market_maker::network::HttpClientOptions;
using market_maker::network::HttpEndpoint;
using market_maker::network::HttpRequest;
using market_maker::network::WsClient;
using market_maker::network::WsClientOptions;
using market_maker::network::WsEndpoint;
using namespace std::chrono_literals;

namespace {

std::string fixture_path(const char* name)
{
    return std::string(MARKET_MAKER_TEST_TLS_DIR) + '/' + name;
}

class ScopedEnvironment {
public:
    ScopedEnvironment(const char* name, const std::string& value) : name_(name)
    {
        if (const char* previous = std::getenv(name)) {
            previous_ = previous;
        }
        if (setenv(name, value.c_str(), 1) != 0) {
            throw std::system_error(errno, std::generic_category(), "Cannot set test environment");
        }
    }

    ~ScopedEnvironment()
    {
        if (previous_) {
            setenv(name_.c_str(), previous_->c_str(), 1);
        } else {
            unsetenv(name_.c_str());
        }
    }

    ScopedEnvironment(const ScopedEnvironment&) = delete;
    ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;

private:
    std::string name_;
    std::optional<std::string> previous_;
};

void run_operation(asio::io_context& context, asio::awaitable<void> operation)
{
    std::exception_ptr failure;
    bool completed = false;
    context.restart();
    asio::co_spawn(context, std::move(operation), [&](std::exception_ptr error) {
        completed = true;
        failure = error;
        // WebSocket timers may keep the context alive between operations.
        context.stop();
    });
    context.run();
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!completed) {
        throw std::logic_error("Client completion handler was not called");
    }
}

template <typename Result>
Result run_operation(asio::io_context& context, asio::awaitable<Result> operation)
{
    std::exception_ptr failure;
    std::optional<Result> result;
    context.restart();
    asio::co_spawn(context, std::move(operation), [&](std::exception_ptr error, Result value) {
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
    return std::move(*result);
}

beast::error_code operation_error(const std::function<void()>& operation)
{
    try {
        operation();
        ADD_FAILURE() << "Operation unexpectedly succeeded";
    } catch (const boost::system::system_error& error) {
        return error.code();
    }
    return {};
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

void read_client_hello(tcp::socket& socket)
{
    // Receiving ClientHello proves TCP connected and TLS handshake is pending.
    std::array<unsigned char, 5> header{};
    asio::read(socket, asio::buffer(header));
    ASSERT_EQ(header[0], 22u);
    const auto size =
        (static_cast<std::size_t>(header[3]) << 8U) | static_cast<std::size_t>(header[4]);
    ASSERT_GE(size, 4u);
    std::vector<unsigned char> record(size);
    asio::read(socket, asio::buffer(record));
    ASSERT_EQ(record[0], 1u);
}

void close_without_tls_shutdown(tcp::socket& socket)
{
    socket.shutdown(tcp::socket::shutdown_send);
    socket.close();
}

struct HttpProtocol {
    static std::unique_ptr<HttpClient> make_client(const std::string& port,
                                                   std::chrono::milliseconds timeout = 2s)
    {
        HttpClientOptions options;
        options.connect_timeout = timeout;
        options.request_timeout = 2s;
        return std::make_unique<HttpClient>(HttpEndpoint{"127.0.0.1", port, "/", true}, options);
    }

    static void serve(tcp::socket socket, ssl::context& context, bool truncate)
    {
        ssl::stream<tcp::socket> stream(std::move(socket), context);
        stream.handshake(ssl::stream_base::server);
        beast::flat_buffer buffer;
        http::request<http::string_body> request;
        http::read(stream, buffer, request);
        EXPECT_EQ(request.body(), "request");
        if (truncate) {
            const std::string partial = "HTTP/1.1 200 OK\r\nContent-Length: 8\r\n\r\npart";
            asio::write(stream, asio::buffer(partial));
            close_without_tls_shutdown(stream.next_layer());
            return;
        }
        http::response<http::string_body> response{http::status::ok, 11};
        response.body() = "response";
        response.prepare_payload();
        http::write(stream, response);
        expect_peer_closed(stream.next_layer());
    }

    static void exchange(HttpClient& client, asio::io_context& context)
    {
        HttpRequest request;
        request.body = "request";
        const auto response = run_operation(context, client.request(std::move(request)));
        EXPECT_EQ(response.status, 200u);
        EXPECT_EQ(response.body, "response");
    }
};

struct WsProtocol {
    static std::unique_ptr<WsClient> make_client(const std::string& port,
                                                 std::chrono::milliseconds timeout = 2s)
    {
        WsClientOptions options;
        options.connect_timeout = timeout;
        options.idle_timeout = 2s;
        return std::make_unique<WsClient>(WsEndpoint{"127.0.0.1", port, "/", true}, options);
    }

    static void serve(tcp::socket socket, ssl::context& context, bool truncate)
    {
        websocket::stream<ssl::stream<tcp::socket>> stream(std::move(socket), context);
        stream.next_layer().handshake(ssl::stream_base::server);
        stream.accept();
        beast::flat_buffer buffer;
        stream.read(buffer);
        EXPECT_EQ(beast::buffers_to_string(buffer.data()), "request");
        if (truncate) {
            // A final binary frame promises eight bytes but provides only four.
            const std::array<unsigned char, 6> partial{0x82, 8, 'p', 'a', 'r', 't'};
            asio::write(stream.next_layer(), asio::buffer(partial));
            close_without_tls_shutdown(stream.next_layer().next_layer());
            return;
        }
        stream.binary(true);
        stream.write(asio::buffer(std::string("response")));
        expect_peer_closed(stream.next_layer().next_layer());
    }

    static void exchange(WsClient& client, asio::io_context& context)
    {
        run_operation(context, client.send("request"));
        const auto message = run_operation(context, client.receive());
        if (!message.has_value()) {
            ADD_FAILURE() << "WebSocket peer closed before sending a response";
            return;
        }
        EXPECT_EQ(message->payload, "response");
        EXPECT_TRUE(message->binary);
    }
};

template <typename Protocol> class TlsClientLoopback : public testing::Test {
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
        // GTest runs tests serially; CTest discovery gives each case its own process.
        trust_.emplace("SSL_CERT_FILE", fixture_path("ca.pem"));
        tls_context_.use_certificate_chain_file(fixture_path("server.pem"));
        tls_context_.use_private_key_file(fixture_path("server-key.pem"), ssl::context::pem);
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

    void ExpectCertificateRejected()
    {
        WithPeer(
            [&](tcp::socket socket) {
                ssl::stream<tcp::socket> stream(std::move(socket), tls_context_);
                EXPECT_THROW(stream.handshake(ssl::stream_base::server),
                             boost::system::system_error);
            },
            [&] {
                asio::io_context context;
                auto client = Protocol::make_client(port_);
                const auto error =
                    operation_error([&] { run_operation(context, client->connect()); });
                EXPECT_EQ(error.category(), asio::error::get_ssl_category());
                EXPECT_EQ(ERR_GET_REASON(static_cast<unsigned long>(error.value())),
                          SSL_R_CERTIFICATE_VERIFY_FAILED);
                EXPECT_FALSE(client->is_connected());
            });
    }

    asio::io_context server_context_;
    tcp::acceptor acceptor_{server_context_};
    ssl::context tls_context_{ssl::context::tls_server};
    std::optional<ScopedEnvironment> trust_;
    std::string port_;
};

using Protocols = testing::Types<HttpProtocol, WsProtocol>;
TYPED_TEST_SUITE(TlsClientLoopback, Protocols);

TYPED_TEST(TlsClientLoopback, ExchangesDataWithTrustedCertificate)
{
    this->WithPeer(
        [&](tcp::socket socket) { TypeParam::serve(std::move(socket), this->tls_context_, false); },
        [&] {
            asio::io_context context;
            auto client = TypeParam::make_client(this->port_);
            run_operation(context, client->connect());
            EXPECT_TRUE(client->is_connected());
            TypeParam::exchange(*client, context);
            EXPECT_TRUE(client->is_connected());
            client->close();
        });
}

TYPED_TEST(TlsClientLoopback, RejectsUntrustedCertificate)
{
    ScopedEnvironment trust("SSL_CERT_FILE", fixture_path("untrusted-ca.pem"));
    this->ExpectCertificateRejected();
}

TYPED_TEST(TlsClientLoopback, RejectsMismatchedHostname)
{
    this->tls_context_.use_certificate_chain_file(fixture_path("wrong-host.pem"));
    this->ExpectCertificateRejected();
}

TYPED_TEST(TlsClientLoopback, TimesOutDuringTlsHandshake)
{
    this->WithPeer(
        [&](tcp::socket socket) {
            read_client_hello(socket);
            expect_peer_closed(socket);
        },
        [&] {
            asio::io_context context;
            auto client = TypeParam::make_client(this->port_, 1s);
            const auto error = operation_error([&] { run_operation(context, client->connect()); });
            EXPECT_EQ(error, beast::error::timeout);
            EXPECT_FALSE(client->is_connected());
        });
}

TYPED_TEST(TlsClientLoopback, CancelsTlsHandshakeAndAllowsReconnect)
{
    asio::io_context context;
    auto client = TypeParam::make_client(this->port_);
    this->WithPeer(
        [&](tcp::socket socket) {
            read_client_hello(socket);
            asio::post(context, [&] { client->close(); });
            expect_peer_closed(socket);
        },
        [&] {
            const auto error = operation_error([&] { run_operation(context, client->connect()); });
            EXPECT_EQ(error, asio::error::operation_aborted);
            EXPECT_FALSE(client->is_connected());
        });
    this->WithPeer(
        [&](tcp::socket socket) { TypeParam::serve(std::move(socket), this->tls_context_, false); },
        [&] {
            run_operation(context, client->connect());
            TypeParam::exchange(*client, context);
            client->close();
        });
}

TYPED_TEST(TlsClientLoopback, RejectsTruncatedTlsMessage)
{
    this->WithPeer(
        [&](tcp::socket socket) { TypeParam::serve(std::move(socket), this->tls_context_, true); },
        [&] {
            asio::io_context context;
            auto client = TypeParam::make_client(this->port_);
            run_operation(context, client->connect());
            const auto error = operation_error([&] { TypeParam::exchange(*client, context); });
            EXPECT_EQ(error, ssl::error::stream_truncated);
            EXPECT_FALSE(client->is_connected());
        });
}

} // namespace
