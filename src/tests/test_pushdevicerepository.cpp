// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

// Runs against a real Postgres when QUIKPUSH_TEST_PG_HOST is set, and is skipped otherwise. Every test uses fresh
// user ids, so tests do not see each other's rows.

#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/data/pushdevicerepository.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>
#include <tests/support/testdatabase.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

// Postgres keeps microseconds, so expected times are cut to that precision before comparing
std::chrono::system_clock::time_point MicrosecondsAgo(std::chrono::microseconds age)
{
    return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now()) - age;
}

PushDevice CreateDevice(const std::string& deviceToken, const std::string& platform = "android")
{
    return PushDevice{ .DeviceName = "unknown", .DeviceToken = deviceToken, .Platform = platform, .LastSeen = MicrosecondsAgo(std::chrono::microseconds(0)) };
}

class RepositoryFixture
{
protected:
    RepositoryFixture()
        : m_Options(RequireTestDatabase())
        , m_Logger(LogLevel::Fatal)
        , m_Repository(std::make_unique<PushDeviceRepository>(m_Options, m_Logger))
    {
        const std::expected<void, Error> created = m_Repository->CreateTable();
        INFO((created.has_value() ? std::string() : created.error().Message));
        REQUIRE(created.has_value());
    }

    [[nodiscard]] PushDeviceUpsertResult Upsert(std::string_view deviceName, const uuids::uuid& userId, const PushDevice& device)
    {
        return drogon::sync_wait(m_Repository->UpsertDevice(deviceName, userId, device));
    }

    [[nodiscard]] PushDeviceRemoveResult Remove(const uuids::uuid& userId, const std::string& deviceToken)
    {
        return drogon::sync_wait(m_Repository->RemoveDevice(userId, deviceToken));
    }

    [[nodiscard]] std::vector<PushDevice> Find(const uuids::uuid& userId)
    {
        const std::optional<std::vector<PushDevice>> devices = drogon::sync_wait(m_Repository->FindDevices(userId));
        REQUIRE(devices.has_value());
        return *devices;
    }

    [[nodiscard]] std::vector<std::string> FindTokens(const uuids::uuid& userId)
    {
        std::vector<std::string> tokens;
        for (const PushDevice& device : Find(userId))
        {
            tokens.push_back(device.DeviceToken);
        }
        return tokens;
    }

    Options::DatabaseConfig m_Options;
    Logger m_Logger;
    std::unique_ptr<PushDeviceRepository> m_Repository;
};

// The repository stores what it is given, so these need not be real keys
WebPushSubscription CreateSubscription(const std::string& name)
{
    return WebPushSubscription{ .Endpoint = "https://fcm.googleapis.com/fcm/send/" + name, .P256dh = name + "-p256dh", .Auth = name + "-auth" };
}

} // namespace

TEST_CASE("BuildConnectionString quotes values so they cannot add settings", "[database]")
{
    Options::DatabaseConfig options;
    options.Host = "db";
    options.Port = 5433;
    options.Username = "user";
    options.Password = R"(a'b\c host=evil)";
    options.Name = "quikpush";

    CHECK(BuildConnectionString(options).starts_with(R"(host='db' port=5433 user='user' password='a\'b\\c host=evil' dbname='quikpush' )"));
}

TEST_CASE("CreateTable fails when nothing listens at the configured address", "[database]")
{
    Options::DatabaseConfig options;
    options.Host = "127.0.0.1";
    options.Port = 1;
    options.Username = "nobody";
    options.Name = "nothing";
    options.Connections = 1;
    Logger logger(LogLevel::Fatal);
    PushDeviceRepository repository(options, logger);

    CHECK_FALSE(repository.CreateTable().has_value());
}

