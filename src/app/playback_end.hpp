// youtube-tv - Telling a video that finished from a stream that broke.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The ffmpeg player has one way to stop: it marks the video stream drained
// and ended() turns true. It does that at the real end of the file, but also
// when the stream dies under it: reads that stall for a few seconds, three
// failed reads or three failed decodes in a row. The player screen took every
// ended() as the end of the video and did what Settings > Player > Playback
// mode says, so a stream that broke a few seconds in played the next
// suggestion or, with "Close at the end", went back to the menu (issue #29:
// "skips to a different video" or "drops you back to the main menu").
//
// This decides which of the two an end is, and how many times one video may be
// opened again where it stopped before the screen gives up on it.

#pragma once

#include <string>
#include <string_view>

namespace hui::app
{

// An end this close to the video's length is its real end. The clock is the
// sound's, which stops a little short of the picture's last frame, and a
// stream that breaks in its last seconds has nothing left worth reopening for.
inline constexpr double kEndToleranceS = 5.0;

// Answers whether a player that reports ended() stopped before the video did:
// it carries an error (a stalled read says so), or its clock stopped well short
// of a known length. A live stream or a video of unknown length (0) has no
// length to compare with, so only an error makes its end early.
bool ended_early(std::string_view error, double clock_s, double duration_s);

// How often one video is opened again after its stream broke. A stream that
// breaks once (a dropped connection, a host that stopped answering) usually
// plays on from a fresh URL; one that keeps breaking is not going to, and
// reopening it for ever would hold the viewer on a spinner.
class StreamRetries
{
  public:
    static constexpr int kMaxRetries = 2;

    // One reopen of `video_id`: true while its budget lasts. Another video
    // starts with a full budget.
    bool take(const std::string &video_id);
    // The video played on after a reopen long enough to count as healthy:
    // a later break gets the full budget again.
    void reset();
    int used() const
    {
        return used_;
    }

  private:
    std::string video_id_;
    int used_ = 0;
};

} // namespace hui::app
