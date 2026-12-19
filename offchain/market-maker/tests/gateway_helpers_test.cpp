#include "gateways/detail/ws_failure.hpp"
#include "gateways/reconnect.hpp"

#include <gtest/gtest.h>

#include <boost/asio/error.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/websocket/error.hpp>

#include <array>
#include <chrono>
#include <exception>
#include <stdexcept>

namespace gateways = market_maker::gateways;
namespace detail = gateways::detail;
namespace asio = boost::asio;
namespace beast = boost::beast;
using namespace std::chrono_literals;

namespace {

TEST(GatewayReconnect, RequiresPositiveOrderedDelays)
{
    EXPECT_NO_THROW(gateways::validate_reconnect_options({}));
    EXPECT_NO_THROW(gateways::validate_reconnect_options({1ms, 1ms}));
    EXPECT_NO_THROW(gateways::validate_reconnect_options(
        {std::chrono::milliseconds::max(), std::chrono::milliseconds::max()}));
    for (const auto& options :
         std::array{gateways::ReconnectOptions{0ms, 1ms}, gateways::ReconnectOptions{-1ms, 1ms},
                    gateways::ReconnectOptions{1ms, 0ms}, gateways::ReconnectOptions{2ms, 1ms}}) {
        EXPECT_THROW(gateways::validate_reconnect_options(options), std::invalid_argument);
    }
}

TEST(GatewayReconnect, DoublesUntilTheConfiguredCap)
{
    auto delay = 1ms;
    for (const auto expected : {2ms, 4ms, 8ms, 9ms, 9ms}) {
        delay = gateways::next_delay(delay, 9ms);
        EXPECT_EQ(delay, expected);
    }
    EXPECT_EQ(gateways::next_delay(1ms, 1ms), 1ms);
}

TEST(GatewayReconnect, SaturatesWithoutOverflowAtTheDurationLimit)
{
    const auto maximum = std::chrono::milliseconds::max();
    const auto half = maximum / 2;
    EXPECT_EQ(gateways::next_delay(half, maximum), half * 2);
    EXPECT_EQ(gateways::next_delay(half + 1ms, maximum), maximum);
    EXPECT_EQ(gateways::next_delay(maximum - 1ms, maximum), maximum);
    EXPECT_EQ(gateways::next_delay(maximum, maximum), maximum);
}

TEST(GatewayWsFailure, ClassifiesFatalTransportFailures)
{
    const std::array<boost::system::error_code, 6> errors{
        asio::error::operation_aborted,
        beast::websocket::error::upgrade_declined,
        beast::websocket::error::bad_sec_accept,
        beast::websocket::error::bad_frame_payload,
        beast::websocket::error::message_too_big,
        boost::system::error_code{1, asio::error::get_ssl_category()},
    };
    for (const auto& error : errors) {
        SCOPED_TRACE(error.message());
        EXPECT_TRUE(detail::is_fatal_ws_error(error));
    }
}

TEST(GatewayWsFailure, RetriesTransportLossTimeoutsAndTlsTruncation)
{
    const std::array<boost::system::error_code, 6> errors{
        asio::error::eof,       asio::error::connection_reset, asio::error::connection_refused,
        asio::error::timed_out, beast::error::timeout,         asio::ssl::error::stream_truncated,
    };
    for (const auto& error : errors) {
        SCOPED_TRACE(error.message());
        EXPECT_FALSE(detail::is_fatal_ws_error(error));
    }
}

TEST(GatewayWsFailure, PreservesTransportDiagnosticsAndOnlyRetainsFatalExceptions)
{
    const boost::system::system_error retryable(asio::error::connection_reset, "remote peer");
    const auto reconnect = detail::transport_failure(retryable, std::make_exception_ptr(retryable));
    EXPECT_EQ(reconnect.event.state, gateways::GatewayState::disconnected);
    EXPECT_EQ(reconnect.event.error, retryable.code());
    EXPECT_EQ(reconnect.event.message, retryable.what());
    EXPECT_FALSE(reconnect.fatal_error);

    const boost::system::system_error fatal(beast::websocket::error::message_too_big, "feed");
    const auto cause = std::make_exception_ptr(fatal);
    const auto rejected = detail::transport_failure(fatal, cause);
    EXPECT_EQ(rejected.event.error, fatal.code());
    EXPECT_EQ(rejected.event.message, fatal.what());
    EXPECT_EQ(rejected.fatal_error, cause);
}

class ProtocolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

TEST(GatewayWsFailure, PreservesTheOriginalProtocolExceptionType)
{
    const ProtocolError error("invalid subscription");
    const auto cause = std::make_exception_ptr(error);
    const auto rejected = detail::protocol_failure(error, cause);
    EXPECT_EQ(rejected.event.state, gateways::GatewayState::disconnected);
    EXPECT_EQ(rejected.event.error,
              boost::system::errc::make_error_code(boost::system::errc::protocol_error));
    EXPECT_EQ(rejected.event.message, "invalid subscription");
    ASSERT_TRUE(rejected.fatal_error);
    EXPECT_EQ(rejected.fatal_error, cause);
    EXPECT_THROW(std::rethrow_exception(rejected.fatal_error), ProtocolError);
}

TEST(GatewayWsFailure, IncludesPeerCloseCodeAndReasonWithoutMakingItFatal)
{
    beast::websocket::close_reason reason{beast::websocket::close_code::going_away};
    reason.reason = "restart";
    const auto closed = detail::peer_closed(reason);
    EXPECT_EQ(closed.event.state, gateways::GatewayState::disconnected);
    EXPECT_EQ(closed.event.message, "WebSocket peer closed: 1001 restart");
    EXPECT_FALSE(closed.event.error);
    EXPECT_FALSE(closed.fatal_error);
}

} // namespace
