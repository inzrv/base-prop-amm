#pragma once

#include "market_data/events.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace market_maker::publication {

struct TransactionAttempt {
    // Both values are 0x-prefixed hex. Compute the hash from the signed bytes
    // and retain this record before awaiting the submission RPC.
    std::string transaction_hash;
    std::string signed_transaction;
    market_data::QuoteUpdate source_quote;
    // The start of submission does not imply acceptance by the node.
    std::chrono::steady_clock::time_point submission_started_at;
};

struct PendingPublication {
    std::uint64_t nonce = 0;
    // Replacements share a nonce, but any previously submitted attempt may be mined.
    std::vector<TransactionAttempt> attempts;
};

} // namespace market_maker::publication
