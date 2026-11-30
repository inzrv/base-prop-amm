#include "connection.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/system/system_error.hpp>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace market_maker::network::detail {
namespace {

namespace asio = boost::asio;
namespace ssl = asio::ssl;

bool contains_invalid_character(std::string_view value)
{
    return std::any_of(value.begin(), value.end(),
                       [](unsigned char ch) { return ch <= 0x20 || ch >= 0x7f; });
}

} // namespace

void validate_endpoint(const std::string& host, const std::string& port, const std::string& target,
                       std::string_view protocol)
{
    if (host.empty() || contains_invalid_character(host) ||
        host.find_first_of("/[]?#@\\") != std::string::npos) {
        throw std::invalid_argument(std::string(protocol) +
                                    " host must be a hostname or an unbracketed IP address");
    }
    unsigned port_number = 0;
    const auto parsed = std::from_chars(port.data(), port.data() + port.size(), port_number);
    if (parsed.ec != std::errc{} || parsed.ptr != port.data() + port.size() || port_number == 0 ||
        port_number > 65535) {
        throw std::invalid_argument(std::string(protocol) +
                                    " port must be a number between 1 and 65535");
    }
    if (target.empty() || target.front() != '/' || contains_invalid_character(target) ||
        target.find('#') != std::string::npos) {
        throw std::invalid_argument(std::string(protocol) +
                                    " target must be an encoded path with no fragment");
    }
}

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

} // namespace market_maker::network::detail
