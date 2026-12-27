// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/storagecleanup.hpp>
#include <pushserver/limits/planlimits.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>
#include <tests/support/faketokenstore.hpp>
#include <tests/support/fakeusagestore.hpp>
#include <tests/support/testdatabase.hpp>

#include <chrono>
#include <cstddef>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

constexpr std::chrono::minutes OLD(61);
constexpr std::chrono::minutes RECENT(59);

/**
 * @brief Collects what is written to a stream while it lives.
 */
class StreamCapture
{
public:
    explicit StreamCapture(std::ostream& stream)
        : m_Stream(stream)
        , m_Previous(stream.rdbuf(m_Output.rdbuf()))
    {
    }

    ~StreamCapture()
    {
        m_Stream.rdbuf(m_Previous);
    }

    StreamCapture(const StreamCapture&) = delete;
    StreamCapture& operator=(const StreamCapture&) = delete;
    StreamCapture(StreamCapture&&) = delete;
    StreamCapture& operator=(StreamCapture&&) = delete;

    [[nodiscard]] std::string Text() const
    {
        return m_Output.str();
    }

private:
    std::ostringstream m_Output;
    std::ostream& m_Stream;
    std::streambuf* m_Previous;
};

class StorageCleanupFixture
{
protected:
    /**
     * @brief A new user with a paid plan and a mark of that age.
     */
    [[nodiscard]] uuids::uuid Mark(bool isCompleted, std::chrono::minutes age)
    {
        const uuids::uuid owner = NewUserId();
        m_UsageStore->SetPlan(owner, Plan::Pro);
        REQUIRE(drogon::sync_wait(m_TokenStore->RemoveTokens(owner)));
        if (isCompleted)
        {
            REQUIRE(drogon::sync_wait(m_TokenStore->CompleteOwnerDeletion(owner)));
        }
        m_TokenStore->AgeDeletion(owner, age);
        return owner;
    }

    /**
     * @brief Enough completed deletions for several pages of the fake.
     */
    [[nodiscard]] std::vector<uuids::uuid> MarkSeveralCompleted()
    {
        std::vector<uuids::uuid> owners;
        owners.reserve(2 * FAKE_DELETION_PAGE_SIZE + 1);
        for (size_t i = 0; i < 2 * FAKE_DELETION_PAGE_SIZE + 1; ++i)
        {
            owners.push_back(Mark(true, OLD));
        }
        return owners;
    }

    [[nodiscard]] bool HasPlan(const uuids::uuid& owner)
    {
        return drogon::sync_wait(m_UsageStore->FindPlan(owner)) == Plan::Pro;
    }

    [[nodiscard]] size_t CountMarked(const std::vector<uuids::uuid>& owners) const
    {
        size_t marked = 0;
        for (const uuids::uuid& owner : owners)
        {
            marked += m_TokenStore->IsOwnerDeleted(owner) ? 1 : 0;
        }
        return marked;
    }

    void CleanUp()
    {
        drogon::sync_wait(m_Cleanup.Run());
    }

    std::shared_ptr<FakeTokenStore> m_TokenStore = std::make_shared<FakeTokenStore>();
    std::shared_ptr<FakeUsageStore> m_UsageStore = std::make_shared<FakeUsageStore>();
    Logger m_Logger{ LogLevel::Info };
    StorageCleanup m_Cleanup{ m_TokenStore, m_UsageStore, m_Logger };
};

} // namespace

TEST_CASE_METHOD(StorageCleanupFixture, "Cleanup deletes the usage of every old completed deletion before its mark", "[cleanup]")
{
    const std::vector<uuids::uuid> owners = MarkSeveralCompleted();
    const uuids::uuid recent = Mark(true, RECENT);
    size_t deletedWhileMarked = 0;
    m_UsageStore->SetOnDeleteUsage([&](uuids::uuid owner) { deletedWhileMarked += m_TokenStore->IsOwnerDeleted(owner) ? 1 : 0; });

    CleanUp();

    CHECK(deletedWhileMarked == owners.size());
    CHECK(CountMarked(owners) == 0);
    for (const uuids::uuid& owner : owners)
    {
        CHECK_FALSE(HasPlan(owner));
    }
    CHECK(m_TokenStore->IsOwnerDeleted(recent));
    CHECK(HasPlan(recent));
}

TEST_CASE_METHOD(StorageCleanupFixture, "Cleanup removes only the mark of an old unfinished deletion", "[cleanup]")
{
    const uuids::uuid old = Mark(false, OLD);
    const uuids::uuid recent = Mark(false, RECENT);

    CleanUp();

    CHECK_FALSE(m_TokenStore->IsOwnerDeleted(old));
    CHECK(m_TokenStore->IsOwnerDeleted(recent));
    CHECK(HasPlan(old));
    CHECK_FALSE(m_UsageStore->WasDeleted(old));
}

