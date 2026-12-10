#include "loopback.hpp"

#include <boost/system/system_error.hpp>

#include <cerrno>
#include <exception>
#include <thread>

namespace market_maker::test_support {
namespace asio = boost::asio;
using asio::ip::tcp;

void LoopbackTest::SetUp()
{
    OpenListener(acceptor_, port_);
}

void LoopbackTest::OpenListener(tcp::acceptor& acceptor, std::string& port)
{
    boost::system::error_code error;
    try {
        acceptor.open(tcp::v4());
        acceptor.bind({asio::ip::address_v4::loopback(), 0});
        acceptor.listen(asio::socket_base::max_listen_connections);
    } catch (const boost::system::system_error& failure) {
        error = failure.code();
    }
    if (error.value() == EPERM || error.value() == EACCES) {
        GTEST_SKIP() << "Loopback sockets unavailable: " << error.message();
    }
    ASSERT_FALSE(error) << error.message();
    port = std::to_string(acceptor.local_endpoint().port());
}

void LoopbackTest::WithServer(const std::function<void()>& server_action,
                              const std::function<void()>& client_action)
{
    std::exception_ptr server_failure;
    std::thread server([&] {
        try {
            server_action();
        } catch (...) {
            server_failure = std::current_exception();
        }
    });
    std::exception_ptr client_failure;
    try {
        client_action();
    } catch (...) {
        client_failure = std::current_exception();
    }
    // CTest's per-case timeout bounds blocked I/O on regressions.
    server.join();
    EXPECT_NO_THROW({
        if (server_failure) {
            std::rethrow_exception(server_failure);
        }
    });
    EXPECT_NO_THROW({
        if (client_failure) {
            std::rethrow_exception(client_failure);
        }
    });
}

void LoopbackTest::WithPeer(const std::function<void(tcp::socket)>& server_action,
                            const std::function<void()>& client_action)
{
    WithServer([&] { server_action(acceptor_.accept()); }, client_action);
}

} // namespace market_maker::test_support
