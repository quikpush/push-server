// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/httpsessionvalidator.hpp>
#include <pushserver/data/pushdevicerepository.hpp>
#include <pushserver/data/tokenrepository.hpp>
#include <pushserver/data/usagerepository.hpp>
#include <pushserver/http/httpapi.hpp>
#include <pushserver/kratos/kratosclient.hpp>
#include <pushserver/net/url.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/httpfcmtransport.hpp>
#include <pushserver/push/httpwebpushtransport.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/push/vapidsigner.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <CLI/CLI.hpp>
#include <drogon/HttpAppFramework.h>
#include <drogon/utils/coroutine.h>
#include <trantor/net/EventLoopThreadPool.h>
#include <trantor/utils/Logger.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <ostream>
#include <string>
#include <thread>
#include <utility>

namespace
{

#ifdef _WIN32
constexpr const char* DEFAULT_CONFIG_PATH = "C:\\.quikpush\\server.toml";
#else
constexpr const char* DEFAULT_CONFIG_PATH = "/etc/quikpush/server.toml";
#endif // _WIN32

constexpr size_t OUTBOUND_THREADS = 2;
constexpr std::chrono::seconds DRAIN_TIMEOUT(10);
constexpr double SHUTDOWN_POLL_SECONDS = 0.1;
constexpr double CLEANUP_INTERVAL_SECONDS = 3600.0;

// Set by a signal handler, which may only touch lock-free atomics
std::atomic<bool> g_StopRequested = false;
static_assert(std::atomic<bool>::is_always_lock_free);

/**
 * @brief Runs the HTTP server until SIGINT or SIGTERM, then lets the work in progress finish.
 * @return False when work was still in progress after DRAIN_TIMEOUT.
 */
bool RunUntilStopped(const QuikPush::Options::ServerConfig& options, QuikPush::HttpApi& api, QuikPush::Logger& logger)
{
    drogon::HttpAppFramework& app = drogon::app();
    api.Register(app);
    app.addListener(options.BindAddress, options.Port);
    app.setThreadNum(options.Threads);
    app.setUploadPath((std::filesystem::temp_directory_path() / "quikpush").string()); // Drogon creates it even though nothing is uploaded
    app.setTermSignalHandler([]() { g_StopRequested = true; });
    app.setIntSignalHandler([]() { g_StopRequested = true; });

    // A coroutine, so it does not block the main loop while it waits for the database
    const std::function<void()> cleanUp = [&api]() { drogon::async_run([&api]() { return api.CleanUp(); }); };
    app.registerBeginningAdvice(cleanUp); // once, as soon as the server runs
    app.getLoop()->runEvery(CLEANUP_INTERVAL_SECONDS, cleanUp);

    // Drogon's quit() stops the event loops at once, so it is called only when nothing needs them any more
    bool isClosed = false;
    bool isDrained = true;
    std::chrono::steady_clock::time_point deadline;
    app.getLoop()->runEvery(SHUTDOWN_POLL_SECONDS, [&]() {
        if (!g_StopRequested)
        {
            return;
        }

        if (!isClosed)
        {
            isClosed = true;
            deadline = std::chrono::steady_clock::now() + DRAIN_TIMEOUT;
            api.Close();
            logger.Info("Shutting down, {} operations in progress", api.ActiveCount());
            return;
        }

        isDrained = api.ActiveCount() == 0;
        if (isDrained || std::chrono::steady_clock::now() >= deadline)
        {
            app.quit();
        }
    });

    logger.Info("Listening on http://{}:{}", options.BindAddress, options.Port);
    app.run();
    return isDrained;
}

int RunServer(const std::filesystem::path& configPath, QuikPush::Logger& logger, bool verbose, bool checkHealth)
{
    if (!checkHealth || verbose)
    {
        logger.Info("quikpushd - Quik Push Server");
    }

    const std::expected<QuikPush::Options, QuikPush::Error> options = QuikPush::LoadOptions(configPath);
    if (!options.has_value())
    {
        logger.Fatal("Invalid configuration: {}", options.error().Message);
        return EXIT_FAILURE;
    }
    logger.SetLevel(verbose ? QuikPush::LogLevel::Trace : options->Log.Level);

    const std::expected<QuikPush::Url, QuikPush::Error> authUrl = QuikPush::ParseUrl(options->Kratos.PublicUrl);
    if (!authUrl.has_value())
    {
        logger.Fatal("Invalid configuration: kratos.public_url {}", authUrl.error().Message);
        return EXIT_FAILURE;
    }

    QuikPush::KratosClient kratos(options->Kratos.AdminUrl, options->Kratos.PublicUrl);

    if (checkHealth)
    {
        const bool healthy = kratos.IsHealthy();
        if (healthy)
        {
            std::cout << "OK - Kratos is healthy" << std::endl; // NOLINT(performance-avoid-endl)
            return EXIT_SUCCESS;
        }
        else
        {
            logger.Error("FAIL - Kratos health check failed");
            return EXIT_FAILURE;
        }
    }

    // Wait for Kratos to be available
    logger.Info("Waiting for Kratos");
    int attempts = 0;
    while (!kratos.IsHealthy() && attempts < 30)
    {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        ++attempts;
    }

    if (!kratos.IsHealthy())
    {
        logger.Error("Kratos not available after {} attempts", attempts);
        return EXIT_FAILURE;
    }

    std::expected<std::unique_ptr<QuikPush::VapidSigner>, QuikPush::Error> vapidSigner = QuikPush::VapidSigner::Create(options->Vapid);
    if (!vapidSigner.has_value())
    {
        logger.Fatal("Web Push cannot be used: {}", vapidSigner.error().Message);
        return EXIT_FAILURE;
    }

    // Declared before everything that sends requests on it, so it is destroyed last
    trantor::EventLoopThreadPool outboundLoops(OUTBOUND_THREADS, "Outbound");
    outboundLoops.start();

    const std::shared_ptr<QuikPush::PushDeviceRepository> deviceStore = std::make_shared<QuikPush::PushDeviceRepository>(options->Database, logger);
    {
        const std::expected<void, QuikPush::Error> tableCreated = deviceStore->CreateTable();
        if (!tableCreated.has_value())
        {
            logger.Fatal("[Push Device Repository] The database is not usable: {}", tableCreated.error().Message);
            return EXIT_FAILURE;
        }
    }

    const std::shared_ptr<QuikPush::TokenRepository> tokenRepository = std::make_shared<QuikPush::TokenRepository>(options->Database, logger);
    {
        const std::expected<void, QuikPush::Error> tableCreated = tokenRepository->CreateTable();
        if (!tableCreated.has_value())
        {
            logger.Fatal("[Token Repository] The database is not usable: {}", tableCreated.error().Message);
            return EXIT_FAILURE;
        }
    }

    const std::shared_ptr<QuikPush::UsageRepository> usageRepository = std::make_shared<QuikPush::UsageRepository>(options->Database, logger);
    {
        const std::expected<void, QuikPush::Error> tableCreated = usageRepository->CreateTable();
        if (!tableCreated.has_value())
        {
            logger.Fatal("[Usage Repository] The database is not usable: {}", tableCreated.error().Message);
            return EXIT_FAILURE;
        }
    }

    const std::shared_ptr<QuikPush::HttpFcmTransport> transport = std::make_shared<QuikPush::HttpFcmTransport>(QuikPush::HttpFcmTransport::GOOGLE_OAUTH_ORIGIN, QuikPush::HttpFcmTransport::GOOGLE_FCM_ORIGIN, outboundLoops);
    const std::shared_ptr<QuikPush::HttpWebPushTransport> webPushTransport = std::make_shared<QuikPush::HttpWebPushTransport>(outboundLoops);
    const std::shared_ptr<QuikPush::HttpSessionValidator> sessionValidator = std::make_shared<QuikPush::HttpSessionValidator>(*authUrl, outboundLoops, logger);
    const std::shared_ptr<QuikPush::PushServer> pushServer = std::make_shared<QuikPush::PushServer>(options->Push, transport, webPushTransport, std::move(*vapidSigner), sessionValidator, deviceStore, logger);

    // Devices can still register while Google is down, so a failed login does not stop the server; sends retry it
    const std::expected<void, QuikPush::Error> login = drogon::sync_wait(pushServer->Login());
    if (!login.has_value())
    {
        logger.Error("FCM login failed, pushes to Android devices fail until a send logs in: {}", login.error().Message);
    }

    QuikPush::HttpApi api(pushServer, options->Server.ApiKey, options->Server.MaxPendingSends, deviceStore, tokenRepository, usageRepository, logger, options.value());
    if (!RunUntilStopped(options->Server, api, logger))
    {
        // The unfinished work still uses the objects in this function, so they must not be destroyed
        logger.Error("{} operations did not finish in time and are lost", api.ActiveCount());
        std::_Exit(EXIT_FAILURE);
    }

    logger.Info("Stopped");
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char* argv[]) noexcept // NOLINT(bugprone-exception-escape)
{
    QuikPush::Logger logger(QuikPush::LogLevel::Info);

    try
    {
        CLI::App app{ "QuikPush push server" };

        bool checkHealth = false;
        bool verbose = false;
        std::string configPath = DEFAULT_CONFIG_PATH; // NOLINT(bugprone-unused-local-non-trivial-variable)

        app.add_option("-c,--config", configPath, "Path to the configuration file")->capture_default_str();
        app.add_flag("--check-health", checkHealth, "Check Kratos health and exit");
        app.add_flag("-v,--verbose", verbose, "Enable verbose logging");

        CLI11_PARSE(app, argc, argv);

        trantor::Logger::setLogLevel(trantor::Logger::kWarn); // at trace level Drogon logs whole requests, tokens included

        return RunServer(configPath, logger, verbose, checkHealth);
    }
    catch (const std::exception& e)
    {
        logger.Fatal("Fatal error: {}", e.what());
        return EXIT_FAILURE;
    }
}