TEST_CASE_METHOD(RepositoryFixture, "The repository keeps devices for a fresh instance", "[database]")
{
    const uuids::uuid userId = NewUserId();
    const std::chrono::system_clock::time_point lastSeen = MicrosecondsAgo(std::chrono::hours(2));
    REQUIRE(Upsert("unknown", userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = "phone", .Platform = "android", .LastSeen = lastSeen }) == PushDeviceUpsertResult::Inserted);
    REQUIRE(Upsert("unknown", userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = "iphone", .Platform = "ios", .LastSeen = lastSeen }) == PushDeviceUpsertResult::Inserted);

    m_Repository = std::make_unique<PushDeviceRepository>(m_Options, m_Logger);
    REQUIRE(m_Repository->CreateTable().has_value());

    const std::vector<PushDevice> devices = Find(userId);
    REQUIRE(devices.size() == 2);
    CHECK(devices[0].DeviceToken == "iphone");
    CHECK(devices[0].Platform == "ios");
    CHECK(devices[1].DeviceToken == "phone");
    CHECK(devices[1].Platform == "android");
    CHECK(devices[1].LastSeen == lastSeen);
}

TEST_CASE_METHOD(RepositoryFixture, "Upserting a known device updates its platform and last-seen time", "[database]")
{
    const uuids::uuid userId = NewUserId();
    const std::chrono::system_clock::time_point seenAgain = MicrosecondsAgo(std::chrono::microseconds(0));
    REQUIRE(Upsert("unknown", userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = "phone", .Platform = "ios", .LastSeen = seenAgain - std::chrono::hours(72) }) == PushDeviceUpsertResult::Inserted);
    REQUIRE(Upsert("unknown", userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = "phone", .Platform = "android", .LastSeen = seenAgain }) == PushDeviceUpsertResult::Updated);

    const std::vector<PushDevice> devices = Find(userId);
    REQUIRE(devices.size() == 1);
    CHECK(devices.front().Platform == "android");
    CHECK(devices.front().LastSeen == seenAgain);
}

TEST_CASE_METHOD(RepositoryFixture, "The repository stores, replaces and clears a browser's subscription", "[database]")
{
    const uuids::uuid userId = NewUserId();
    PushDevice browser = CreateDevice("browser", "firefox");
    browser.Subscription = CreateSubscription("first");
    REQUIRE(Upsert("unknown", userId, browser) == PushDeviceUpsertResult::Inserted);
    REQUIRE(Upsert("unknown", userId, CreateDevice("phone")) == PushDeviceUpsertResult::Inserted);

    std::vector<PushDevice> devices = Find(userId);
    REQUIRE(devices.size() == 2);
    CHECK(devices[0].Subscription == CreateSubscription("first"));
    CHECK_FALSE(devices[1].Subscription.has_value());

    browser.Subscription = CreateSubscription("second");
    REQUIRE(Upsert("unknown", userId, browser) == PushDeviceUpsertResult::Updated);
    CHECK(Find(userId).front().Subscription == CreateSubscription("second"));

    browser.Subscription.reset();
    REQUIRE(Upsert("unknown", userId, browser) == PushDeviceUpsertResult::Updated);
    CHECK_FALSE(Find(userId).front().Subscription.has_value());
}

TEST_CASE_METHOD(RepositoryFixture, "The repository reads an incomplete subscription as none", "[database]")
{
    const uuids::uuid userId = NewUserId();
    const drogon::orm::DbClientPtr client = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    static_cast<void>(client->execSqlSync(
        "INSERT INTO push_devices (identity_id, device_token, platform, last_seen, web_push_endpoint, web_push_p256dh, web_push_auth) VALUES "
        "($1::uuid, 'a', 'chrome', now(), NULL, 'p256dh', 'auth'), ($1::uuid, 'b', 'chrome', now(), 'endpoint', NULL, 'auth'), ($1::uuid, 'c', 'chrome', now(), 'endpoint', 'p256dh', NULL)",
        uuids::to_string(userId)));

    const std::vector<PushDevice> devices = Find(userId);
    REQUIRE(devices.size() == 3);
    CHECK(std::ranges::none_of(devices, [](const PushDevice& device) { return device.Subscription.has_value(); }));
}

