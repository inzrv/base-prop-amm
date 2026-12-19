#include "publisher.hpp"
#include "price_feed.hpp"
#include "chains/base/base_gateway.hpp"

#include <spdlog/logger.h>

#include <algorithm>
#include <cstdlib>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace market_maker::publication {
namespace asio = boost::asio;
namespace {

std::string_view private_key(const Options& options)
{
    validate_options(options);
    const char* key = std::getenv(options.private_key_env.c_str());
    if (!key || !*key) {
        throw std::invalid_argument("Publication private key environment variable is not set: " +
                                    options.private_key_env);
    }
    return key;
}

} // namespace

Publisher::Publisher(Options options, chains::base::BaseGateway& gateway, spdlog::logger& logger)
    : options_(std::move(options)), gateway_(gateway), logger_(logger),
      signer_(private_key(options_))
{
}

asio::awaitable<void> Publisher::verify_contract()
{
    const auto chain_id = co_await gateway_.chain_id();
    if (stopped_) {
        co_return;
    }
    if (chain_id != options_.chain_id) {
        throw std::runtime_error("Publication chain ID does not match the RPC node");
    }
    const auto read = [this](std::string_view signature) {
        return gateway_.call({options_.contract_address, evm::keccak256(signature).substr(0, 10)});
    };
    const auto publisher = co_await read("publisher()");
    if (stopped_) {
        co_return;
    }
    if (publisher != "0x" + std::string(24, '0') + address().substr(2)) {
        throw std::runtime_error("Contract publisher does not match the transaction signer");
    }
    const auto decimals = co_await read("DECIMALS()");
    if (stopped_) {
        co_return;
    }
    if (decimals != "0x" + std::string(63, '0') + "8") {
        throw std::runtime_error("Publication contract must use 8 decimals");
    }
    if (options_.pool) {
        // An expired transaction consumes its nonce without updating the pool.
        const auto stored_id = pool_quote_id(co_await read("quote()"));
        last_processed_update_ = std::max(last_processed_update_.value_or(0), stored_id);
    }
    verified_ = true;
    logger_.info("Publisher ready: chain={} contract={} address={} symbol={}", chain_id,
                 options_.contract_address, address(), options_.symbol);
}

asio::awaitable<void> Publisher::check_revert(const evm::BlockHeader& block,
                                              const evm::TransactionReceipt& receipt,
                                              const TransactionAttempt& attempt)
{
    if (!attempt.valid_until) {
        throw std::runtime_error("PriceFeed transaction reverted: " + attempt.transaction_hash);
    }
    // Receipt indexing may lag. Only the inclusion block determines expiry.
    auto included_at = block.timestamp;
    if (receipt.block_number != block.number && included_at >= *attempt.valid_until) {
        included_at = co_await gateway_.block_timestamp(receipt.block_hash);
    }
    if (included_at < *attempt.valid_until) {
        throw std::runtime_error("FixedPricePool transaction reverted: " +
                                 attempt.transaction_hash);
    }
}

asio::awaitable<bool> Publisher::reconcile(const evm::BlockHeader& block,
                                           const PendingPublication& pending)
{
    // An earlier attempt can win even after a replacement was accepted.
    for (const auto& attempt : std::views::reverse(pending.attempts)) {
        const auto receipt = co_await gateway_.get_transaction_receipt(attempt.transaction_hash);
        if (stopped_) {
            co_return false;
        }
        if (!receipt) {
            continue;
        }
        if (receipt->block_number > block.number) {
            co_return false;
        }
        if (receipt->block_number == block.number && receipt->block_hash != block.hash) {
            throw std::runtime_error("Publication receipt disagrees with the observed block");
        }
        if (!receipt->succeeded) {
            co_await check_revert(block, *receipt, attempt);
            logger_.warn("Publication reverted after expiry: block={} nonce={} tx={} update={}",
                         receipt->block_number, pending.nonce, attempt.transaction_hash,
                         attempt.update_id);
        } else {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - attempt.submission_started_at);
            logger_.info("Publication included: block={} nonce={} tx={} update={} elapsed_ms={}",
                         receipt->block_number, pending.nonce, attempt.transaction_hash,
                         attempt.update_id, elapsed.count());
        }
        last_processed_update_ = attempt.update_id;
        co_return true;
    }
    logger_.warn("Publication awaiting receipt: block={} nonce={}", block.number, pending.nonce);
    co_return false;
}

asio::awaitable<bool> Publisher::prepare(const evm::BlockHeader& block, evm::Nonce nonce)
{
    if (!verified_) {
        co_await verify_contract();
        if (stopped_) {
            co_return false;
        }
    }

    if (pending_) {
        if (nonce <= pending_->nonce) {
            const auto& last = pending_->attempts.back();
            logger_.debug("Publication pending: block={} nonce={} tx={}", block.number,
                          pending_->nonce, last.transaction_hash);
            co_return (nonce == pending_->nonce && block.number > last.submitted_at_block);
        }
        const bool mined = co_await reconcile(block, *pending_);
        if (!mined || stopped_) {
            co_return false;
        }
        pending_.reset();
    }
    // A prior process may still own the next nonce, or the RPC node may
    // already be ahead of the observed head. Do not queue a second update.
    const auto next = co_await gateway_.get_transaction_count(address());
    if (next != nonce) {
        logger_.warn("Publication deferred: block={} nonce={} pending_nonce={}", block.number,
                     nonce, next);
        verified_ = false;
        co_return false;
    }
    co_return !stopped_;
}

