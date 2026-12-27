// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/utils/operationlimiter.hpp>

#include <drogon/utils/coroutine.h>

#include <atomic>
#include <cstddef>
#include <memory>

namespace QuikPush
{

class Logger;
class ITokenStore;
class IUsageStore;

/**
 * @brief Removes what is stored longer than needed: usage history past its retention, and the marks of account
 *        deletions older than DELETION_MARK_LIFETIME, with the usage and plan left over for deleted accounts.
 *
 * Several server instances may run it at once. Thread-safe. It must stay alive until ActiveCount() is 0.
 */
class StorageCleanup final
{
public:
    /**
     * @param tokenStore Holds the deletion marks.
     * @param usageStore Holds the usage and plans.
     * @param logger Must outlive the cleanup.
     */
    StorageCleanup(std::shared_ptr<ITokenStore> tokenStore, std::shared_ptr<IUsageStore> usageStore, Logger& logger);

    /**
     * @brief Cleans up once. Does nothing while another run is in progress or after Close(). Failures are logged and
     *        left for the next run.
     */
    [[nodiscard]] drogon::Task<void> Run();

    /**
     * @brief Refuses new runs from now on; a running one stops after the step it is in.
     */
    void Close();

    /**
     * @brief 1 while a run is in progress, else 0.
     */
    [[nodiscard]] size_t ActiveCount() const;

private:
    /**
     * @brief What a run has deleted.
     */
    struct Removed
    {
        size_t Records = 0;
        size_t Marks = 0;
    };

    [[nodiscard]] drogon::Task<void> RemoveExpiredUsage(Removed& removed);
    [[nodiscard]] drogon::Task<void> RemoveCompletedDeletions(Removed& removed);
    [[nodiscard]] drogon::Task<void> RemoveUnfinishedDeletions(Removed& removed);

    std::shared_ptr<ITokenStore> m_TokenStore;
    std::shared_ptr<IUsageStore> m_UsageStore;
    Logger& m_Logger;
    OperationLimiter m_Runs; // of 1, so that runs do not overlap
    std::atomic<bool> m_Closing;
};

} // namespace QuikPush
