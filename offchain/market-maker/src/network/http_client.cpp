#include "http_client.hpp"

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
#include <cassert>
#include <charconv>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace market_maker::network {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;

bool contains_invalid_character(const std::string& value)
{
    return std::any_of(value.begin(), value.end(),
                       [](unsigned char ch) { return ch <= 0x20 || ch >= 0x7f; });
}

void validate(const HttpEndpoint& endpoint, const HttpClientOptions& options)
{
    if (endpoint.host.empty() || contains_invalid_character(endpoint.host) ||
        endpoint.host.find_first_of("/[]?#@\\") != std::string::npos) {
        throw std::invalid_argument("HTTP host must be a hostname or an unbracketed IP address");
    }
    unsigned port = 0;
    const auto parsed =
        std::from_chars(endpoint.port.data(), endpoint.port.data() + endpoint.port.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != endpoint.port.data() + endpoint.port.size() ||
        port == 0 || port > 65535) {
        throw std::invalid_argument("HTTP port must be a number between 1 and 65535");
    }
    if (endpoint.target.empty() || endpoint.target.front() != '/' ||
        contains_invalid_character(endpoint.target) ||
        endpoint.target.find('#') != std::string::npos) {
        throw std::invalid_argument("HTTP target must be an encoded path with no fragment");
    }
    if (options.connect_timeout.count() <= 0 || options.request_timeout.count() <= 0 ||
        options.max_response_body_size == 0) {
        throw std::invalid_argument("HTTP timeouts and response body limit must be positive");
    }
}

void validate(const HttpRequest& message)
{
    if (message.method == http::verb::unknown || message.method == http::verb::connect) {
        throw std::invalid_argument("HTTP method is unsupported");
    }
    for (const auto& field : message.headers) {
        switch (field.name()) {
        case http::field::host:
        case http::field::content_length:
        case http::field::transfer_encoding:
        case http::field::connection:
        case http::field::upgrade:
        case http::field::expect:
        case http::field::trailer:
        case http::field::te:
            throw std::invalid_argument(
                "HTTP connection and framing headers are client-controlled");
        default:
            break;
        }
        if (beast::iequals(field.name_string(), "Proxy-Connection")) {
            throw std::invalid_argument("HTTP connection headers are client-controlled");
        }
        const auto valid_name = [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                   (ch >= '0' && ch <= '9') ||
                   (ch < 0x7f && std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(ch)) !=
                                     std::string_view::npos);
        };
        if (field.name_string().empty() ||
            !std::all_of(field.name_string().begin(), field.name_string().end(), valid_name) ||
            std::any_of(field.value().begin(), field.value().end(),
                        [](unsigned char ch) { return (ch < 0x20 && ch != '\t') || ch == 0x7f; })) {
            throw std::invalid_argument("HTTP header contains invalid characters");
        }
    }
}

std::string host_header(const HttpEndpoint& endpoint)
{
    const auto host =
        endpoint.host.find(':') == std::string::npos ? endpoint.host : '[' + endpoint.host + ']';
    return host + ':' + endpoint.port;
}

} // namespace

void HttpClient::State::check_can_begin(Operation operation) const
{
    if (operation == Operation::connect) {
        if (phase_ != Phase::disconnected) {
            throw std::logic_error("HTTP client is connected or has an active operation");
        }
    } else {
        if (has_pending_operation()) {
            throw std::logic_error("HTTP client already has an active operation");
        }
        if (!is_connected()) {
            throw boost::system::system_error(asio::error::not_connected);
        }
    }
}

void HttpClient::State::begin(Operation operation)
{
    check_can_begin(operation);
    phase_ = operation == Operation::connect ? Phase::connecting : Phase::requesting;
}

void HttpClient::State::finish([[maybe_unused]] Operation operation) noexcept
{
    assert(phase_ == Phase::closing ||
           phase_ == (operation == Operation::connect ? Phase::connecting : Phase::requesting));
    phase_ = phase_ == Phase::closing ? Phase::disconnected : Phase::connected;
}

void HttpClient::State::close() noexcept
{
    phase_ = has_pending_operation() ? Phase::closing : Phase::disconnected;
}

bool HttpClient::State::is_connected() const noexcept
{
    return phase_ == Phase::connected || phase_ == Phase::requesting;
}

bool HttpClient::State::is_closed() const noexcept
{
    return phase_ == Phase::disconnected || phase_ == Phase::closing;
}

bool HttpClient::State::has_pending_operation() const noexcept
{
    return phase_ == Phase::connecting || phase_ == Phase::requesting || phase_ == Phase::closing;
}

HttpClient::HttpClient(HttpEndpoint endpoint, HttpClientOptions options)
    : endpoint_(std::move(endpoint)), options_(options)
{
}

bool HttpClient::is_connected() const noexcept
{
    return state_.is_connected();
}

void HttpClient::close_transport()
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

