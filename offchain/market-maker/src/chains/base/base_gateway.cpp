#include "base_gateway.hpp"
#include "detail/messages.hpp"
#include "rpc_error.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/websocket/error.hpp>
#include <boost/system/system_error.hpp>
#include <boost/json.hpp>

#include <charconv>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace market_maker::chains::base {
namespace {

namespace asio = boost::asio;

struct Disconnection {
    ConnectionEvent event{GatewayState::disconnected, {}, {}};
    std::exception_ptr fatal_error;
};

Disconnection transport_failure(const boost::system::system_error& error)
{
    Disconnection result;
    result.event.error = error.code();
    result.event.message = error.what();
    if (error.code() == asio::error::operation_aborted ||
        error.code() == boost::beast::websocket::error::upgrade_declined ||
        error.code() == boost::beast::websocket::error::message_too_big ||
        error.code().category() == asio::error::get_ssl_category()) {
        result.fatal_error = std::current_exception();
    }
    return result;
}

Disconnection protocol_failure(const std::runtime_error& error)
{
    Disconnection result;
    result.event.error = boost::system::errc::make_error_code(boost::system::errc::protocol_error);
    result.event.message = error.what();
    result.fatal_error = std::current_exception();
    return result;
}

Disconnection peer_closed(const network::WsClient& client)
{
    const auto reason = client.close_reason();
    Disconnection result;
    result.event.message = "WebSocket peer closed: " + std::to_string(reason.code) + ' ' +
                           std::string(reason.reason.data(), reason.reason.size());
    return result;
}

std::chrono::milliseconds next_delay(std::chrono::milliseconds current,
                                     std::chrono::milliseconds maximum)
{
    return current >= maximum - current ? maximum : current * 2;
}

namespace json = boost::json;

std::string text(const json::value& value)
{
    if (!value.is_string()) {
        throw std::runtime_error("Base RPC result must be a string");
    }
    return std::string(value.as_string());
}

std::uint64_t quantity(std::string_view value)
{
    if (!value.starts_with("0x") || value.size() < 3 || (value.size() > 3 && value[2] == '0')) {
        throw std::runtime_error("Invalid Base RPC hexadecimal quantity");
    }
    std::uint64_t result = 0;
    const auto end = value.data() + value.size();
    const auto [position, error] = std::from_chars(value.data() + 2, end, result, 16);
    if (error != std::errc{} || position != end) {
        throw std::runtime_error("Base RPC quantity must fit uint64");
    }
    return result;
}

std::string hex(std::string value, std::optional<std::size_t> bytes = std::nullopt)
{
    if (!value.starts_with("0x") || value.size() % 2 != 0 ||
        (bytes && value.size() != 2 + 2 * *bytes)) {
        throw std::runtime_error("Invalid Base RPC hexadecimal data length");
    }
    for (std::size_t i = 2; i < value.size(); ++i) {
        auto& ch = value[i];
        if (ch >= 'A' && ch <= 'F') {
            ch = static_cast<char>(ch - 'A' + 'a');
        } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
            throw std::runtime_error("Invalid Base RPC hexadecimal data digit");
        }
    }
    return value;
}

void block_tag(const std::string& block)
{
    if (block != "latest" && block != "pending" && block != "earliest" && block != "safe" &&
        block != "finalized") {
        (void)quantity(block);
    }
}

const json::value& field(const json::object& object, const char* name)
{
    const auto* value = object.if_contains(name);
    if (!value) {
        throw std::runtime_error("Missing Base RPC field: " + std::string(name));
    }
    return *value;
}

} // namespace

BaseGateway::BaseGateway(network::HttpEndpoint http_endpoint, network::WsEndpoint ws_endpoint,
                         EventHandler on_event, BaseGatewayOptions options)
    : options_(options), on_event_(std::move(on_event)),
      http_(std::move(http_endpoint), options_.http_options),
      ws_(std::move(ws_endpoint), options_.ws_options)
{
    if (!on_event_) {
        throw std::invalid_argument("Base gateway event handler must be set");
    }
    if (options_.reconnect_delay.count() <= 0 ||
        options_.max_reconnect_delay < options_.reconnect_delay ||
        options_.subscribe_timeout.count() <= 0) {
        throw std::invalid_argument("Base reconnect delays must be positive and ordered, and "
                                    "subscription timeout positive");
    }
}

