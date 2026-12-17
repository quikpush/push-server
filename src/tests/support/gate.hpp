// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <coroutine>
#include <mutex>
#include <vector>

namespace QuikPush::Tests
{

/**
 * @brief Holds coroutines at a chosen point until a test lets them go on. Open at first. Thread-safe.
 */
class Gate final
{
public:
    // The language fixes the names of the await_ methods
    // NOLINTBEGIN(readability-identifier-naming)
    class Awaiter final
    {
    public:
        explicit Awaiter(Gate& gate);

        [[nodiscard]] bool await_ready() const noexcept { return false; }
        [[nodiscard]] bool await_suspend(std::coroutine_handle<> waiter);
        void await_resume() const noexcept {}

    private:
        Gate& m_Gate;
    };
    // NOLINTEND(readability-identifier-naming)

    /**
     * @brief Makes every later Pass() wait.
     */
    void Close();

    /**
     * @brief Lets everyone through, resuming the waiting coroutines on the calling thread.
     */
    void Open();

    [[nodiscard]] size_t WaitingCount() const;

    /**
     * @brief Await the result to wait for the gate.
     */
    [[nodiscard]] Awaiter Pass();

private:
    mutable std::mutex m_Lock; // guards everything below
    bool m_IsClosed = false;
    std::vector<std::coroutine_handle<>> m_Waiters;
};

} // namespace QuikPush::Tests