std::optional<Fees> Publisher::fees_for(std::uint64_t update_id) const
{
    if (!pending_) {
        return Fees{options_.max_fee_per_gas, options_.max_priority_fee_per_gas};
    }
    const auto& last = pending_->attempts.back();
    if (update_id <= last.update_id) {
        return std::nullopt;
    }
    if (pending_->attempts.size() - 1 >= options_.max_replacements) {
        logger_.debug("Replacement skipped: nonce={} reason=replacement limit", pending_->nonce);
        return std::nullopt;
    }
    const auto next = replacement_fees(last.fees, options_.replacement_fee_cap_per_gas);
    if (!next) {
        logger_.debug("Replacement skipped: nonce={} reason=fee cap", pending_->nonce);
    }
    return next;
}

asio::awaitable<void> Publisher::submit(const evm::BlockHeader& block, evm::Nonce nonce,
                                        market_data::QuoteUpdate quote)
{
    if (quote.symbol != options_.symbol) {
        throw std::runtime_error("Quote symbol does not match publication.symbol");
    }
    if (last_processed_update_ && quote.update_id <= *last_processed_update_) {
        logger_.debug("Publication skipped: block={} reason=quote already {}", block.number,
                      options_.pool ? "processed" : "published");
        co_return;
    }
    const auto quote_age = std::chrono::steady_clock::now() - quote.received_at;
    if (quote_age > options_.max_quote_age) {
        logger_.debug("Publication skipped: block={} reason=stale quote", block.number);
        co_return;
    }
    const auto fees = fees_for(quote.update_id);
    if (!fees) {
        co_return;
    }
    evm::HexData calldata;
    std::string price_fields;
    std::optional<std::uint64_t> valid_until;
    if (options_.pool) {
        valid_until = pool_deadline(block.timestamp, options_.pool->ttl, quote_age);
        if (!valid_until) {
            logger_.debug("Publication skipped: block={} reason=quote expired", block.number);
            co_return;
        }
        auto update = prepare_pool_update(quote, *options_.pool, *valid_until);
        price_fields = "bid=" + update.scaled_bid + " ask=" + update.scaled_ask +
                       " valid_until=" + std::to_string(*valid_until);
        calldata = std::move(update.calldata);
    } else {
        auto update = prepare_price_update(quote);
        price_fields = "price=" + update.scaled_price;
        calldata = std::move(update.calldata);
    }
    auto signed_transaction = signer_.sign({
        .chain_id = options_.chain_id,
        .nonce = nonce,
        .max_priority_fee_per_gas = fees->max_priority_fee_per_gas,
        .max_fee_per_gas = fees->max_fee_per_gas,
        .gas_limit = options_.gas_limit,
        .call = {options_.contract_address, std::move(calldata)},
    });
    auto& pending = pending_ ? *pending_ : pending_.emplace(PendingPublication{nonce, {}});
    auto& attempts = pending.attempts;
    attempts.push_back({.transaction_hash = std::move(signed_transaction.hash),
                        .update_id = quote.update_id,
                        .fees = *fees,
                        .submitted_at_block = block.number,
                        .valid_until = valid_until,
                        .submission_started_at = std::chrono::steady_clock::now()});
    const auto& attempt = attempts.back();
    const auto age = std::chrono::duration_cast<std::chrono::microseconds>(
        attempt.submission_started_at - quote.received_at);
    logger_.info("Publication submitting: block={} nonce={} tx={} update={} {} quote_age_us={} "
                 "attempt={} max_fee_per_gas={} max_priority_fee_per_gas={}",
                 block.number, nonce, attempt.transaction_hash, attempt.update_id, price_fields,
                 age.count(), attempts.size(), fees->max_fee_per_gas,
                 fees->max_priority_fee_per_gas);
    co_await broadcast(pending, std::move(signed_transaction.raw));
}

asio::awaitable<void> Publisher::broadcast(const PendingPublication& pending, evm::HexData raw)
{
    const auto& attempt = pending.attempts.back();
    const auto nonce = pending.nonce;
    const bool replacing = pending.attempts.size() > 1;
    try {
        const auto hash = co_await gateway_.send_raw_transaction(std::move(raw));
        if (hash != attempt.transaction_hash) {
            throw std::runtime_error("Submission returned an unexpected transaction hash");
        }
        logger_.info("Publication accepted: nonce={} tx={}", nonce, hash);
    } catch (const chains::base::RpcError& error) {
        if (!replacing || (!error.message().starts_with("nonce too low") &&
                           !error.message().starts_with("replacement transaction underpriced"))) {
            throw;
        }
        // A previous attempt can still be in the pool or already included.
        logger_.warn("Replacement rejected: nonce={} tx={} error={}", nonce,
                     attempt.transaction_hash, error.what());
    } catch (const boost::system::system_error& error) {
        if (!stopped_) {
            // Acceptance is unknown. Keep every hash and reconcile on the next head.
            logger_.warn("Publication submission uncertain: nonce={} tx={} error={}", nonce,
                         attempt.transaction_hash, error.what());
        }
    }
}

} // namespace market_maker::publication
