#pragma once

#include <chrono>

namespace market_maker::gateways {

struct ReconnectOptions {
    std::chrono::milliseconds initial_delay{1000};
    std::chrono::milliseconds max_delay{30000};
};

// Delays must be positive, with max_delay at least initial_delay.
void validate_reconnect_options(const ReconnectOptions& options);

// Requires 0 < current <= maximum, obtained from validated reconnect options.
// Double the delay without overflowing, saturating at maximum.
std::chrono::milliseconds next_delay(std::chrono::milliseconds current,
                                     std::chrono::milliseconds maximum) noexcept;

} // namespace market_maker::gateways
