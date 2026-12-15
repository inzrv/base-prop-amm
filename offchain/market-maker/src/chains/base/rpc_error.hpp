#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace market_maker::chains::base {

// Node rejection, distinct from HTTP/protocol and transport failures.
class RpcError : public std::runtime_error {
public:
    RpcError(std::int64_t code, std::string message, std::string data)
        : std::runtime_error("Base RPC error " + std::to_string(code) + ": " + message),
          code_(code), message_(std::move(message)), data_(std::move(data))
    {
    }
    std::int64_t code() const noexcept
    {
        return code_;
    }
    const std::string& message() const noexcept
    {
        return message_;
    }
    // Serialized JSON, or empty when the error has no data field.
    const std::string& data() const noexcept
    {
        return data_;
    }

private:
    std::int64_t code_;
    std::string message_;
    std::string data_;
};

} // namespace market_maker::chains::base
