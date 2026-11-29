// youtube-tv - The Music tab, from what the viewer actually listens to.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Every song played for half a minute is noted on the console
// (<data>/music.txt: the newest 100, with how often each was played). The
// Music tab then opens with rows of its own above YouTube's Music channel:
// "Listen again" (those songs, newest first) and "Because you listened to
// <artist>" for the artists played most lately, each a row of the songs
// YouTube suggests next to that artist's latest song (its watch page),
// asked as the account on a thread of its own.

#pragma once

#include "yt/types.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hui::app
{

class MusicTaste
{
  public:
    struct Song
    {
        yt::FeedItem item;
        int plays = 0;
    };

    void parse(std::string_view data);
    std::string serialize() const;

    // A song played: moved to the front, its plays counted. True when the
    // list changed (and wants saving).
    bool note(const yt::FeedItem &item);
    const std::vector<Song> &songs() const
    {
        return songs_;
    }

    // Whether a video that played is a song: YouTube says so (musicVideoType,
    // the category), or its channel is an artist's ("... - Topic", VEVO), or
    // it was opened from the Music tab.
    static bool is_song(const yt::VideoInfo &info, bool from_music_tab);

    // The songs the "Because you listened to" rows grow from: the latest
    // song of each artist, the artists ranked by plays among the newest 30.
    std::vector<yt::FeedItem> seeds(std::size_t count) const;

    // The Music tab's own rows ("Listen again", then the suggestions), as
    // feed items with their shelf set; empty when nothing was noted yet.
    std::vector<yt::FeedItem> rows() const;
    // Bumped whenever rows() would answer differently.
    std::uint64_t revision() const;

    // The Music tab asks for the suggestion rows as it opens; the app then
    // fetches them (it knows the account and the region).
    void want_suggestions()
    {
        wanted_ = true;
    }
    bool suggestions_wanted() const;
    void fetch_suggestions(const std::string &access_token, const std::string &gl,
                           const std::string &hl);

    struct Fetch;

  private:
    std::vector<Song> songs_;
    std::uint64_t revision_ = 1;
    bool wanted_ = false;
    std::shared_ptr<Fetch> fetch_;
    std::string fetched_for_; // the seeds the last fetch grew from
    double fetched_at_ = -1.0;
};

} // namespace hui::app
