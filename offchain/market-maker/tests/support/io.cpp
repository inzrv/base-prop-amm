#include "io.hpp"

namespace market_maker::test_support {

void run_operation(boost::asio::io_context& context, boost::asio::awaitable<void> operation)
{
    std::exception_ptr failure;
    bool completed = false;
    context.restart();
    boost::asio::co_spawn(context, std::move(operation), [&](std::exception_ptr error) {
        completed = true;
        failure = error;
        context.stop();
    });
    context.run();
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!completed) {
        throw std::logic_error("Client completion handler was not called");
    }
}

} // namespace market_maker::test_support
