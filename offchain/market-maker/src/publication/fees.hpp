#pragma once

#include <cstdint>
#include <optional>

namespace market_maker::publication {

struct Fees {
    std::uint64_t max_fee_per_gas = 0;
    std::uint64_t max_priority_fee_per_gas = 0;
};

// Each EIP-1559 fee must increase by at least 10% of its previous value.
// Round up in wei without multiplying the input or overflowing at the cap.
inline std::optional<Fees> replacement_fees(Fees previous, std::uint64_t cap)
{
    const auto increase = [](std::uint64_t fee) { return fee / 10 + (fee % 10 != 0); };
    const auto delta = increase(previous.max_fee_per_gas);
    if (previous.max_priority_fee_per_gas > previous.max_fee_per_gas ||
        previous.max_fee_per_gas > cap || delta > cap - previous.max_fee_per_gas) {
        return std::nullopt;
    }
    // The priority fee is bounded by the max fee, and the bump is monotonic.
    return Fees{previous.max_fee_per_gas + delta,
                previous.max_priority_fee_per_gas + increase(previous.max_priority_fee_per_gas)};
}

} // namespace market_maker::publication
