#include "endpoint.hpp"

#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace market_maker::network {
namespace {

bool contains_invalid_character(std::string_view value)
{
    return std::any_of(value.begin(), value.end(),
                       [](unsigned char ch) { return ch <= 0x20 || ch >= 0x7f; });
}

} // namespace

void validate_endpoint(const Endpoint& endpoint, std::string_view protocol)
{
    const auto& [host, port, target, tls] = endpoint;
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

} // namespace market_maker::network
