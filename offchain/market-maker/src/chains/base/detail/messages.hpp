#pragma once

#include "evm/types.hpp"

#include <boost/json/value.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace market_maker::chains::base::detail {

std::string subscription_request();

std::uint64_t quantity_field(const boost::json::object& object, const char* field);
evm::Hash hash_field(const boost::json::object& object, const char* field);

// Validate a JSON-RPC response and return its owning result (including null).
// Node errors throw RpcError with code/message/data; malformed responses throw
// std::runtime_error. Request IDs must be matching unsigned 64-bit integers.
boost::json::value parse_rpc_response(std::string_view payload, std::uint64_t expected_id);

// Parse the response to request 1 and return its opaque subscription ID.
// Uses the same envelope/error rules as parse_rpc_response; result must be nonempty text.
std::string parse_subscription_response(std::string_view payload);

// Parse a newHeads notification for the acknowledged subscription.
// Extra header fields are ignored; required fields are validated exactly.
evm::BlockHeader parse_block_notification(std::string_view payload,
                                          std::string_view subscription_id);

} // namespace market_maker::chains::base::detail
