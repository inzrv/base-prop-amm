#pragma once

#include "evm/types.hpp"

#include <string>
#include <string_view>

namespace market_maker::chains::base::detail {

std::string subscription_request();

// Parse the response to request 1 and return its opaque subscription ID.
// Invalid messages and JSON-RPC errors throw std::runtime_error.
std::string parse_subscription_response(std::string_view payload);

// Parse a newHeads notification for the acknowledged subscription.
// Extra header fields are ignored; required fields are validated exactly.
evm::BlockHeader parse_block_notification(std::string_view payload,
                                          std::string_view subscription_id);

} // namespace market_maker::chains::base::detail
