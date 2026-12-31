// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

constexpr const char* MINIMAL_CONFIG = R"([server]
api_key = "0123456789abcdef0123456789abcdef"

[kratos]
public_url = "https://auth.example.com/session"
config = "config/kratos/kratos.yml"

[push]
project_id = "my-project"
client_email = "push@my-project.iam.gserviceaccount.com"
fcm_private_key = "/etc/quikpush/fcm-key.pem"

[vapid]
public_key = "public"
private_key = "private"

[database]
username = "quikpush"
name = "quikpush"
)";

constexpr const char* VAPID_SECTION = "[vapid]\npublic_key = \"public\"\nprivate_key = \"private\"\n"; // as in MINIMAL_CONFIG

/**
 * @brief MINIMAL_CONFIG with one piece of text replaced.
 */
std::string ConfigWith(std::string_view text, std::string_view replacement)
{
    std::string config = MINIMAL_CONFIG;
    const size_t position = config.find(text);
    REQUIRE(position != std::string::npos);
    return config.replace(position, text.size(), replacement);
}

/**
 * @brief The error message for an invalid configuration.
 */
std::string ErrorFor(const std::string& config)
{
    const std::expected<Options, Error> options = ParseOptions(config);
    REQUIRE_FALSE(options.has_value());
    return options.error().Message;
}

} // namespace

TEST_CASE("ParseOptions fills in defaults", "[options]")
{
    const std::expected<Options, Error> options = ParseOptions(MINIMAL_CONFIG);
    REQUIRE(options.has_value());

    CHECK(options->Server.BindAddress == "127.0.0.1");
    CHECK(options->Server.Port == 8080);
    CHECK(options->Server.Threads == 0);
    CHECK(options->Server.MaxPendingSends == 1000);
    CHECK(options->Server.AllowedOrigins.empty());
    CHECK_FALSE(options->Server.RegistrationAllowed);
    CHECK_FALSE(options->Server.EnforceMonthlyCalls);
    CHECK(options->Kratos.PublicUrl == "https://auth.example.com/session");
    CHECK(options->Kratos.ConfigFile == "config/kratos/kratos.yml");
    CHECK(options->Push.ProjectId == "my-project");
    CHECK(options->Push.FcmPrivateKeyPath == "/etc/quikpush/fcm-key.pem");
    CHECK(options->Push.DeviceExpiryDays == 30);
    CHECK(options->Database.Host == "localhost");
    CHECK(options->Database.Port == 5432);
    CHECK(options->Database.Password.empty());
    CHECK(options->Database.Connections == 4);
    CHECK(options->Log.Level == LogLevel::Info);
    CHECK(options->Vapid.PublicKey == "public");
    CHECK(options->Vapid.PrivateKey == "private");
}

TEST_CASE("ParseOptions reads every optional value", "[options]")
{
    std::string config = ConfigWith("[server]\n", "[server]\nbind_address = \"0.0.0.0\"\nport = 9000\nthreads = 3\nmax_pending_sends = 5\nregistration_allowed = true\nenforce_monthly_calls = true\n");
    config += "host = \"db\"\nport = 5433\npassword = \"pw\"\nconnections = 7\n[logging]\nlevel = \"debug\"\n";
    config.replace(config.find("[push]\n"), 7, "[push]\ndevice_expiry_days = 90\n");

    const std::expected<Options, Error> options = ParseOptions(config);
    REQUIRE(options.has_value());
    CHECK(options->Server.BindAddress == "0.0.0.0");
    CHECK(options->Server.Port == 9000);
    CHECK(options->Server.Threads == 3);
    CHECK(options->Server.MaxPendingSends == 5);
    CHECK(options->Server.RegistrationAllowed);
    CHECK(options->Server.EnforceMonthlyCalls);
    CHECK(options->Push.DeviceExpiryDays == 90);
    CHECK(options->Database.Host == "db");
    CHECK(options->Database.Port == 5433);
    CHECK(options->Database.Password == "pw");
    CHECK(options->Database.Connections == 7);
    CHECK(options->Log.Level == LogLevel::Debug);
}

