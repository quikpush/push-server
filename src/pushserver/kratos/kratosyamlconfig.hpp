// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <chrono>
#include <filesystem>
#include <string>

namespace QuikPush
{

/**
 * @brief Values the push server reads from the Ory Kratos configuration file (kratos.yml).
 *
 * Only the session timings are extracted. Keys that are absent take the same defaults Kratos
 * applies: session.lifespan is 24h, and session.earliest_possible_extend is the effective
 * session lifespan.
 */
class KratosYamlConfig final
{
public:
    /**
     * @brief Loads the configuration from a kratos.yml file.
     * @param path Path to the Kratos YAML configuration file.
     * @return true on success; false if the file cannot be read, is not valid YAML, or holds an
     *         invalid duration. On failure the current values are left unchanged.
     */
    [[nodiscard]] bool LoadFromFile(const std::filesystem::path& path);

    /**
     * @brief Loads the configuration from YAML text.
     * @param yaml Contents of a Kratos YAML configuration.
     * @return true on success; false if the text is not valid YAML, session is not a mapping, or
     *         a duration is invalid. On failure the current values are left unchanged.
     */
    [[nodiscard]] bool LoadFromString(const std::string& yaml);

    /**
     * @brief Returns session.lifespan, truncated to whole seconds.
     * @return How long a Kratos session stays valid after it is issued or extended.
     */
    [[nodiscard]] std::chrono::seconds GetSessionLifespan() const;

    /**
     * @brief Returns session.earliest_possible_extend, truncated to whole seconds.
     * @return The remaining lifetime below which Kratos allows a session to be extended.
     */
    [[nodiscard]] std::chrono::seconds GetSessionEarliestPossibleExtend() const;

    static constexpr std::chrono::seconds DEFAULT_SESSION_LIFESPAN{ std::chrono::hours(24) };

private:
    std::chrono::seconds m_SessionLifespan = DEFAULT_SESSION_LIFESPAN;
    std::chrono::seconds m_SessionEarliestPossibleExtend = DEFAULT_SESSION_LIFESPAN;
};

} // namespace QuikPush
