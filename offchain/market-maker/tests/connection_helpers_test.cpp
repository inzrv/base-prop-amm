#include "network/detail/connection.hpp"
#include "network/endpoint.hpp"

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>

#include <openssl/ssl.h>

#include <stdexcept>
#include <string>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace detail = market_maker::network::detail;

namespace {

TEST(ConnectionHelpers, ValidatesEndpointFields)
{
    using market_maker::network::validate_endpoint;
    EXPECT_NO_THROW(validate_endpoint({"::1", "443", "/ws?pair=ETHUSDC"}, "test"));
    for (const std::string host : {"", "bad host", "host\r\nInjected: value", "[::1]",
                                   "example.com:443", "127.0.0.1:8545", "bad::address"}) {
        SCOPED_TRACE(host);
        EXPECT_THROW(validate_endpoint({host, "80", "/"}, "test"), std::invalid_argument);
    }
    for (const std::string port : {"", "abc", "0", "65536", "-1"}) {
        SCOPED_TRACE(port);
        EXPECT_THROW(validate_endpoint({"localhost", port, "/"}, "test"), std::invalid_argument);
    }
    for (const std::string target : {"", "rpc", "/bad path", "/rpc#fragment", "/rpc\r\n"}) {
        SCOPED_TRACE(target);
        EXPECT_THROW(validate_endpoint({"localhost", "80", target}, "test"), std::invalid_argument);
    }
}

TEST(ConnectionHelpers, FormatsHostHeader)
{
    EXPECT_EQ(detail::host_header("localhost", "80"), "localhost:80");
    EXPECT_EQ(detail::host_header("127.0.0.1", "443"), "127.0.0.1:443");
    EXPECT_EQ(detail::host_header("2001:db8::1", "8443"), "[2001:db8::1]:8443");
}

TEST(ConnectionHelpers, ConfiguresPeerVerificationAndDnsSni)
{
    asio::io_context context;
    asio::ssl::context tls_context(asio::ssl::context::tls_client);
    beast::ssl_stream<beast::tcp_stream> stream(context, tls_context);

    detail::configure_tls_peer(stream, "localhost");

    EXPECT_EQ(SSL_get_verify_mode(stream.native_handle()), SSL_VERIFY_PEER);
    EXPECT_STREQ(SSL_get_servername(stream.native_handle(), TLSEXT_NAMETYPE_host_name),
                 "localhost");
}

TEST(ConnectionHelpers, OmitsSniForIpAddresses)
{
    for (const std::string host : {"127.0.0.1", "::1"}) {
        SCOPED_TRACE(host);
        asio::io_context context;
        asio::ssl::context tls_context(asio::ssl::context::tls_client);
        beast::ssl_stream<beast::tcp_stream> stream(context, tls_context);

        detail::configure_tls_peer(stream, host);

        EXPECT_EQ(SSL_get_verify_mode(stream.native_handle()), SSL_VERIFY_PEER);
        EXPECT_EQ(SSL_get_servername(stream.native_handle(), TLSEXT_NAMETYPE_host_name), nullptr);
    }
}

} // namespace
