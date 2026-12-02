#pragma once

#include <cstdint>
#include <string>

namespace market_maker::evm {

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
