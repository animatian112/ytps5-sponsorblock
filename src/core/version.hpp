// ps5-homebrew-ui - The app version, read from the packaged param.json.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <string_view>

namespace hui
{

// The "contentVersion" value (PlayStation NN.NNN.NNN, e.g. "01.000.000") from
// param.json text, or "" when it is missing or malformed. Release tags use the
// same string, so what the app shows matches the GitHub release.
std::string content_version(std::string_view param_json);

// Reads param.json from path; "" when it cannot be read.
std::string read_content_version(const std::string &path);

// True when param.json text installs the app as a game (applicationCategoryType
// 0, the Games tab) rather than a media app (65536).
bool is_game_category(std::string_view param_json);

// The name of a test build from build-label.txt text ("PR 31, 1a2b3c4"), or ""
// for a release. CI writes that file next to eboot.bin for pull-request builds
// only, and a PR build still carries the last release's contentVersion, so
// without it a log from a test build reads exactly like one from that release.
// Only the first line counts; it must keep to what tools/build.sh accepts (1 to
// 40 letters, digits, spaces or , . _ # -), so a damaged file is ignored rather
// than shown.
std::string build_label(std::string_view text);

// Reads build-label.txt from path; "" when there is none (every release).
std::string read_build_label(const std::string &path);

// What the app calls itself in the log and in Settings: "<version>  <stamp>",
// then "  (<label>)" for a test build. An unknown version leaves just the stamp.
std::string describe_build(std::string_view version, std::string_view stamp,
                           std::string_view label);

} // namespace hui
