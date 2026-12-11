#pragma once

#include "evm/types.hpp"

#include <chrono>
#include <string>

namespace market_maker::publication {

struct Options {
    evm::Address contract_address;
    evm::ChainId chain_id = 0;
    std::string private_key_env = "MM_PRIVATE_KEY";
    std::string symbol = "ETHUSDT";
    std::uint64_t gas_limit = 100'000;
    std::uint64_t max_fee_per_gas = 2'000'000'000;
    std::uint64_t max_priority_fee_per_gas = 1'000'000;
    std::chrono::milliseconds max_quote_age{5000};
};

void validate_options(const Options& options);

} // namespace market_maker::publication
