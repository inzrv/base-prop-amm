#include "logging/logging.hpp"

#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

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
    void SetUp() override
    {
        const auto pattern = (fs::temp_directory_path() / "market-maker-logging-XXXXXX").string();
        std::vector<char> name(pattern.begin(), pattern.end());
        name.push_back('\0');
        const char* created = ::mkdtemp(name.data());
        ASSERT_NE(created, nullptr) << "Cannot create temporary directory: " << errno;
        directory_ = created;
        path_ = directory_ / "market-maker.log";
    }

    void TearDown() override
    {
        if (!directory_.empty()) {
            std::error_code ignored;
            fs::remove_all(directory_, ignored);
        }
    }

    logging::Options options() const
    {
        logging::Options result;
        result.console = false;
        result.file = path_;
        return result;
    }

    fs::path directory_;
    fs::path path_;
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

    EXPECT_TRUE(fs::exists(path_));
    EXPECT_TRUE(fs::exists(directory_ / "market-maker.1.log"));
    EXPECT_TRUE(fs::exists(directory_ / "market-maker.2.log"));
    EXPECT_FALSE(fs::exists(directory_ / "market-maker.3.log"));
    EXPECT_NE(read_file(path_).find("sequence=19 "), std::string::npos);
    unsigned file_count = 0;
    for (const auto& entry : fs::directory_iterator(directory_)) {
        SCOPED_TRACE(entry.path().string());
        EXPECT_TRUE(entry.is_regular_file());
        EXPECT_LE(entry.file_size(), settings.max_file_size_bytes);
        EXPECT_EQ(read_file(entry.path()).find("sequence=0 "), std::string::npos);
        ++file_count;
    }
    EXPECT_EQ(file_count, 3u);
}

TEST_F(Logging, CreatesParentDirectoriesForConfiguredFile)
{
    auto settings = options();
    const auto nested = directory_ / "nested" / "logs" / "service.log";
    settings.file = nested;
    const auto logger = logging::create(settings);
    logger->info("Nested log destination");
    logger->flush();
    EXPECT_NE(read_file(nested).find("Nested log destination"), std::string::npos);
}

TEST_F(Logging, WritesToConsoleAndFileTogether)
{
    auto settings = options();
    settings.console = true;
    const auto logger = logging::create(settings);
    testing::internal::CaptureStderr();
    logger->info("Both destinations");
    logger->flush();
    const auto console = testing::internal::GetCapturedStderr();

    EXPECT_NE(console.find("[info] [application] Both destinations"), std::string::npos);
    EXPECT_EQ(read_file(path_), console);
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
    EXPECT_TRUE(fs::is_empty(directory_));
}

TEST_F(Logging, ReportsFileOpenFailuresDuringCreation)
{
    auto settings = options();
    settings.file = directory_;
    EXPECT_THROW(logging::create(settings), std::exception);
}

} // namespace
