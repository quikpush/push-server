// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/utils/operationlimiter.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <utility>

namespace QuikPush
{

OperationLimiter::Slot::Slot(std::shared_ptr<std::atomic<size_t>> active)
    : m_Active(std::move(active))
{
}

OperationLimiter::Slot::~Slot()
{
    if (m_Active != nullptr)
    {
        --*m_Active;
    }
}

OperationLimiter::OperationLimiter(size_t limit)
    : m_Limit(limit)
    , m_Closed(false)
    , m_Active(std::make_shared<std::atomic<size_t>>(0))
{
}

std::optional<OperationLimiter::Slot> OperationLimiter::TryStart()
{
    // Counted before the checks, so Close() followed by ActiveCount() == 0 means nothing can still start
    const size_t active = ++*m_Active;
    Slot slot(m_Active);
    if (m_Closed || active > m_Limit)
    {
        return std::nullopt;
    }

    return slot;
}

void OperationLimiter::Close()
{
    m_Closed = true;
}

size_t OperationLimiter::ActiveCount() const
{
    return *m_Active;
}

} // namespace QuikPush
