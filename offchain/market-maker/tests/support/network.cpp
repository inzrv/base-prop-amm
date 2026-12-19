#include "network.hpp"

#include <gtest/gtest.h>

#include <boost/asio/error.hpp>
#include <boost/asio/read.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <string>

namespace market_maker::test_support {
namespace asio = boost::asio;
namespace beast = boost::beast;
using asio::ip::tcp;

beast::error_code operation_error(const std::function<void()>& operation)
{
    try {
        operation();
        ADD_FAILURE() << "Operation unexpectedly succeeded";
    } catch (const boost::system::system_error& error) {
        return error.code();
    }
    return {};
}

void expect_error(const std::function<void()>& operation, beast::error_code expected)
{
    EXPECT_EQ(operation_error(operation), expected);
}

void expect_peer_closed(tcp::socket& socket)
{
    char byte = 0;
    beast::error_code error;
    socket.read_some(asio::buffer(&byte, 1), error);
    EXPECT_TRUE(error == asio::error::eof || error == asio::error::connection_reset)
        << "Client did not close TCP: " << error.message();
}

void drain_until_peer_closed(tcp::socket& socket)
{
    std::array<char, 1024> bytes{};
    beast::error_code error;
    while (!error) {
        socket.read_some(asio::buffer(bytes), error);
    }
    EXPECT_TRUE(error == asio::error::eof || error == asio::error::connection_reset)
        << error.message();
}

void ping_and_expect_pong(beast::websocket::stream<tcp::socket>& stream)
{
    stream.ping(beast::websocket::ping_data("probe"));
    std::array<unsigned char, 2> header{};
    asio::read(stream.next_layer(), asio::buffer(header));
    ASSERT_EQ(header[0], 0x8a);
    ASSERT_EQ(header[1], 0x85);
    std::array<unsigned char, 9> payload{};
    asio::read(stream.next_layer(), asio::buffer(payload));
    std::string pong;
    for (std::size_t i = 0; i < 5; ++i) {
        pong.push_back(static_cast<char>(payload[4 + i] ^ payload[i % 4]));
    }
    EXPECT_EQ(pong, "probe");
}

} // namespace market_maker::test_support
