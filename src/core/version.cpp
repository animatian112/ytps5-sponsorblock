// ps5-homebrew-ui - The app version, read from the packaged param.json.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/version.hpp"

#include "core/save_file.hpp"

#include <cctype>

namespace hui
{

std::string content_version(std::string_view param_json)
{
    constexpr std::string_view kKey = "\"contentVersion\"";
    const std::size_t key = param_json.find(kKey);
    if (key == std::string_view::npos)
        return {};
    const std::size_t open = param_json.find('"', param_json.find(':', key + kKey.size()));
    if (open == std::string_view::npos)
        return {};
    const std::size_t close = param_json.find('"', open + 1);
    if (close == std::string_view::npos)
        return {};
    const std::string_view value = param_json.substr(open + 1, close - open - 1);
    // NN.NNN.NNN, as the build and release tooling require.
    if (value.size() != 10 || value[2] != '.' || value[6] != '.')
        return {};
    for (std::size_t i = 0; i < value.size(); ++i)
    {
        if (i != 2 && i != 6 && std::isdigit(static_cast<unsigned char>(value[i])) == 0)
            return {};
    }
    return std::string(value);
}

bool is_game_category(std::string_view param_json)
{
    const std::size_t key = param_json.find("\"applicationCategoryType\"");
    if (key == std::string_view::npos)
        return false;
    std::size_t at = param_json.find(':', key);
    if (at == std::string_view::npos)
        return false;
    ++at;
    while (at < param_json.size() && (param_json[at] == ' ' || param_json[at] == '\t'))
        ++at;
    return at < param_json.size() && param_json[at] == '0' &&
           (at + 1 >= param_json.size() ||
            std::isdigit(static_cast<unsigned char>(param_json[at + 1])) == 0);
}

std::string read_content_version(const std::string &path)
{
    std::string text;
    return save::read_file(path, &text) ? content_version(text) : std::string();
}

std::string build_label(std::string_view text)
{
    std::string_view line = text.substr(0, text.find('\n'));
    // printf '%s\n' ends the line with \n; an editor on Windows might add \r.
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
        line.remove_suffix(1);
    if (line.empty() || line.size() > 40)
        return {};
    for (const char c : line)
    {
        const bool allowed = std::isalnum(static_cast<unsigned char>(c)) != 0 || c == ' ' ||
                             c == ',' || c == '.' || c == '_' || c == '#' || c == '-';
        if (!allowed)
            return {};
    }
    return std::string(line);
}

std::string read_build_label(const std::string &path)
{
    std::string text;
    return save::read_file(path, &text) ? build_label(text) : std::string();
}

std::string describe_build(std::string_view version, std::string_view stamp, std::string_view label)
{
    std::string text(version);
    if (!text.empty())
        text += "  ";
    text += stamp;
    if (!label.empty())
    {
        text += "  (";
        text += label;
        text += ')';
    }
    return text;
}

} // namespace hui
