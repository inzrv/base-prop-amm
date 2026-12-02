#include "base_gateway.hpp"

#include <stdexcept>
#include <utility>

namespace market_maker::chains::base {
namespace {

namespace asio = boost::asio;

template <typename Result> [[noreturn]] Result rpc_not_implemented(const char* method)
{
    throw std::logic_error(std::string("BaseGateway::") + method + " is not implemented");
}

} // namespace

BaseGateway::BaseGateway(network::HttpEndpoint endpoint, network::HttpClientOptions options)
    : http_(std::move(endpoint), options)
{
}

asio::awaitable<void> BaseGateway::connect() &
{
    return http_.connect();
}

asio::awaitable<std::uint64_t> BaseGateway::chain_id() &
{
    co_return rpc_not_implemented<std::uint64_t>("chain_id");
}

asio::awaitable<std::string> BaseGateway::call(evm::ContractCall, std::string) &
{
    co_return rpc_not_implemented<std::string>("call");
}

asio::awaitable<std::string> BaseGateway::send_raw_transaction(std::string) &
{
    co_return rpc_not_implemented<std::string>("send_raw_transaction");
}

asio::awaitable<std::optional<evm::TransactionReceipt>>
BaseGateway::get_transaction_receipt(std::string) &
{
    co_return rpc_not_implemented<std::optional<evm::TransactionReceipt>>(
        "get_transaction_receipt");
}

void BaseGateway::stop()
{
    http_.close();
}

bool BaseGateway::is_connected() const noexcept
{
    return http_.is_connected();
}

} // namespace market_maker::chains::base
