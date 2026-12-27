// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/storagecleanup.hpp>

#include <pushserver/data/itokenstore.hpp>
#include <pushserver/data/iusagestore.hpp>
#include <pushserver/utils/logger.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <cstddef>
#include <exception>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace QuikPush
{

StorageCleanup::StorageCleanup(std::shared_ptr<ITokenStore> tokenStore, std::shared_ptr<IUsageStore> usageStore, Logger& logger)
    : m_TokenStore(std::move(tokenStore))
    , m_UsageStore(std::move(usageStore))
    , m_Logger(logger)
    , m_Runs(1)
    , m_Closing(false)
{
}

drogon::Task<void> StorageCleanup::Run()
{
    const std::optional<OperationLimiter::Slot> slot = m_Runs.TryStart();
    if (!slot.has_value())
    {
        co_return;
    }

    // Nobody awaits this task, so an escaping exception would end the process
    try
    {
        Removed removed;
        co_await RemoveExpiredUsage(removed);
        co_await RemoveCompletedDeletions(removed);
        co_await RemoveUnfinishedDeletions(removed);
        if (removed.Records > 0 || removed.Marks > 0)
        {
            m_Logger.Info("[cleanup] Removed {} old usage records and {} deletion marks", removed.Records, removed.Marks);
        }
    }
    catch (const std::exception& e)
    {
        m_Logger.Error("[cleanup] Stopped: {}", e.what());
    }
    catch (...) // nothing at all may get out
    {
        m_Logger.Error("[cleanup] Stopped by an unknown exception");
    }
}

void StorageCleanup::Close()
{
    m_Closing = true;
    m_Runs.Close();
}

size_t StorageCleanup::ActiveCount() const
{
    return m_Runs.ActiveCount();
}

drogon::Task<void> StorageCleanup::RemoveExpiredUsage(Removed& removed)
{
    bool mayHaveMore = true;
    while (mayHaveMore && !m_Closing)
    {
        const std::optional<ExpiredUsageBatch> batch = co_await m_UsageStore->DeleteExpiredUsage();
        if (!batch.has_value())
        {
            m_Logger.Error("[cleanup] Old usage records were not all removed");
            co_return;
        }
        removed.Records += batch->Deleted;
        mayHaveMore = batch->MayHaveMore;
    }
}

drogon::Task<void> StorageCleanup::RemoveCompletedDeletions(Removed& removed)
{
    // Goes through the owners once, in order, so that one that fails is not tried again before the next run
    std::optional<uuids::uuid> last;
    while (!m_Closing)
    {
        const std::optional<std::vector<uuids::uuid>> owners = co_await m_TokenStore->FindCompletedDeletions(last);
        if (!owners.has_value())
        {
            m_Logger.Error("[cleanup] The deleted accounts could not be read");
            co_return;
        }
        if (owners->empty())
        {
            co_return;
        }

        for (const uuids::uuid& owner : *owners)
        {
            if (m_Closing)
            {
                co_return;
            }

            // Requests that were in progress during the deletion may have counted after it. The mark goes last, because
            // without it nothing would lead to the rows again.
            if (!co_await m_UsageStore->DeleteUsage(owner))
            {
                m_Logger.Error("[cleanup] Failed to delete the usage and plan of the deleted account {}", uuids::to_string(owner));
                continue;
            }

            const std::optional<size_t> marks = co_await m_TokenStore->RemoveCompletedDeletion(owner);
            if (!marks.has_value())
            {
                m_Logger.Error("[cleanup] Failed to remove the deletion mark of {}", uuids::to_string(owner));
                continue;
            }
            removed.Marks += *marks;
        }
        last = owners->back();
    }
}

drogon::Task<void> StorageCleanup::RemoveUnfinishedDeletions(Removed& removed)
{
    if (m_Closing)
    {
        co_return;
    }

    // Only the marks: nothing says that these accounts are gone, so their usage and plans stay
    const std::optional<size_t> marks = co_await m_TokenStore->RemoveUnfinishedDeletions();
    if (!marks.has_value())
    {
        m_Logger.Error("[cleanup] Unfinished deletion marks were not removed");
        co_return;
    }
    removed.Marks += *marks;
}

} // namespace QuikPush
