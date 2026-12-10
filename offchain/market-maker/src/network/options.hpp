#pragma once

#include <chrono>
#include <cstddef>

namespace market_maker::network {

struct HttpClientOptions {
    // TCP/TLS connection phases; DNS resolution remains cancelable by close().
    std::chrono::milliseconds connect_timeout{30000};
    std::chrono::milliseconds request_timeout{30000};
    std::size_t max_response_body_size = std::size_t{1024} * 1024;
};

struct WsClientOptions {
    // The connect timeout applies to TCP, TLS, and WebSocket handshakes.
    std::chrono::milliseconds connect_timeout{30000};
    // WebSocket idle detection and ping/pong processing require receive().
    std::chrono::milliseconds idle_timeout{60000};
    std::size_t max_message_size = std::size_t{1024} * 1024;
};

} // namespace market_maker::network
