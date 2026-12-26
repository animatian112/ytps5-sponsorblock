// youtube-tv - Telling a video that finished from a stream that broke.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/playback_end.hpp"

namespace hui::app
{

bool ended_early(std::string_view error, double clock_s, double duration_s)
{
    // Near the length it is the end, error or not: there is nothing to save.
    if (duration_s > 0.0 && clock_s >= duration_s - kEndToleranceS)
        return false;
    if (!error.empty())
        return true;
    return duration_s > 0.0;
}

bool StreamRetries::take(const std::string &video_id)
{
    if (video_id != video_id_)
    {
        video_id_ = video_id;
        used_ = 0;
    }
    if (used_ >= kMaxRetries)
        return false;
    ++used_;
    return true;
}

void StreamRetries::reset()
{
    used_ = 0;
}

} // namespace hui::app
