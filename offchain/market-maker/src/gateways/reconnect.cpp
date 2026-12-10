#include "reconnect.hpp"

#include <stdexcept>

namespace market_maker::gateways {

void validate_reconnect_options(const ReconnectOptions& options)
{
    if (options.initial_delay.count() <= 0 || options.max_delay < options.initial_delay) {
        throw std::invalid_argument("Gateway reconnect delays must be positive and ordered");
    }
}

std::chrono::milliseconds next_delay(std::chrono::milliseconds current,
                                     std::chrono::milliseconds maximum) noexcept
{
    return current >= maximum - current ? maximum : current * 2;
}

} // namespace market_maker::gateways
