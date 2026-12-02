#pragma once

#include "evm/types.hpp"
#include "network/http_client.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace market_maker::chains::base {

class BaseGateway {
public:
    explicit BaseGateway(network::HttpEndpoint endpoint, network::HttpClientOptions options = {});

    BaseGateway(const BaseGateway&) = delete;
    BaseGateway& operator=(const BaseGateway&) = delete;
    BaseGateway(BaseGateway&&) = delete;
    BaseGateway& operator=(BaseGateway&&) = delete;

    // Use one I/O context/thread. Keep the gateway alive until all operations
    // finish, and keep its I/O context alive longer than the gateway.
    // Connects only the HTTP transport; chain ID verification is not implemented.
    boost::asio::awaitable<void> connect() &;

    // RPC methods are stubs: awaiting them throws std::logic_error with the
    // method name, without sending a request or returning a fabricated result.
    boost::asio::awaitable<std::uint64_t> chain_id() &;
    boost::asio::awaitable<std::string> call(evm::ContractCall request,
                                             std::string block = "latest") &;

    // The signed transaction and returned transaction hash use 0x-prefixed hex.
    boost::asio::awaitable<std::string> send_raw_transaction(std::string signed_transaction) &;

    // The intended result is nullopt when no receipt is found; the current stub
    // always throws. The input transaction hash uses 0x-prefixed hex.
    boost::asio::awaitable<std::optional<evm::TransactionReceipt>>
    get_transaction_receipt(std::string transaction_hash) &;

    // Cancel/close the transport. Wait for pending operations before reconnecting.
    void stop();

    // Last known HTTP transport state, not RPC availability or chain verification.
    bool is_connected() const noexcept;

private:
    network::HttpClient http_;
};

} // namespace market_maker::chains::base
