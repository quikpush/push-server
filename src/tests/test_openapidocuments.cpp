// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/openapidocuments.hpp>
#include <pushserver/http/openapirenderer.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <fmt/format.h>
#include <yaml-cpp/yaml.h>

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace QuikPush::Tests
{

namespace
{

using TagNames = std::map<std::string, std::string>;

/**
 * @brief Checks that two nodes are the same, apart from the text that is translated and the names of the tags.
 * @param tags The French name of each English tag.
 */
void CheckSameStructure(const YAML::Node& english, const YAML::Node& french, const std::string& path, const TagNames& tags) // NOLINT(misc-no-recursion)
{
    static const std::set<std::string> TRANSLATED_KEYS{ "title", "summary", "description" };

    INFO(path);
    REQUIRE(french.IsDefined());
    REQUIRE(english.Type() == french.Type());

    if (english.IsMap())
    {
        CHECK(english.size() == french.size());
        for (const YAML::detail::iterator_value& entry : english)
        {
            const std::string key = entry.first.as<std::string>();
            const std::string childPath = fmt::format("{}/{}", path, key);
            INFO(childPath);
            const YAML::Node translated = french[key];
            REQUIRE(translated.IsDefined());
            if (TRANSLATED_KEYS.contains(key) && entry.second.IsScalar())
            {
                REQUIRE(translated.IsScalar());
                CHECK_FALSE(translated.Scalar().empty());
            }
            else if (key == "tags" && !path.empty())
            {
                REQUIRE(entry.second.size() == translated.size());
                for (size_t index = 0; index < entry.second.size(); ++index)
                {
                    CHECK(tags.at(entry.second[index].as<std::string>()) == translated[index].as<std::string>());
                }
            }
            else if (key != "tags")
            {
                CheckSameStructure(entry.second, translated, childPath, tags);
            }
        }
    }
    else if (english.IsSequence())
    {
        REQUIRE(english.size() == french.size());
        for (size_t index = 0; index < english.size(); ++index)
        {
            CheckSameStructure(english[index], french[index], fmt::format("{}/{}", path, index), tags);
        }
    }
    else
    {
        CHECK(english.Scalar() == french.Scalar());
    }
}

} // namespace

TEST_CASE("The French OpenAPI description has the same structure as the English one", "[openapi]")
{
    const bool enforcesMonthlyCalls = GENERATE(false, true);
    CAPTURE(enforcesMonthlyCalls);
    const YAML::Node english = YAML::Load(RenderOpenApi(OpenApiEnglish(), enforcesMonthlyCalls));
    const YAML::Node french = YAML::Load(RenderOpenApi(OpenApiFrench(), enforcesMonthlyCalls));

    REQUIRE(english["tags"].size() == french["tags"].size());
    TagNames tags;
    for (size_t index = 0; index < english["tags"].size(); ++index)
    {
        tags[english["tags"][index]["name"].as<std::string>()] = french["tags"][index]["name"].as<std::string>();
        CHECK(french["tags"][index]["description"].IsDefined());
    }

    CheckSameStructure(english, french, "", tags);
}

TEST_CASE("The OpenAPI descriptions describe the token and usage endpoints", "[openapi]")
{
    for (const std::string_view document : { OpenApiEnglish(), OpenApiFrench() })
    {
        const YAML::Node paths = YAML::Load(std::string{ document })["paths"];

        CHECK(paths["/v1/auth/tokens"]["get"].IsDefined());
        CHECK(paths["/v1/auth/tokens"]["post"].IsDefined());
        CHECK(paths["/v1/auth/tokens/{token-id}"]["delete"].IsDefined());
        CHECK(paths["/v1/users/me/usage"]["get"].IsDefined());
    }
}

TEST_CASE("The OpenAPI descriptions describe the send endpoint without a user id", "[openapi]")
{
    for (const std::string_view document : { OpenApiEnglish(), OpenApiFrench() })
    {
        const YAML::Node paths = YAML::Load(std::string{ document })["paths"];

        CHECK(paths["/v1/messages"]["post"].IsDefined());
        CHECK_FALSE(paths["/v1/messages"]["post"]["parameters"].IsDefined());
        CHECK_FALSE(paths["/v1/users/{user-id}/messages"].IsDefined());
    }
}

TEST_CASE("The OpenAPI descriptions describe the VAPID public key endpoint as one that needs no token", "[openapi]")
{
    for (const std::string_view document : { OpenApiEnglish(), OpenApiFrench() })
    {
        const YAML::Node operation = YAML::Load(std::string{ document })["paths"]["/v1/vapid/public-key"]["get"];

        REQUIRE(operation.IsDefined());
        REQUIRE(operation["security"].IsSequence());
        CHECK(operation["security"].size() == 0);
    }
}

TEST_CASE("The OpenAPI descriptions say whether this server enforces the monthly call limit", "[openapi]")
{
    const std::string englishOff = RenderOpenApi(OpenApiEnglish(), false);
    const std::string englishOn = RenderOpenApi(OpenApiEnglish(), true);
    CHECK(englishOff.contains("This server does not enforce the monthly call limit."));
    CHECK_FALSE(englishOff.contains("This server enforces"));
    CHECK(englishOn.contains("This server enforces all of these limits, including the monthly call limit."));
    CHECK_FALSE(englishOn.contains("server does not enforce"));

    const std::string frenchOff = RenderOpenApi(OpenApiFrench(), false);
    const std::string frenchOn = RenderOpenApi(OpenApiFrench(), true);
    CHECK(frenchOff.contains("Ce serveur n'applique pas la limite d'appels par mois."));
    CHECK_FALSE(frenchOff.contains("Ce serveur applique"));
    CHECK(frenchOn.contains("Ce serveur applique toutes ces limites, y compris la limite d'appels par mois."));
    CHECK_FALSE(frenchOn.contains("serveur n'applique pas"));

    // Both texts of a pair are needed, and a tag must not be left in the text
    for (const std::string& document : { englishOff, englishOn, frenchOff, frenchOn })
    {
        CHECK_FALSE(document.contains("{{"));
        CHECK_FALSE(document.contains("}}"));
    }
}

} // namespace QuikPush::Tests
