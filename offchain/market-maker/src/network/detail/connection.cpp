#include "connection.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/system/system_error.hpp>

#include <openssl/err.h>
#include <openssl/ssl.h>

namespace market_maker::network::detail {
namespace {

namespace asio = boost::asio;
namespace ssl = asio::ssl;

} // namespace

std::string host_header(const std::string& host, const std::string& port)
{
    const auto formatted_host = host.find(':') == std::string::npos ? host : '[' + host + ']';
    return formatted_host + ':' + port;
}

ssl::context make_tls_context()
{
    ssl::context context(ssl::context::tls_client);
    context.set_default_verify_paths();
    return context;
}

void configure_tls_peer(boost::beast::ssl_stream<boost::beast::tcp_stream>& stream,
                        const std::string& host)
{
    stream.set_verify_mode(ssl::verify_peer);
    stream.set_verify_callback(ssl::host_name_verification(host));
    boost::system::error_code error;
    asio::ip::make_address(host, error);
    if (error && !SSL_set_tlsext_host_name(stream.native_handle(), host.c_str())) {
        throw boost::system::system_error(boost::system::error_code{
            static_cast<int>(ERR_get_error()), asio::error::get_ssl_category()});
    }
}

void check_result(bool closed, const boost::system::error_code& error)
{
    if (closed) {
        throw boost::system::system_error(asio::error::operation_aborted);
    }
    if (error) {
        throw boost::system::system_error(error);
    }
}

} // namespace market_maker::network::detail
