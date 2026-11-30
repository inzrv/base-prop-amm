#include "network/detail/connection.hpp"

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>

#include <openssl/ssl.h>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace detail = market_maker::network::detail;

namespace {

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
