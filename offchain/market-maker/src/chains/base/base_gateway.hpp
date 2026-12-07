#pragma once

#include "events.hpp"
#include "rpc_error.hpp"
#include "network/http_client.hpp"
#include "network/ws_client.hpp"

#include <boost/asio/steady_timer.hpp>
#include <boost/json/value.hpp>
#include <boost/json/array.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace market_maker::chains::base {

struct BaseGatewayOptions {
    network::HttpClientOptions http_options;
    network::WsClientOptions ws_options;
    std::chrono::milliseconds reconnect_delay{1000};
    std::chrono::milliseconds max_reconnect_delay{30000};
    std::chrono::milliseconds subscribe_timeout{30000};
};

class BaseGateway {
public:
    using EventHandler = std::function<void(BaseEvent)>;

    BaseGateway(network::HttpEndpoint http_endpoint, network::WsEndpoint ws_endpoint,
                EventHandler on_event, BaseGatewayOptions options = {});

    BaseGateway(const BaseGateway&) = delete;
    BaseGateway& operator=(const BaseGateway&) = delete;
    BaseGateway(BaseGateway&&) = delete;
    BaseGateway& operator=(BaseGateway&&) = delete;

    // Use one I/O context/thread. Keep the gateway alive until all operations
    // finish, and keep its I/O context alive longer than the gateway.
    // Connects only the HTTP transport; chain ID verification is not implemented.
    boost::asio::awaitable<void> connect() &;

    // Subscribe to newHeads over WebSocket, reconnecting after transport loss.
    // Callbacks run synchronously on the run() executor and may call stop().
    // Invalid messages, rejected subscriptions/handshakes, TLS handshake SSL
    // errors, and callback exceptions terminate run(). Subscription setup times
    // out independently of WebSocket idle detection.
    // JSON-RPC subscription rejections preserve code/message/data in RpcError.
    // This is a live feed: missed heads are not replayed. Consumers must reconcile
    // history after reconnects or discontinuities, including reorganizations.
    // Duplicate heights and replacement headers are delivered without filtering.
    boost::asio::awaitable<void> run() &;

    // RPC calls require connect(). Only one HTTP operation may be active.
    // No automatic reconnect or retry, including after an ambiguous submission failure.
    // JSON-RPC node errors throw RpcError; malformed responses throw std::runtime_error.
    boost::asio::awaitable<evm::ChainId> chain_id() &;
    boost::asio::awaitable<evm::Nonce>
    get_transaction_count(evm::Address address, evm::BlockParameter block = "pending") &;
    boost::asio::awaitable<evm::HexData> call(evm::ContractCall request,
                                              evm::BlockParameter block = "latest") &;

    // The signed transaction and returned transaction hash use 0x-prefixed hex.
    boost::asio::awaitable<evm::Hash> send_raw_transaction(evm::HexData signed_transaction) &;

    // Returns nullopt when no receipt is found. Hashes use 0x-prefixed hex.
    boost::asio::awaitable<std::optional<evm::TransactionReceipt>>
    get_transaction_receipt(evm::Hash transaction_hash) &;

    // Cancel both transports and subscription/reconnect waits. run() then completes
    // normally. Keep this object alive until all operations have completed.
    // Restart run() only after its previous invocation completes.
    void stop();
    bool is_running() const noexcept;

    // Last known HTTP transport state, not RPC availability or chain verification.
    bool is_connected() const noexcept;

private:
    boost::asio::awaitable<boost::json::value> rpc(std::string method, boost::json::array params);
    std::uint64_t next_request_id_ = 1;
    enum class State { idle, running, stopping };

    boost::asio::awaitable<std::optional<std::string>> subscribe();
    void emit_state(GatewayState state);
    void reset();

    BaseGatewayOptions options_;
    EventHandler on_event_;
    network::HttpClient http_;
    network::WsClient ws_;
    std::optional<boost::asio::steady_timer> retry_timer_;
    std::optional<boost::asio::steady_timer> subscription_timer_;
    State state_ = State::idle;
};

} // namespace market_maker::chains::base
