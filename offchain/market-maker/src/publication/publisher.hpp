#pragma once

#include "options.hpp"
#include "types.hpp"
#include "evm/transaction.hpp"
#include "market_data/events.hpp"

#include <boost/asio/awaitable.hpp>
#include <spdlog/fwd.h>

namespace market_maker::chains::base {
class BaseGateway;
}

namespace market_maker::publication {

// One signer, one outstanding nonce. Application serializes these operations
// on the gateway's executor and owns the block snapshot until they complete.
class Publisher {
public:
    Publisher(Options options, chains::base::BaseGateway& gateway, spdlog::logger& logger);

    const evm::Address& address() const noexcept
    {
        return signer_.address();
    }
    const PendingPublication* pending() const noexcept
    {
        return pending_ ? &*pending_ : nullptr;
    }

    // Reconcile receipts even if the market feed is down. Only then can the
    // caller take a fresh quote and submit for this block and nonce.
    boost::asio::awaitable<bool> prepare(const evm::BlockHeader& block, evm::Nonce nonce);
    boost::asio::awaitable<void> submit(const evm::BlockHeader& block, evm::Nonce nonce,
                                        market_data::QuoteUpdate quote);
    void stop() noexcept
    {
        stopped_ = true;
    }

private:
    boost::asio::awaitable<void> verify_contract();
    boost::asio::awaitable<bool> reconcile(const evm::BlockHeader& block,
                                           const PendingPublication& pending);
    boost::asio::awaitable<void> check_revert(const evm::BlockHeader& block,
                                              const evm::TransactionReceipt& receipt,
                                              const TransactionAttempt& attempt);
    boost::asio::awaitable<void> broadcast(const PendingPublication& pending, evm::HexData raw);
    std::optional<Fees> fees_for(std::uint64_t update_id) const;

    Options options_;
    chains::base::BaseGateway& gateway_;
    spdlog::logger& logger_;
    evm::TransactionSigner signer_;
    bool verified_ = false;
    bool stopped_ = false;
    std::optional<std::uint64_t> last_processed_update_;
    std::optional<PendingPublication> pending_;
};

} // namespace market_maker::publication