TEST_CASE_METHOD(StorageCleanupFixture, "Cleanup keeps the mark of an owner whose usage cannot be deleted and goes on", "[cleanup]")
{
    const std::vector<uuids::uuid> owners = MarkSeveralCompleted();
    for (const uuids::uuid& failing : owners)
    {
        CAPTURE(uuids::to_string(failing));
        m_UsageStore = std::make_shared<FakeUsageStore>();
        StorageCleanup cleanup(m_TokenStore, m_UsageStore, m_Logger);
        size_t attempts = 0;
        m_UsageStore->SetDeleteUsageFailsFor(failing);
        m_UsageStore->SetOnDeleteUsage([&](uuids::uuid owner) { attempts += owner == failing ? 1 : 0; });
        for (const uuids::uuid& owner : owners)
        {
            REQUIRE(drogon::sync_wait(m_TokenStore->CompleteOwnerDeletion(owner)));
            m_TokenStore->AgeDeletion(owner, OLD);
        }

        const StreamCapture errors(std::cerr);
        drogon::sync_wait(cleanup.Run());

        CHECK(attempts == 1);
        CHECK(CountMarked(owners) == 1);
        CHECK(m_TokenStore->IsOwnerDeleted(failing));
        CHECK(errors.Text().find(uuids::to_string(failing)) != std::string::npos);
    }
}

TEST_CASE_METHOD(StorageCleanupFixture, "Cleanup logs a failing store, does the rest and works the next time", "[cleanup]")
{
    const uuids::uuid completed = Mark(true, OLD);
    const uuids::uuid unfinished = Mark(false, OLD);
    const StreamCapture errors(std::cerr);
    std::string expected;
    bool isCompletedKept = true;
    bool isUnfinishedKept = false;
    SECTION("the old records")
    {
        m_UsageStore->SetDeleteExpiredUsageFails(true);
        expected = "Old usage records";
        isCompletedKept = false;
    }
    SECTION("finding the completed deletions")
    {
        m_TokenStore->SetFindDeletionsFails(true);
        expected = "deleted accounts could not be read";
    }
    SECTION("removing marks")
    {
        m_TokenStore->SetRemoveDeletionFails(true);
        expected = "Failed to remove the deletion mark";
        isUnfinishedKept = true;
    }

    CleanUp();

    CHECK(errors.Text().find(expected) != std::string::npos);
    CHECK(m_TokenStore->IsOwnerDeleted(completed) == isCompletedKept);
    CHECK(m_TokenStore->IsOwnerDeleted(unfinished) == isUnfinishedKept);

    m_UsageStore->SetDeleteExpiredUsageFails(false);
    m_TokenStore->SetFindDeletionsFails(false);
    m_TokenStore->SetRemoveDeletionFails(false);
    CleanUp();

    CHECK_FALSE(m_TokenStore->IsOwnerDeleted(completed));
    CHECK_FALSE(m_TokenStore->IsOwnerDeleted(unfinished));
}

TEST_CASE_METHOD(StorageCleanupFixture, "Cleanup lets no exception escape and can run again", "[cleanup]")
{
    m_UsageStore->SetOnDeleteExpiredUsage([] { throw std::runtime_error("broken store"); });
    const StreamCapture errors(std::cerr);

    CHECK_NOTHROW(CleanUp());

    CHECK(errors.Text().find("broken store") != std::string::npos);
    CHECK(m_Cleanup.ActiveCount() == 0);
    m_UsageStore->SetOnDeleteExpiredUsage(nullptr);
    CleanUp();
    CHECK(m_UsageStore->DeleteExpiredCallCount() == 1);
}

TEST_CASE_METHOD(StorageCleanupFixture, "Cleanup logs one line when it removed something and none when not", "[cleanup]")
{
    const StreamCapture output(std::cout);

    CleanUp();
    CHECK(output.Text().empty());

    static_cast<void>(Mark(true, OLD));
    CleanUp();
    CHECK(output.Text().find("Removed 0 old usage records and 1 deletion marks") != std::string::npos);
}

TEST_CASE_METHOD(StorageCleanupFixture, "Cleanup deletes batches until none is left and runs only once at a time", "[cleanup]")
{
    std::vector<size_t> activeCounts;
    m_UsageStore->SetExpiredBatches(3);
    bool isNested = false;
    m_UsageStore->SetOnDeleteExpiredUsage([&] {
        activeCounts.push_back(m_Cleanup.ActiveCount());
        if (!isNested)
        {
            isNested = true;
            CleanUp(); // while this one runs
            CHECK(m_UsageStore->DeleteExpiredCallCount() == 0);
        }
    });

    CleanUp();

    CHECK(m_UsageStore->DeleteExpiredCallCount() == 4);
    CHECK(activeCounts == std::vector<size_t>(4, 1));
    CHECK(m_Cleanup.ActiveCount() == 0);
}

TEST_CASE_METHOD(StorageCleanupFixture, "A closing cleanup stops between batches and owners", "[cleanup]")
{
    const std::vector<uuids::uuid> owners = MarkSeveralCompleted();
    const uuids::uuid unfinished = Mark(false, OLD);
    size_t deletions = 0;
    size_t batchCalls = 0;
    SECTION("during a batch")
    {
        m_UsageStore->SetExpiredBatches(100);
        m_UsageStore->SetOnDeleteExpiredUsage([&] { m_Cleanup.Close(); });
        batchCalls = 1;
    }
    SECTION("during an owner")
    {
        m_UsageStore->SetOnDeleteUsage([&](uuids::uuid) { m_Cleanup.Close(); });
        deletions = 1;
        batchCalls = 1;
    }
    SECTION("before the run")
    {
        m_Cleanup.Close();
    }

    CleanUp();

    CHECK(m_UsageStore->DeleteExpiredCallCount() == batchCalls);
    CHECK(CountMarked(owners) == owners.size() - deletions);
    CHECK(m_TokenStore->IsOwnerDeleted(unfinished));
    CHECK(m_Cleanup.ActiveCount() == 0);
}

} // namespace QuikPush::Tests
