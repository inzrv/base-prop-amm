#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace market_maker::evm {

struct BlockHeader {
    std::uint64_t number = 0;
    // Canonical lowercase, 0x-prefixed 32-byte hashes.
    std::string hash;
    std::string parent_hash;
    // The standard JSON-RPC timestamp is in seconds.
    std::uint64_t timestamp = 0;
    std::chrono::steady_clock::time_point received_at;
};

struct ContractCall {
    // Address and ABI-encoded calldata, both as 0x-prefixed hex strings.
    std::string to;
    std::string data;
};

struct TransactionReceipt {
    // Transaction and block hashes are 0x-prefixed hex strings.
    std::string transaction_hash;
    std::string block_hash;
    std::uint64_t block_number = 0;
    bool succeeded = false;
};

} // namespace market_maker::evm
