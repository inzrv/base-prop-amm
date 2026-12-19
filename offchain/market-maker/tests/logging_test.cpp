#include "logging/logging.hpp"
#include "support/temp_directory.hpp"

#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace logging = market_maker::logging;
namespace fs = std::filesystem;

namespace {

std::string read_file(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Cannot read log file: " + path.string());
    }
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

class Logging : public testing::Test {
protected:
    logging::Options options() const
    {
        logging::Options result;
        result.console = false;
        result.file = path_;
        return result;
    }

    market_maker::test_support::TempDirectory directory_;
    const fs::path path_ = directory_.path() / "market-maker.log";
};

TEST_F(Logging, FiltersLevelsAndAddsUtcTimestampAndComponent)
{
    const auto logger = logging::create(options());
    logger->debug("Hidden quote");
    const auto instant = spdlog::log_clock::time_point(std::chrono::milliseconds(1417));
    logger->log(instant, spdlog::source_loc{}, spdlog::level::info, "Application started");

    // Informational records are flushed without waiting for shutdown.
    const auto contents = read_file(path_);
    EXPECT_EQ(contents, "1970-01-01T00:00:01.417Z [info] [application] Application started\n");
}

TEST_F(Logging, ComponentClonesShareOutputAndKeepTheConfiguredLevel)
{
    const auto registered_application = spdlog::get("application");
    const auto registered_binance = spdlog::get("binance");
    auto application = logging::create(options());
    const auto binance = application->clone("binance");
    application->info("Application started");
    application.reset();
    binance->debug("Hidden quote");
    binance->warn("Connection lost");
    binance->flush();

    const auto contents = read_file(path_);
    EXPECT_NE(contents.find("[application] Application started"), std::string::npos);
    EXPECT_NE(contents.find("[binance] Connection lost"), std::string::npos);
    EXPECT_EQ(contents.find("Hidden quote"), std::string::npos);
    EXPECT_EQ(spdlog::get("application"), registered_application);
    EXPECT_EQ(spdlog::get("binance"), registered_binance);
}

TEST_F(Logging, RotatesFilesAndBoundsRetainedArchives)
{
    auto settings = options();
    settings.max_file_size_bytes = 160;
    settings.max_files = 2;
    const auto logger = logging::create(settings, "rotation");
    const std::string padding(40, 'x');
    for (unsigned index = 0; index < 20; ++index) {
        logger->info("sequence={} {}", index, padding);
    }
    logger->flush();

    EXPECT_NE(read_file(path_).find("sequence=19 "), std::string::npos);
    EXPECT_TRUE(fs::exists(directory_.path() / "market-maker.1.log"));
    EXPECT_TRUE(fs::exists(directory_.path() / "market-maker.2.log"));
    EXPECT_FALSE(fs::exists(directory_.path() / "market-maker.3.log"));
    EXPECT_LE(fs::file_size(path_), settings.max_file_size_bytes);
}

TEST_F(Logging, WritesToConsoleAndCreatesNestedLogDestination)
{
    auto settings = options();
    settings.console = true;
    const auto nested = directory_.path() / "nested" / "logs" / "service.log";
    settings.file = nested;
    const auto logger = logging::create(settings);
    testing::internal::CaptureStderr();
    logger->info("Both destinations");
    logger->flush();
    const auto console = testing::internal::GetCapturedStderr();

    EXPECT_NE(console.find("[info] [application] Both destinations"), std::string::npos);
    EXPECT_EQ(read_file(nested), console);
}

TEST_F(Logging, SupportsConsoleWithoutCreatingALogFile)
{
    auto settings = options();
    settings.console = true;
    settings.file.reset();
    const auto logger = logging::create(settings, "console");
    testing::internal::CaptureStderr();
    logger->info("Console destination");
    logger->flush();
    const auto console = testing::internal::GetCapturedStderr();

    EXPECT_NE(console.find("[info] [console] Console destination"), std::string::npos);
    EXPECT_TRUE(fs::is_empty(directory_.path()));
}

TEST_F(Logging, ReportsFileOpenFailuresDuringCreation)
{
    auto settings = options();
    settings.file = directory_.path();
    EXPECT_THROW(logging::create(settings), std::exception);
}

} // namespace