void HttpClient::reset_connection()
{
    close_transport();
    tls_stream_.reset();
    plain_stream_.reset();
    tls_context_.reset();
    resolver_.reset();
    buffer_.consume(buffer_.size());
}

void HttpClient::close()
{
    state_.close();
    close_transport();
    // Composed operations retain stream/buffer references until they complete.
    if (!state_.has_pending_operation()) {
        reset_connection();
    }
}

void HttpClient::check_result(const boost::system::error_code& error) const
{
    if (state_.is_closed()) {
        throw boost::system::system_error(asio::error::operation_aborted);
    }
    if (error) {
        throw boost::system::system_error(error);
    }
}

template <typename Stream>
asio::awaitable<void> HttpClient::establish(Stream& stream,
                                            const Tcp::resolver::results_type& addresses)
{
    boost::system::error_code error;
    auto& transport = beast::get_lowest_layer(stream);
    transport.expires_after(options_.connect_timeout);
    co_await transport.async_connect(addresses, asio::redirect_error(asio::use_awaitable, error));
    check_result(error);
    if constexpr (std::is_same_v<Stream, TlsStream>) {
        transport.expires_after(options_.connect_timeout);
        co_await stream.async_handshake(ssl::stream_base::client,
                                        asio::redirect_error(asio::use_awaitable, error));
        check_result(error);
    }
    transport.expires_never();
}

asio::awaitable<void> HttpClient::connect() &
{
    state_.begin(Operation::connect);
    try {
        validate(endpoint_, options_);
        reset_connection();
        const auto executor = co_await asio::this_coro::executor;
        resolver_.emplace(executor);
        boost::system::error_code error;
        const auto addresses = co_await resolver_->async_resolve(
            endpoint_.host, endpoint_.port, asio::redirect_error(asio::use_awaitable, error));
        check_result(error);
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
            co_await establish(stream, addresses);
        } else {
            auto& stream = plain_stream_.emplace(executor);
            co_await establish(stream, addresses);
        }
    } catch (...) {
        close();
        state_.finish(Operation::connect);
        reset_connection();
        throw;
    }
    state_.finish(Operation::connect);
}

template <typename Stream>
asio::awaitable<HttpResponse> HttpClient::exchange(Stream& stream,
                                                   http::request<http::string_body> message)
{
    boost::system::error_code error;
    auto& transport = beast::get_lowest_layer(stream);
    // One deadline covers the complete write and final response, including 1xx.
    transport.expires_after(options_.request_timeout);
    co_await http::async_write(stream, message, asio::redirect_error(asio::use_awaitable, error));
    check_result(error);

    for (;;) {
        http::response_parser<http::string_body> parser;
        parser.body_limit(options_.max_response_body_size);
        parser.skip(message.method() == http::verb::head);
        co_await http::async_read(stream, buffer_, parser,
                                  asio::redirect_error(asio::use_awaitable, error));
        // In particular, never reinterpret TLS stream_truncated as HTTP EOF.
        check_result(error);
        // The parser retains the HEAD request's body-skipping context.
        const bool keep_alive = parser.keep_alive();
        auto response = parser.release();
        if (response.result_int() == 101) {
            throw boost::system::system_error(
                boost::system::errc::make_error_code(boost::system::errc::protocol_error),
                "HTTP protocol upgrades are unsupported");
        }
        if (response.result_int() < 200) {
            continue;
        }
        transport.expires_never();
        if (!keep_alive) {
            // The complete response is usable even though the connection is not.
            close();
        }
        HttpResponse result;
        result.status = response.result_int();
        result.headers = std::move(response.base());
        result.body = std::move(response.body());
        co_return result;
    }
}

asio::awaitable<HttpResponse> HttpClient::request(HttpRequest message) &
{
    state_.check_can_begin(Operation::request);
    validate(message);
    http::request<http::string_body> outgoing{message.method, endpoint_.target, 11};
    for (const auto& field : message.headers) {
        outgoing.insert(field.name_string(), field.value());
    }
    outgoing.set(http::field::host, host_header(endpoint_));
    outgoing.keep_alive(true);
    outgoing.body() = std::move(message.body);
    outgoing.prepare_payload();

    HttpResponse response;
    state_.begin(Operation::request);
    try {
        if (tls_stream_) {
            auto& stream = *tls_stream_;
            response = co_await exchange(stream, std::move(outgoing));
        } else if (plain_stream_) {
            auto& stream = *plain_stream_;
            response = co_await exchange(stream, std::move(outgoing));
        } else {
            throw boost::system::system_error(asio::error::not_connected);
        }
    } catch (...) {
        close();
        state_.finish(Operation::request);
        reset_connection();
        throw;
    }
    state_.finish(Operation::request);
    if (state_.is_closed()) {
        reset_connection();
    }
    co_return response;
}

} // namespace market_maker::network