asio::awaitable<void> BaseGateway::connect() &
{
    return http_.connect();
}

void BaseGateway::emit_state(GatewayState state)
{
    on_event_(ConnectionEvent{state, {}, {}});
}

asio::awaitable<std::optional<std::string>> BaseGateway::subscribe()
{
    const auto executor = co_await asio::this_coro::executor;
    auto& deadline = subscription_timer_.emplace(executor);
    asio::steady_timer completion(executor, asio::steady_timer::time_point::max());
    bool active = true;
    bool finished = false;
    bool timed_out = false;
    boost::system::error_code deadline_error;
    deadline.expires_after(options_.subscribe_timeout);
    deadline.async_wait([&](boost::system::error_code error) {
        deadline_error = error;
        finished = true;
        if (!error && active) {
            timed_out = true;
            ws_.close();
        }
        completion.cancel();
    });

    std::optional<std::string> subscription;
    std::exception_ptr failure;
    try {
        co_await ws_.send(detail::subscription_request());
        auto message = co_await ws_.receive();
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
    subscription_timer_.reset();
    if (timed_out) {
        throw boost::system::system_error(asio::error::timed_out);
    }
    if (deadline_error && deadline_error != asio::error::operation_aborted) {
        throw boost::system::system_error(deadline_error);
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
    co_return subscription;
}

asio::awaitable<void> BaseGateway::run() &
{
    if (state_ != State::idle) {
        throw std::logic_error("Base gateway already has an active run");
    }
    state_ = State::running;
    try {
        auto& retry_timer = retry_timer_.emplace(co_await asio::this_coro::executor);
        auto delay = options_.reconnect_delay;
        while (state_ == State::running) {
            emit_state(GatewayState::connecting);
            if (state_ == State::stopping) {
                break;
            }

            std::optional<Disconnection> disconnected;
            std::optional<std::string> subscription;
            try {
                co_await ws_.connect();
                if (state_ == State::running) {
                    subscription = co_await subscribe();
                    if (!subscription) {
                        disconnected = peer_closed(ws_);
                    }
                }
            } catch (const boost::system::system_error& error) {
                disconnected = transport_failure(error);
            } catch (const std::runtime_error& error) {
                disconnected = protocol_failure(error);
            }
            if (state_ == State::stopping) {
                break;
            }

            if (!disconnected) {
                if (!subscription) {
                    throw std::logic_error("Base subscription ended without a result");
                }
                emit_state(GatewayState::connected);
                while (state_ == State::running) {
                    std::optional<network::WsMessage> message;
                    try {
                        message = co_await ws_.receive();
                    } catch (const boost::system::system_error& error) {
                        disconnected = transport_failure(error);
                        break;
                    }
                    if (state_ == State::stopping) {
                        break;
                    }
                    if (!message) {
                        disconnected = peer_closed(ws_);
                        break;
                    }
                    evm::BlockHeader header;
                    try {
                        if (message->binary) {
                            throw std::runtime_error("Base block notification must be text");
                        }
                        header = detail::parse_block_notification(message->payload, *subscription);
                    } catch (const std::runtime_error& error) {
                        disconnected = protocol_failure(error);
                        break;
                    }
                    // Callback exceptions must not be retried as transport failures.
                    on_event_(std::move(header));
                    delay = options_.reconnect_delay;
                }
            }

            if (state_ == State::stopping) {
                break;
            }
            ws_.close();
            if (!disconnected) {
                throw std::logic_error("Base connection ended without a reason");
            }
            on_event_(std::move(disconnected->event));
            if (state_ == State::stopping) {
                break;
            }
            if (disconnected->fatal_error) {
                std::rethrow_exception(disconnected->fatal_error);
            }

            retry_timer.expires_after(delay);
            boost::system::error_code error;
            co_await retry_timer.async_wait(asio::redirect_error(asio::use_awaitable, error));
            if (state_ == State::stopping) {
                break;
            }
            if (error) {
                throw boost::system::system_error(error);
            }
            delay = next_delay(delay, options_.max_reconnect_delay);
        }
        emit_state(GatewayState::stopped);
    } catch (...) {
        reset();
        throw;
    }
    reset();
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
    const auto response = co_await http_.request(std::move(request));
    if (response.status < 200 || response.status >= 300) {
        throw std::runtime_error("Base RPC HTTP status " + std::to_string(response.status));
    }
    boost::system::error_code error;
    auto message = json::parse(response.body, error);
    if (error || !message.is_object()) {
        throw std::runtime_error("Invalid Base RPC JSON response");
    }
    auto& object = message.as_object();
    const auto& response_id = field(object, "id");
    const bool matching_id = (response_id.is_uint64() && response_id.as_uint64() == id) ||
                             (response_id.is_int64() && response_id.as_int64() >= 0 &&
                              static_cast<std::uint64_t>(response_id.as_int64()) == id);
    if (text(field(object, "jsonrpc")) != "2.0" || !matching_id || object.contains("method") ||
        object.contains("params") || object.contains("result") == object.contains("error")) {
        throw std::runtime_error("Invalid Base JSON-RPC response envelope");
    }
    if (const auto* failure = object.if_contains("error")) {
        if (!failure->is_object()) {
            throw std::runtime_error("Base RPC error must be an object");
        }
        const auto& details = failure->as_object();
        const auto& code = field(details, "code");
        if (!code.is_int64()) {
            throw std::runtime_error("Base RPC error code must fit int64");
        }
        const auto* data = details.if_contains("data");
        throw RpcError(code.as_int64(), text(field(details, "message")),
                       data ? json::serialize(*data) : std::string{});
    }
    co_return std::move(object.at("result"));
}

asio::awaitable<std::uint64_t> BaseGateway::chain_id() &
{
    const auto result = co_await rpc("eth_chainId", {});
    co_return quantity(text(result));
}

asio::awaitable<std::uint64_t> BaseGateway::get_transaction_count(std::string address,
                                                                  std::string block) &
{
    address = hex(std::move(address), 20);
    block_tag(block);
    json::array params{address, block};
    const auto result = co_await rpc("eth_getTransactionCount", std::move(params));
    co_return quantity(text(result));
}

asio::awaitable<std::string> BaseGateway::call(evm::ContractCall request, std::string block) &
{
    request.to = hex(std::move(request.to), 20);
    request.data = hex(std::move(request.data));
    block_tag(block);
    json::array params{json::object{{"to", request.to}, {"data", request.data}}, block};
    const auto result = co_await rpc("eth_call", std::move(params));
    co_return hex(text(result));
}

asio::awaitable<std::string> BaseGateway::send_raw_transaction(std::string signed_transaction) &
{
    signed_transaction = hex(std::move(signed_transaction));
    if (signed_transaction.size() == 2) {
        throw std::invalid_argument("Signed transaction must not be empty");
    }
    json::array params{signed_transaction};
    const auto result = co_await rpc("eth_sendRawTransaction", std::move(params));
    co_return hex(text(result), 32);
}

asio::awaitable<std::optional<evm::TransactionReceipt>>
BaseGateway::get_transaction_receipt(std::string transaction_hash) &
{
    transaction_hash = hex(std::move(transaction_hash), 32);
    json::array params{transaction_hash};
    const auto result = co_await rpc("eth_getTransactionReceipt", std::move(params));
    if (result.is_null()) {
        co_return std::nullopt;
    }
    if (!result.is_object()) {
        throw std::runtime_error("Base receipt must be an object or null");
    }
    const auto& receipt = result.as_object();
    const auto hash = hex(text(field(receipt, "transactionHash")), 32);
    const auto status = quantity(text(field(receipt, "status")));
    if (hash != transaction_hash || status > 1) {
        throw std::runtime_error("Base receipt has unexpected transaction hash or status");
    }
    co_return evm::TransactionReceipt{hash, hex(text(field(receipt, "blockHash")), 32),
                                      quantity(text(field(receipt, "blockNumber"))), status == 1};
}

void BaseGateway::stop()
{
    http_.close();
    if (state_ == State::idle) {
        return;
    }
    state_ = State::stopping;
    ws_.close();
    if (retry_timer_) {
        retry_timer_->cancel();
    }
    if (subscription_timer_) {
        subscription_timer_->cancel();
    }
}

bool BaseGateway::is_running() const noexcept
{
    return state_ != State::idle;
}

void BaseGateway::reset()
{
    ws_.close();
    retry_timer_.reset();
    subscription_timer_.reset();
    state_ = State::idle;
}

bool BaseGateway::is_connected() const noexcept
{
    return http_.is_connected();
}

} // namespace market_maker::chains::base
