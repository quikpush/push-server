// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <coroutine>
#include <memory>
#include <utility>

namespace QuikPush
{

/**
 * @brief Commits a transaction and waits for the outcome: true when it was committed.
 *
 * Drogon commits when the last reference is dropped, so the caller must move its only one in here, and no statement of
 * the transaction may have failed.
 */
class CommitAwaiter final : public drogon::CallbackAwaiter<bool>
{
public:
    explicit CommitAwaiter(std::shared_ptr<drogon::orm::Transaction> transaction)
        : m_Transaction(std::move(transaction))
    {
    }

    // NOLINTNEXTLINE(readability-identifier-naming): the language prescribes this name
    void await_suspend(std::coroutine_handle<> handle)
    {
        // Local, because the callback may resume the coroutine and destroy this object before reset() returns
        std::shared_ptr<drogon::orm::Transaction> transaction = std::move(m_Transaction);
        transaction->setCommitCallback([this, handle](bool isCommitted) {
            setValue(isCommitted);
            handle.resume();
        });
        transaction.reset();
    }

private:
    std::shared_ptr<drogon::orm::Transaction> m_Transaction;
};

} // namespace QuikPush
