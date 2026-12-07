#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace market_maker::evm {

// Semantic aliases document intent; they do not enforce distinct types or validate values.
using Address = std::string;
using Hash = std::string;
using HexData = std::string;
using BlockNumber = std::uint64_t;
using ChainId = std::uint64_t;
using Nonce = std::uint64_t;
using BlockParameter = std::string;

struct BlockHeader {
    BlockNumber number = 0;
    // Canonical lowercase, 0x-prefixed 32-byte hashes.
    Hash hash;
    Hash parent_hash;
    // The standard JSON-RPC timestamp is in seconds.
    std::uint64_t timestamp = 0;
    std::chrono::steady_clock::time_point received_at;
};

struct ContractCall {
    // Address and ABI-encoded calldata, both as 0x-prefixed hex strings.
    Address to;
    HexData data;
};

struct TransactionReceipt {
    // Transaction and block hashes are 0x-prefixed hex strings.
    Hash transaction_hash;
    Hash block_hash;
    BlockNumber block_number = 0;
    bool succeeded = false;
};

} // namespace market_maker::evm
