#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <chrono>
#include <exception>
#include <future>
#include <optional>
#include <stdexcept>

namespace market_maker::test_support {

// Stop after completion: an open WebSocket may retain an idle timer.
void run_operation(boost::asio::io_context& context, boost::asio::awaitable<void> operation);

template <typename Result>
Result run_operation(boost::asio::io_context& context, boost::asio::awaitable<Result> operation)
{
    std::exception_ptr failure;
    std::optional<Result> result;
    context.restart();
    boost::asio::co_spawn(context, std::move(operation),
                          [&](std::exception_ptr error, Result value) {
                              failure = error;
                              result = std::move(value);
                              context.stop();
                          });
    context.run();
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!result) {
        throw std::logic_error("Client completion handler was not called");
    }
    return std::move(result.value());
}

// Drain queued handlers as well as the operation, including cancelled timers.
// The operation must leave no persistent work in the context.
template <typename Result>
Result run_until_idle(boost::asio::io_context& context, boost::asio::awaitable<Result> operation)
{
    context.restart();
    auto completion = boost::asio::co_spawn(context, std::move(operation), boost::asio::use_future);
    context.run();
    if (completion.wait_for(std::chrono::seconds::zero()) != std::future_status::ready) {
        throw std::logic_error("Operation completion handler was not called");
    }
    return completion.get();
}

} // namespace market_maker::test_support
