// ps5-homebrew-ui - App version parsing tests.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/version.hpp"

#include <gtest/gtest.h>

#ifndef HUI_SOURCE_DIR
#define HUI_SOURCE_DIR "."
#endif

TEST(Version, ReadsContentVersion)
{
    EXPECT_EQ(hui::content_version(R"({"titleId": "PPSA99006", "contentVersion": "01.002.030"})"),
              "01.002.030");
    EXPECT_EQ(hui::content_version(R"({"contentVersion":"12.345.678","x":1})"), "12.345.678");
}

TEST(Version, RejectsMissingOrMalformed)
{
    EXPECT_EQ(hui::content_version("{}"), "");
    EXPECT_EQ(hui::content_version(R"({"contentVersion": "1.0.0"})"), "");
    EXPECT_EQ(hui::content_version(R"({"contentVersion": "01.00a.000"})"), "");
    EXPECT_EQ(hui::content_version(R"({"contentVersion": )"), "");
}

TEST(Version, TheRepositoryParamJsonHasOne)
{
    const std::string version =
        hui::read_content_version(std::string(HUI_SOURCE_DIR) + "/sce_sys/param.json");
    EXPECT_EQ(version.size(), 10u) << version;
    EXPECT_EQ(hui::read_content_version("/nonexistent/param.json"), "");
}

TEST(Version, TellsAGameInstallFromAMediaOne)
{
    EXPECT_TRUE(hui::is_game_category(R"({"applicationCategoryType": 0, "x": 1})"));
    EXPECT_FALSE(hui::is_game_category(R"({"applicationCategoryType": 65536})"));
    EXPECT_FALSE(hui::is_game_category(R"({"titleId": "PPSA98260"})"));
}

TEST(Version, ReadsTheBuildLabelOfAPullRequestBuild)
{
    // tools/build.sh writes it with printf '%s\n'.
    EXPECT_EQ(hui::build_label("PR 31, 1a2b3c4\n"), "PR 31, 1a2b3c4");
    EXPECT_EQ(hui::build_label("PR 31, 1a2b3c4"), "PR 31, 1a2b3c4");
    EXPECT_EQ(hui::build_label("PR 31, 1a2b3c4\r\n"), "PR 31, 1a2b3c4");
    EXPECT_EQ(hui::build_label("nightly_2026-12.14 #3\nsecond line ignored"),
              "nightly_2026-12.14 #3");
}

TEST(Version, IgnoresADamagedOrMissingBuildLabel)
{
    EXPECT_EQ(hui::build_label(""), "");
    EXPECT_EQ(hui::build_label("\n"), "");
    EXPECT_EQ(hui::build_label("PR 31; rm -rf"), "");      // ';' is outside the charset
    EXPECT_EQ(hui::build_label("PR \xE2\x80\x94 31"), ""); // so is anything non-ASCII
    EXPECT_EQ(hui::build_label(std::string(41, 'a')), ""); // longer than build.sh allows
    EXPECT_EQ(hui::build_label(std::string(40, 'a')), std::string(40, 'a'));
    EXPECT_EQ(hui::read_build_label("/nonexistent/build-label.txt"), "");
}

TEST(Version, DescribesReleaseAndTestBuildsApart)
{
    EXPECT_EQ(hui::describe_build("01.000.220", "Dec 14 2026 02:56:56", ""),
              "01.000.220  Dec 14 2026 02:56:56");
    EXPECT_EQ(hui::describe_build("01.000.220", "Dec 14 2026 02:56:56", "PR 31, 1a2b3c4"),
              "01.000.220  Dec 14 2026 02:56:56  (PR 31, 1a2b3c4)");
    EXPECT_EQ(hui::describe_build("", "Dec 14 2026 02:56:56", ""), "Dec 14 2026 02:56:56");
    EXPECT_EQ(hui::describe_build("", "Dec 14 2026 02:56:56", "PR 9, abcdef0"),
              "Dec 14 2026 02:56:56  (PR 9, abcdef0)");
}
