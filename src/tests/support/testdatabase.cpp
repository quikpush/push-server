// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/testdatabase.hpp>

#include <pushserver/options.hpp>

#include <catch2/catch_test_macros.hpp>
#include <stduuid/uuid.h>

#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>

namespace QuikPush::Tests
{

namespace
{

std::string ReadEnvironment(const char* const name, const std::string& fallback)
{
    const char* const value = std::getenv(name); // NOLINT(concurrency-mt-unsafe) the tests never change the environment
    return value != nullptr ? std::string(value) : fallback;
}

} // namespace

Options::DatabaseConfig RequireTestDatabase()
{
    Options::DatabaseConfig options;
    options.Host = ReadEnvironment("QUIKPUSH_TEST_PG_HOST", "");
    if (options.Host.empty())
    {
        SKIP("QUIKPUSH_TEST_PG_HOST is not set");
    }

    options.Port = static_cast<uint16_t>(std::stoul(ReadEnvironment("QUIKPUSH_TEST_PG_PORT", "5432")));
    options.Username = ReadEnvironment("QUIKPUSH_TEST_PG_USER", "postgres");
    options.Password = ReadEnvironment("QUIKPUSH_TEST_PG_PASSWORD", "");
    options.Name = ReadEnvironment("QUIKPUSH_TEST_PG_DATABASE", "postgres");
    options.Connections = 2;
    return options;
}

uuids::uuid NewUserId()
{
    static std::mt19937 generator(std::random_device{}());
    return uuids::uuid_random_generator(generator)();
}

} // namespace QuikPush::Tests
