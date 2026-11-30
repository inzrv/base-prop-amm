#pragma once

#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>

#include <string>
#include <string_view>

namespace market_maker::network::detail {

void validate_endpoint(const std::string& host, const std::string& port, const std::string& target,
                       std::string_view protocol);

std::string host_header(const std::string& host, const std::string& port);

boost::asio::ssl::context make_tls_context();
void configure_tls_peer(boost::beast::ssl_stream<boost::beast::tcp_stream>& stream,
                        const std::string& host);

} // namespace market_maker::network::detail
