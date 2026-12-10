#pragma once

#include "evm/types.hpp"
#include "gateways/events.hpp"

#include <variant>

namespace market_maker::chains::base {

// Connected means that the newHeads subscription was acknowledged.
using BaseEvent = std::variant<evm::BlockHeader, gateways::ConnectionEvent>;

} // namespace market_maker::chains::base
