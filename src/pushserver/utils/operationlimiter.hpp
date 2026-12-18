// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>

namespace QuikPush
{

/**
 * @brief Caps how many operations run at once and tells when all of them have finished. Thread-safe.
 */
class OperationLimiter final
{
public:
    /**
     * @brief One running operation; it ends when the slot is destroyed.
     */
    class Slot final
    {
    public:
        explicit Slot(std::shared_ptr<std::atomic<size_t>> active);
        ~Slot();

        Slot(Slot&& other) noexcept = default;
        Slot& operator=(Slot&& other) = delete;
        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;

    private:
        std::shared_ptr<std::atomic<size_t>> m_Active; // null after a move
    };

    /**
     * @param limit The most operations that may run at once.
     */
    explicit OperationLimiter(size_t limit);

    /**
     * @brief Starts an operation.
     * @return Its slot, or std::nullopt when the limit is reached or Close() was called.
     */
    [[nodiscard]] std::optional<Slot> TryStart();

    /**
     * @brief Refuses new operations from now on; the running ones go on.
     */
    void Close();

    [[nodiscard]] size_t ActiveCount() const;

private:
    size_t m_Limit;
    std::atomic<bool> m_Closed;
    std::shared_ptr<std::atomic<size_t>> m_Active; // shared, so a slot may outlive the limiter
};

} // namespace QuikPush
