#pragma once

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <functional>
#include <string>

namespace market_maker::test_support {

class LoopbackTest : public testing::Test {
protected:
    void SetUp() override;
    static void OpenListener(boost::asio::ip::tcp::acceptor& acceptor, std::string& port);
    static void WithServer(const std::function<void()>& server_action,
                           const std::function<void()>& client_action);
    void WithPeer(const std::function<void(boost::asio::ip::tcp::socket)>& server_action,
                  const std::function<void()>& client_action);

    boost::asio::io_context server_context_;
    boost::asio::ip::tcp::acceptor acceptor_{server_context_};
    std::string port_;
};

} // namespace market_maker::test_support
