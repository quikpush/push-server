// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/kratos/kratosyamlconfig.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <string>

using QuikPush::KratosYamlConfig;

namespace
{

std::string SessionYaml(const std::string& sessionBody)
{
    return "version: v25.4.0\n"
           "session:\n"
           "  cookie:\n"
           "    same_site: Lax\n" +
           sessionBody;
}

} // namespace

TEST_CASE("KratosYamlConfig defaults", "[kratos][config]")
{
    const KratosYamlConfig config;

    REQUIRE(config.GetSessionLifespan() == std::chrono::hours(24));
    REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::hours(24));
}

TEST_CASE("KratosYamlConfig reads session timings from a full Kratos config", "[kratos][config]")
{
    const std::string yaml =
        "version: v25.4.0\n"
        "dsn: postgres://user:pass@localhost:5432/kratos?sslmode=disable\n"
        "serve:\n"
        "  public:\n"
        "    port: 4433\n"
        "    cors:\n"
        "      enabled: true\n"
        "      allowed_origins:\n"
        "      - '*'\n"
        "selfservice:\n"
        "  flows:\n"
        "    settings:\n"
        "      privileged_session_max_age: 15m\n"
        "    login:\n"
        "      lifespan: 10m\n"
        "session:\n"
        "  cookie:\n"
        "    same_site: Lax\n"
        "  lifespan: 24h\n"
        "  earliest_possible_extend: 1h\n"
        "  whoami:\n"
        "    tokenizer:\n"
        "      templates: {}\n"
        "ciphers:\n"
        "  algorithm: xchacha20-poly1305\n";

    KratosYamlConfig config;
    REQUIRE(config.LoadFromString(yaml));
    REQUIRE(config.GetSessionLifespan() == std::chrono::hours(24));
    REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::hours(1));
}

TEST_CASE("KratosYamlConfig applies Kratos defaults for missing keys", "[kratos][config]")
{
    SECTION("No session section")
    {
        KratosYamlConfig config;
        REQUIRE(config.LoadFromString("version: v25.4.0\n"));
        REQUIRE(config.GetSessionLifespan() == std::chrono::hours(24));
        REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::hours(24));
    }

    SECTION("Empty document")
    {
        KratosYamlConfig config;
        REQUIRE(config.LoadFromString(""));
        REQUIRE(config.GetSessionLifespan() == std::chrono::hours(24));
        REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::hours(24));
    }

    SECTION("earliest_possible_extend falls back to the configured lifespan")
    {
        KratosYamlConfig config;
        REQUIRE(config.LoadFromString(SessionYaml("  lifespan: 12h\n")));
        REQUIRE(config.GetSessionLifespan() == std::chrono::hours(12));
        REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::hours(12));
    }

    SECTION("lifespan falls back to 24h")
    {
        KratosYamlConfig config;
        REQUIRE(config.LoadFromString(SessionYaml("  earliest_possible_extend: 30m\n")));
        REQUIRE(config.GetSessionLifespan() == std::chrono::hours(24));
        REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::minutes(30));
    }
}

TEST_CASE("KratosYamlConfig parses Go duration syntax", "[kratos][config]")
{
    struct Case
    {
        std::string Text;
        std::chrono::seconds Expected;
    };

    const Case cases[] = {
        { "1h30m", std::chrono::seconds(5400) },
        { "90s", std::chrono::seconds(90) },
        { "1.5h", std::chrono::seconds(5400) },
        { "2h45m30s", std::chrono::seconds(9930) },
        { "0", std::chrono::seconds(0) },
        { "1500ms", std::chrono::seconds(1) },
        { "\"36h\"", std::chrono::seconds(129600) },
    };

    for (const Case& testCase : cases)
    {
        CAPTURE(testCase.Text);

        KratosYamlConfig config;
        REQUIRE(config.LoadFromString(SessionYaml("  lifespan: " + testCase.Text + "\n")));
        REQUIRE(config.GetSessionLifespan() == testCase.Expected);
    }
}

TEST_CASE("KratosYamlConfig rejects invalid input and keeps previous values", "[kratos][config]")
{
    const char* const invalid[] = {
        "  lifespan: 24x\n",
        "  lifespan: h\n",
        "  lifespan: 24\n",
        "  lifespan: -1h\n",
        "  lifespan: ''\n",
        "  lifespan: [1h]\n",
        "  earliest_possible_extend: 1h 30m\n",
        "  lifespan: 9999999999999h\n",
    };

    for (const char* const body : invalid)
    {
        CAPTURE(body);

        KratosYamlConfig config;
        REQUIRE(config.LoadFromString(SessionYaml("  lifespan: 2h\n  earliest_possible_extend: 5m\n")));
        REQUIRE_FALSE(config.LoadFromString(SessionYaml(body)));
        REQUIRE(config.GetSessionLifespan() == std::chrono::hours(2));
        REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::minutes(5));
    }

    SECTION("Malformed YAML")
    {
        KratosYamlConfig config;
        REQUIRE_FALSE(config.LoadFromString("session: [unclosed\n"));
    }

    SECTION("session is not a mapping")
    {
        KratosYamlConfig config;
        REQUIRE_FALSE(config.LoadFromString("session: 24h\n"));
    }

    SECTION("Missing file")
    {
        KratosYamlConfig config;
        REQUIRE_FALSE(config.LoadFromFile("does/not/exist/kratos.yml"));
    }
}

TEST_CASE("KratosYamlConfig loads the repository kratos.yml", "[kratos][config]")
{
    KratosYamlConfig config;

    // Relative to the repository root, which is the working directory the tests run from.
    const std::filesystem::path kratosPath = std::filesystem::path{ "config" } / "kratos" / "kratos.yml";
    CAPTURE(std::filesystem::current_path(), kratosPath);
    REQUIRE(config.LoadFromFile(kratosPath));
    REQUIRE(config.GetSessionLifespan() == std::chrono::hours(24));
    REQUIRE(config.GetSessionEarliestPossibleExtend() == std::chrono::hours(1));
}
