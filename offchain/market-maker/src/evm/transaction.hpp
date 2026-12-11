#pragma once

#include "types.hpp"

#include <memory>
#include <string_view>

namespace market_maker::evm {

// EIP-1559 contract call: zero ETH value and an empty access list.
// Gas and fee values are bounded to uint64; fees are expressed in wei per gas.
struct CallTransaction {
    ChainId chain_id = 0;
    Nonce nonce = 0;
    std::uint64_t max_priority_fee_per_gas = 0;
    std::uint64_t max_fee_per_gas = 0;
    std::uint64_t gas_limit = 0;
    ContractCall call;
};

struct SignedTransaction {
    Hash hash;
    HexData raw;
};

// Hash raw bytes (not a hexadecimal string) using Ethereum Keccak-256.
Hash keccak256(std::string_view bytes);

class TransactionSigner {
public:
    // A 0x-prefixed 32-byte private key. The key is never included in errors.
    explicit TransactionSigner(std::string_view private_key);
    ~TransactionSigner();
    TransactionSigner(const TransactionSigner&) = delete;
    TransactionSigner& operator=(const TransactionSigner&) = delete;
    TransactionSigner(TransactionSigner&&) = delete;
    TransactionSigner& operator=(TransactionSigner&&) = delete;

    const Address& address() const noexcept;
    SignedTransaction sign(const CallTransaction& transaction) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace market_maker::evm
