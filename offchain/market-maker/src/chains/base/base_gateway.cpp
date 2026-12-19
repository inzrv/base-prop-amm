#include "base_gateway.hpp"
#include "detail/messages.hpp"
#include "evm/encoding.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>
#include <boost/json.hpp>

#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

namespace market_maker::chains::base {
namespace {

namespace asio = boost::asio;
namespace json = boost::json;

std::string text(const json::value& value)
{
    if (!value.is_string()) {
        throw std::runtime_error("Base RPC result must be a string");
    }
    return std::string(value.as_string());
}

} // namespace

BaseGateway::BaseGateway(network::Endpoint http_endpoint, network::Endpoint ws_endpoint,
                         EventHandler on_event, BaseGatewayOptions options)
    : on_event_(std::move(on_event)), http_(std::move(http_endpoint), options.http_options),
      feed_(std::move(ws_endpoint), options.ws_options, options.reconnect),
      subscribe_timeout_(options.subscribe_timeout)
{
    if (!on_event_) {
        throw std::invalid_argument("Base gateway event handler must be set");
    }
    if (subscribe_timeout_.count() <= 0) {
        throw std::invalid_argument("Base subscription timeout must be positive");
    }
}

asio::awaitable<void> BaseGateway::connect() &
{
    reopen_http_ = false;
    co_await http_.connect();
}

asio::awaitable<bool> BaseGateway::subscribe(network::WsClient& ws)
{
    const auto executor = co_await asio::this_coro::executor;
    asio::steady_timer deadline(executor, subscribe_timeout_);
    asio::steady_timer completion(executor, asio::steady_timer::time_point::max());
    bool active = true;
    bool finished = false;
    bool timed_out = false;
    boost::system::error_code deadline_error;
    deadline.async_wait([&](boost::system::error_code error) {
        deadline_error = error;
        finished = true;
        if (!error && active) {
            timed_out = true;
            ws.close();
        }
        completion.cancel();
    });

    std::optional<std::string> subscription;
    std::exception_ptr failure;
    try {
        co_await ws.send(detail::subscription_request());
        auto message = co_await ws.receive();
        if (message) {
            if (message->binary) {
                throw std::runtime_error("Base subscription response must be text");
            }
            subscription = detail::parse_subscription_response(message->payload);
        }
    } catch (...) {
        failure = std::current_exception();
    }

    active = false;
    deadline.cancel();
    // Drain the deadline callback before its captured coroutine locals or the
    // gateway can be destroyed. Cancellation must not interrupt this cleanup.
    if (!finished) {
        const auto throw_if_cancelled = co_await asio::this_coro::throw_if_cancelled();
        co_await asio::this_coro::throw_if_cancelled(false);
        boost::system::error_code ignored;
        co_await completion.async_wait(asio::bind_cancellation_slot(
            asio::cancellation_slot{}, asio::redirect_error(asio::use_awaitable, ignored)));
        co_await asio::this_coro::throw_if_cancelled(throw_if_cancelled);
    }
    if (timed_out) {
        throw boost::system::system_error(asio::error::timed_out);
    }
    if (deadline_error && deadline_error != asio::error::operation_aborted) {
        throw boost::system::system_error(deadline_error);
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!subscription) {
        co_return false;
    }
    subscription_id_ = std::move(*subscription);
    co_return true;
}

asio::awaitable<void> BaseGateway::run() &
{
    return feed_.run(
        std::ref(on_event_),
        [this](std::string_view payload) -> std::optional<gateways::detail::Disconnection> {
            evm::BlockHeader header;
            try {
                header = detail::parse_block_notification(payload, subscription_id_);
            } catch (const std::runtime_error& error) {
                return gateways::detail::protocol_failure(error, std::current_exception());
            }
            on_event_(std::move(header));
            return std::nullopt;
        },
        [this](network::WsClient& ws) { return subscribe(ws); });
}

asio::awaitable<boost::json::value> BaseGateway::rpc(std::string method, boost::json::array params)
{
    if (next_request_id_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Base RPC request IDs exhausted");
    }
    const auto id = next_request_id_++;
    network::HttpRequest request;
    request.headers.set(boost::beast::http::field::content_type, "application/json");
    request.body = json::serialize(json::object{
        {"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}});
    // Only reconnect between complete calls. Replaying a failed submission
    // could duplicate an operation already accepted by the node.
    if (reopen_http_) {
        co_await connect();
    }
    const auto response = co_await http_.request(std::move(request));
    if (response.status < 200 || response.status >= 300) {
        throw std::runtime_error("Base RPC HTTP status " + std::to_string(response.status));
    }
    auto result = detail::parse_rpc_response(response.body, id);
    reopen_http_ = !http_.is_connected();
    co_return result;
}

asio::awaitable<evm::ChainId> BaseGateway::chain_id() &
{
    const auto result = co_await rpc("eth_chainId", {});
    co_return evm::parse_quantity_u64(text(result));
}

asio::awaitable<std::uint64_t> BaseGateway::block_timestamp(evm::Hash hash) &
{
    hash = evm::normalize_hash(std::move(hash));
    json::array params{hash, false};
    const auto result = co_await rpc("eth_getBlockByHash", std::move(params));
    if (!result.is_object()) {
        throw std::runtime_error("Expected a Base block object for " + hash);
    }
    const auto& block = result.as_object();
    if (detail::hash_field(block, "hash") != hash) {
        throw std::runtime_error("Base block hash does not match the requested hash");
    }
    co_return detail::quantity_field(block, "timestamp");
}

asio::awaitable<evm::Nonce> BaseGateway::get_transaction_count(evm::Address address,
                                                               evm::BlockParameter block) &
{
    address = evm::normalize_address(std::move(address));
    evm::validate_block_parameter(block);
    json::array params{address, block};
    const auto result = co_await rpc("eth_getTransactionCount", std::move(params));
    co_return evm::parse_quantity_u64(text(result));
}

asio::awaitable<evm::HexData> BaseGateway::call(evm::ContractCall request,
                                                evm::BlockParameter block) &
{
    request.to = evm::normalize_address(std::move(request.to));
    request.data = evm::normalize_hex_data(std::move(request.data));
    evm::validate_block_parameter(block);
    json::array params{json::object{{"to", request.to}, {"data", request.data}}, block};
    const auto result = co_await rpc("eth_call", std::move(params));
    co_return evm::normalize_hex_data(text(result));
}

asio::awaitable<evm::Hash> BaseGateway::send_raw_transaction(evm::HexData signed_transaction) &
{
    signed_transaction = evm::normalize_hex_data(std::move(signed_transaction));
    if (signed_transaction.size() == 2) {
        throw std::invalid_argument("Signed transaction must not be empty");
    }
    json::array params{signed_transaction};
    const auto result = co_await rpc("eth_sendRawTransaction", std::move(params));
    co_return evm::normalize_hash(text(result));
}

asio::awaitable<std::optional<evm::TransactionReceipt>>
BaseGateway::get_transaction_receipt(evm::Hash transaction_hash) &
{
    transaction_hash = evm::normalize_hash(std::move(transaction_hash));
    json::array params{transaction_hash};
    const auto result = co_await rpc("eth_getTransactionReceipt", std::move(params));
    if (result.is_null()) {
        co_return std::nullopt;
    }
    if (!result.is_object()) {
        throw std::runtime_error("Base receipt must be an object or null");
    }
    const auto& receipt = result.as_object();
    const auto hash = detail::hash_field(receipt, "transactionHash");
    const auto status = detail::quantity_field(receipt, "status");
    if (hash != transaction_hash || status > 1) {
        throw std::runtime_error("Base receipt has unexpected transaction hash or status");
    }
    co_return evm::TransactionReceipt{hash, detail::hash_field(receipt, "blockHash"),
                                      detail::quantity_field(receipt, "blockNumber"), status == 1};
}

void BaseGateway::stop()
{
    reopen_http_ = false;
    http_.close();
    feed_.stop();
}

bool BaseGateway::is_running() const noexcept
{
    return feed_.is_running();
}

bool BaseGateway::is_connected() const noexcept
{
    return http_.is_connected();
}

} // namespace market_maker::chains::base
