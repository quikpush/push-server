// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/gate.hpp>

#include <coroutine>
#include <cstddef>
#include <mutex>
#include <utility>
#include <vector>

namespace QuikPush::Tests
{

Gate::Awaiter::Awaiter(Gate& gate)
    : m_Gate(gate)
{
}

bool Gate::Awaiter::await_suspend(std::coroutine_handle<> waiter)
{
    const std::scoped_lock lock(m_Gate.m_Lock);
    if (!m_Gate.m_IsClosed)
    {
        return false;
    }

    m_Gate.m_Waiters.push_back(waiter);
    return true;
}

void Gate::Close()
{
    const std::scoped_lock lock(m_Lock);
    m_IsClosed = true;
}

void Gate::Open()
{
    std::vector<std::coroutine_handle<>> waiters;
    {
        const std::scoped_lock lock(m_Lock);
        m_IsClosed = false;
        waiters = std::exchange(m_Waiters, {});
    }

    for (const std::coroutine_handle<> waiter : waiters)
    {
        waiter.resume();
    }
}

size_t Gate::WaitingCount() const
{
    const std::scoped_lock lock(m_Lock);
    return m_Waiters.size();
}

Gate::Awaiter Gate::Pass()
{
    return Awaiter(*this);
}

} // namespace QuikPush::Tests
