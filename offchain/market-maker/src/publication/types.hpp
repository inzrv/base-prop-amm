#pragma once

#include "evm/types.hpp"
#include "fees.hpp"

#include <chrono>
#include <optional>
#include <vector>

namespace market_maker::publication {

struct TransactionAttempt {
    // Retain the hash before awaiting the node's response, even if it is lost.
    evm::Hash transaction_hash;
    std::uint64_t update_id = 0;
    Fees fees;
    evm::BlockNumber submitted_at_block = 0;
    // Each replacement has its own deadline. A midpoint update never expires on chain.
    std::optional<std::uint64_t> valid_until = std::nullopt;
    // The start of submission does not imply acceptance by the node.
    std::chrono::steady_clock::time_point submission_started_at;
};

struct PendingPublication {
    evm::Nonce nonce = 0;
    // Replacements share a nonce, but any previously submitted attempt may be mined.
    std::vector<TransactionAttempt> attempts;
};

} // namespace market_maker::publication
