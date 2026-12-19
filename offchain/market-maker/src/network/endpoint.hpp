#pragma once

#include <string>
#include <string_view>

namespace market_maker::network {

struct Endpoint {
    std::string host;
    std::string port;
    std::string target;
    bool tls = true;
};

// Shared HTTP/WebSocket endpoint rules; protocol labels validation errors.
// Throws std::invalid_argument for malformed host, port, or target.
void validate_host(std::string_view host, std::string_view protocol);
void validate_target(std::string_view target, std::string_view protocol);
void validate_endpoint(const Endpoint& endpoint, std::string_view protocol);

} // namespace market_maker::network