TEST_CASE("ParseOptions names the invalid option", "[options]")
{
    CHECK(ErrorFor("").find("server.api_key") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("0123456789abcdef0123456789abcdef", "short")).find("server.api_key") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("[server]\n", "[server]\nport = 70000\n")).find("server.port") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("[server]\n", "[server]\nport = \"80\"\n")).find("server.port") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("[server]\n", "[server]\nregistration_allowed = 1\n")).find("server.registration_allowed") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("[server]\n", "[server]\nenforce_monthly_calls = \"true\"\n")).find("server.enforce_monthly_calls") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("https://auth", "auth")).find("kratos.public_url") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("\"my-project\"", "\"a/../b\"")).find("push.project_id") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("[push]\n", "[push]\ndevice_expiry_days = 0\n")).find("push.device_expiry_days") != std::string::npos);
    CHECK(ErrorFor(ConfigWith("\"quikpush\"", "7")).find("database.username") != std::string::npos);
    CHECK(ErrorFor(std::string(MINIMAL_CONFIG) + "[logging]\nlevel = \"loud\"\n").find("logging.level") != std::string::npos);
}

TEST_CASE("ParseOptions reads the allowed origins", "[options]")
{
    const std::expected<Options, Error> options = ParseOptions(ConfigWith("[server]\n", "[server]\nallowed_origins = [\"https://quikpu.sh\", \"http://localhost:5173\"]\n"));
    REQUIRE(options.has_value());
    CHECK(options->Server.AllowedOrigins == std::vector<std::string>{ "https://quikpu.sh", "http://localhost:5173" });

    for (const char* const invalid : { "\"https://quikpu.sh\"", "[7]", "[\"*\"]", "[\"quikpu.sh\"]", "[\"https://quikpu.sh/\"]", "[\"https://quikpu.sh/app\"]", "[\"https://QuikPu.sh\"]" })
    {
        INFO(invalid);
        CHECK(ErrorFor(ConfigWith("[server]\n", std::string("[server]\nallowed_origins = ") + invalid + "\n")).find("server.allowed_origins") != std::string::npos);
    }
}

TEST_CASE("ParseOptions requires the vapid section", "[options]")
{
    const std::string withoutSection = ConfigWith(VAPID_SECTION, "");

    CHECK(ErrorFor(withoutSection).find("vapid.public_key") != std::string::npos);
    // A value of that name is not a section
    CHECK(ErrorFor("vapid = \"public\"\n" + withoutSection).find("vapid.public_key") != std::string::npos);
}

TEST_CASE("ParseOptions requires both keys in the vapid section", "[options]")
{
    // Neither key
    CHECK(ErrorFor(ConfigWith(VAPID_SECTION, "[vapid]\n")).find("vapid.public_key") != std::string::npos);
    CHECK(ErrorFor(ConfigWith(VAPID_SECTION, "[vapid]\npublic_key = \"\"\nprivate_key = \"\"\n")).find("vapid.public_key") != std::string::npos);

    for (const char* const invalid : { "", "public_key = \"\"\n", "public_key = 7\n" })
    {
        INFO(invalid);
        CHECK(ErrorFor(ConfigWith("public_key = \"public\"\n", invalid)).find("vapid.public_key") != std::string::npos);
    }

    for (const char* const invalid : { "", "private_key = \"\"\n", "private_key = 7\n" })
    {
        INFO(invalid);
        CHECK(ErrorFor(ConfigWith("private_key = \"private\"\n", invalid)).find("vapid.private_key") != std::string::npos);
    }
}

TEST_CASE("ParseOptions never quotes a configured value", "[options]")
{
    CHECK(ErrorFor("[database]\npassword = \"SECRET\nx").find("SECRET") == std::string::npos);
    CHECK(ErrorFor(ConfigWith("0123456789abcdef0123456789abcdef", "SECRET")).find("SECRET") == std::string::npos);
    CHECK(ErrorFor(ConfigWith(VAPID_SECTION, "[vapid]\nprivate_key = \"SECRET\"\n")).find("SECRET") == std::string::npos);
}

TEST_CASE("LoadOptions reports a missing file", "[options]")
{
    CHECK_FALSE(LoadOptions("no-such-file.toml").has_value());
}

TEST_CASE("The sample configuration is valid", "[options]")
{
    std::ifstream file(std::filesystem::path(__FILE__).parent_path() / "../../config/server.toml");
    REQUIRE(file.is_open());
    std::string config{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };

    // The sample leaves kratos.config at its default, which only exists on a deployed server
    const std::string_view section = "[kratos]";
    const size_t position = config.find(section);
    REQUIRE(position != std::string::npos);
    config.insert(position + section.size(), "\nconfig = \"config/kratos/kratos.yml\"");

    const std::expected<Options, Error> options = ParseOptions(config);
    INFO((options.has_value() ? std::string() : options.error().Message));
    CHECK(options.has_value());
}

} // namespace QuikPush::Tests
