#include "http_rpc_client.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/system/system_error.hpp>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <stdexcept>
#include <type_traits>

namespace market_maker::network {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
using namespace std::chrono_literals;

bool contains_invalid_character(const std::string& value)
{
    return std::any_of(value.begin(), value.end(),
                       [](unsigned char ch) { return ch <= 0x20 || ch >= 0x7f; });
}

void validate(const HttpRpcEndpoint& endpoint)
{
    if (endpoint.host.empty() || contains_invalid_character(endpoint.host) ||
        endpoint.host.find_first_of("/[]?#@\\") != std::string::npos) {
        throw std::invalid_argument(
            "HTTP RPC host must be a hostname or an unbracketed IP address");
    }
    unsigned port = 0;
    const auto parsed =
        std::from_chars(endpoint.port.data(), endpoint.port.data() + endpoint.port.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != endpoint.port.data() + endpoint.port.size() ||
        port == 0 || port > 65535) {
        throw std::invalid_argument("HTTP RPC port must be a number between 1 and 65535");
    }
    if (endpoint.target.empty() || endpoint.target.front() != '/' ||
        contains_invalid_character(endpoint.target) ||
        endpoint.target.find('#') != std::string::npos) {
        throw std::invalid_argument("HTTP RPC target must be an encoded path with no fragment");
    }
}

std::string host_header(const HttpRpcEndpoint& endpoint)
{
    const auto host =
        endpoint.host.find(':') == std::string::npos ? endpoint.host : '[' + endpoint.host + ']';
    return host + ':' + endpoint.port;
}

std::string response_error(const http::response<http::string_body>& response)
{
    std::string details = "HTTP " + std::to_string(response.result_int()) + ' ' +
                          std::string(response.reason().substr(0, 128));
    if (!response.body().empty()) {
        details += "; response: " + response.body().substr(0, 1024);
        if (response.body().size() > 1024) {
            details += "...";
        }
    }
    for (char& ch : details) {
        if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) {
            ch = ' ';
        }
    }
    return details;
}

} // namespace

HttpRpcClient::HttpRpcClient(HttpRpcEndpoint endpoint) : endpoint_(std::move(endpoint)) {}

void HttpRpcClient::close_connection()
{
    if (plain_stream_) {
        plain_stream_->close();
    }
    if (tls_stream_) {
        beast::get_lowest_layer(*tls_stream_).close();
    }
    if (resolver_) {
        resolver_->cancel();
    }
}

void HttpRpcClient::reset_connection()
{
    close_connection();
    tls_stream_.reset();
    plain_stream_.reset();
    tls_context_.reset();
    resolver_.reset();
    active_ = false;
}

void HttpRpcClient::stop()
{
    stopped_ = true;
    // Pending operations still refer to the streams until request() resumes.
    close_connection();
}

void HttpRpcClient::check_result(const boost::system::error_code& error) const
{
    if (stopped_) {
        throw boost::system::system_error(asio::error::operation_aborted);
    }
    if (error) {
        throw boost::system::system_error(error);
    }
}

template <typename Stream>
asio::awaitable<std::string> HttpRpcClient::exchange(Stream& stream,
                                                     const Tcp::resolver::results_type& addresses,
                                                     std::string message)
{
    boost::system::error_code error;
    auto& transport = beast::get_lowest_layer(stream);
    transport.expires_after(30s);
    co_await transport.async_connect(addresses, asio::redirect_error(asio::use_awaitable, error));
    check_result(error);

    if constexpr (std::is_same_v<Stream, TlsStream>) {
        transport.expires_after(30s);
        co_await stream.async_handshake(ssl::stream_base::client,
                                        asio::redirect_error(asio::use_awaitable, error));
        check_result(error);
    }

    http::request<http::string_body> request{http::verb::post, endpoint_.target, 11};
    request.set(http::field::host, host_header(endpoint_));
    request.set(http::field::content_type, "application/json");
    request.set(http::field::accept, "application/json");
    request.keep_alive(false);
    request.body() = std::move(message);
    request.prepare_payload();

    transport.expires_after(30s);
    co_await http::async_write(stream, request, asio::redirect_error(asio::use_awaitable, error));
    check_result(error);

    beast::flat_buffer buffer;
    http::response_parser<http::string_body> parser;
    parser.body_limit(1024 * 1024);
    transport.expires_after(30s);
    co_await http::async_read(stream, buffer, parser,
                              asio::redirect_error(asio::use_awaitable, error));
    check_result(error);
    auto response = parser.release();
    if (response.result_int() < 200 || response.result_int() >= 300) {
        throw std::runtime_error(response_error(response));
    }

    if constexpr (std::is_same_v<Stream, TlsStream>) {
        transport.expires_after(30s);
        co_await stream.async_shutdown(asio::redirect_error(asio::use_awaitable, error));
        // Only tolerate a missing close_notify after a complete HTTP message.
        if (error == asio::error::eof || error == ssl::error::stream_truncated) {
            error.clear();
        }
        check_result(error);
    }
    co_return std::move(response.body());
}

asio::awaitable<std::string> HttpRpcClient::request(std::string message) &
{
    check_result({});
    if (active_) {
        throw std::logic_error("HTTP RPC client already has an active request");
    }
    validate(endpoint_);
    active_ = true;

    try {
        const auto executor = co_await asio::this_coro::executor;
        resolver_.emplace(executor);
        boost::system::error_code error;
        const auto addresses = co_await resolver_->async_resolve(
            endpoint_.host, endpoint_.port, asio::redirect_error(asio::use_awaitable, error));
        check_result(error);

        std::string response;
        if (endpoint_.tls) {
            tls_context_.emplace(ssl::context::tls_client);
            tls_context_->set_default_verify_paths();
            auto& stream = tls_stream_.emplace(executor, *tls_context_);
            stream.set_verify_mode(ssl::verify_peer);
            stream.set_verify_callback(ssl::host_name_verification(endpoint_.host));
            asio::ip::make_address(endpoint_.host, error);
            if (error &&
                !SSL_set_tlsext_host_name(stream.native_handle(), endpoint_.host.c_str())) {
                throw boost::system::system_error(boost::system::error_code{
                    static_cast<int>(ERR_get_error()), asio::error::get_ssl_category()});
            }
            response = co_await exchange(stream, addresses, std::move(message));
        } else {
            auto& stream = plain_stream_.emplace(executor);
            response = co_await exchange(stream, addresses, std::move(message));
        }
        reset_connection();
        co_return response;
    } catch (...) {
        reset_connection();
        throw;
    }
}

} // namespace market_maker::network