TEST_CASE_METHOD(RepositoryFixture, "CreateTable adds the subscription columns to an older table and keeps its rows", "[database]")
{
    // A database of its own, because the other tests need the table of the shared one
    const drogon::orm::DbClientPtr admin = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    const TemporaryDatabase database(admin, "UTC");
    m_Options.Name = database.Name();
    const uuids::uuid userId = NewUserId();
    {
        const drogon::orm::DbClientPtr client = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
        static_cast<void>(client->execSqlSync(
            "CREATE TABLE push_devices (identity_id UUID NOT NULL, device_token TEXT NOT NULL, platform TEXT NOT NULL, "
            "last_seen TIMESTAMPTZ NOT NULL, device_name TEXT NOT NULL DEFAULT 'Unknown', PRIMARY KEY (identity_id, device_token))"));
        static_cast<void>(client->execSqlSync("INSERT INTO push_devices (identity_id, device_token, platform, last_seen) VALUES ($1::uuid, 'browser', 'chrome', now())", uuids::to_string(userId)));
        client->closeAll();
    }

    m_Repository = std::make_unique<PushDeviceRepository>(m_Options, m_Logger);
    REQUIRE(m_Repository->CreateTable().has_value());
    REQUIRE(m_Repository->CreateTable().has_value());

    const std::vector<PushDevice> devices = Find(userId);
    REQUIRE(devices.size() == 1);
    CHECK(devices.front().DeviceToken == "browser");
    CHECK(devices.front().Platform == "chrome");
    CHECK_FALSE(devices.front().Subscription.has_value());

    PushDevice renewed = CreateDevice("browser", "chrome");
    renewed.Subscription = CreateSubscription("renewed");
    REQUIRE(Upsert("unknown", userId, renewed) == PushDeviceUpsertResult::Updated);
    CHECK(Find(userId).front().Subscription == CreateSubscription("renewed"));

    // Before the database is dropped
    m_Repository.reset();
}

TEST_CASE_METHOD(RepositoryFixture, "The repository keeps each user's devices apart", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const uuids::uuid bob = NewUserId();
    REQUIRE(Upsert("unknown", alice, CreateDevice("phone")) == PushDeviceUpsertResult::Inserted);
    REQUIRE(Upsert("unknown", alice, CreateDevice("tablet")) == PushDeviceUpsertResult::Inserted);
    REQUIRE(Upsert("unknown", bob, CreateDevice("phone", "ios")) == PushDeviceUpsertResult::Inserted);

    CHECK(Remove(alice, "phone") == PushDeviceRemoveResult::Removed);
    CHECK(Remove(alice, "phone") == PushDeviceRemoveResult::NotFound);

    CHECK(FindTokens(alice) == std::vector<std::string>{ "tablet" });
    CHECK(FindTokens(bob) == std::vector<std::string>{ "phone" });
    CHECK(Find(NewUserId()).empty());
}

TEST_CASE_METHOD(RepositoryFixture, "The repository stores the longest token the API accepts", "[database]")
{
    // Random text, because Postgres compresses a repeated character down to almost nothing
    std::mt19937 generator(std::random_device{}());
    std::uniform_int_distribution<int> characters('!', '~');
    std::string token(2048, ' ');
    std::ranges::generate(token, [&]() { return static_cast<char>(characters(generator)); });

    const uuids::uuid userId = NewUserId();
    REQUIRE(Upsert("unknwon", userId, CreateDevice(token)) == PushDeviceUpsertResult::Inserted);
    CHECK(FindTokens(userId) == std::vector<std::string>{ token });
}

TEST_CASE_METHOD(RepositoryFixture, "The repository serves more calls than it has connections", "[database]")
{
    const uuids::uuid userId = NewUserId();
    {
        std::vector<std::jthread> threads;
        threads.reserve(8);
        for (int thread = 0; thread < 8; ++thread)
        {
            threads.emplace_back([this, userId, thread]() {
                for (int i = 0; i < 10; ++i)
                {
                    static_cast<void>(Upsert("unknown", userId, CreateDevice("device-" + std::to_string(thread) + "-" + std::to_string(i))));
                }
            });
        }
    }

    CHECK(Find(userId).size() == 80);
}

TEST_CASE_METHOD(RepositoryFixture, "The repository reports a blocked table as a failure and recovers", "[database]")
{
    const uuids::uuid userId = NewUserId();
    REQUIRE(Upsert("unknown", userId, CreateDevice("phone")) == PushDeviceUpsertResult::Inserted);

    const drogon::orm::DbClientPtr blocker = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = blocker->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE push_devices IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(drogon::sync_wait(m_Repository->FindDevices(userId)).has_value());
        CHECK(Remove(userId, "phone") == PushDeviceRemoveResult::Failed);
    }

    CHECK(Remove(userId, "phone") == PushDeviceRemoveResult::Removed);
}

} // namespace QuikPush::Tests
