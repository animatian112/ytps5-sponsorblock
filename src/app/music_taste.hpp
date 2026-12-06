// youtube-tv - The Music tab, from what the viewer actually listens to.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The account's own listening comes first: its Home's Mixes and songs, and
// the songs in its watch history. Every song played for half a minute is
// also noted on the console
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
    // the category), it was opened from the Music tab, or its card reads as
    // one (looks_like_music).
    static bool is_song(const yt::VideoInfo &info, bool from_music_tab);
    // A card that reads as music: an artist's channel ("... - Topic", VEVO,
    // "Official"), or a title such as "(Official Video)", "Lyrics", "ft.".
    static bool looks_like_music(const std::string &title, const std::string &author);
    // A Mix card (a radio playlist YouTube made for the account).
    static bool is_mix(const yt::FeedItem &item);

    // What the account's own feeds say it listens to, as the Music tab
    // opens: its Home (Mixes made for it, songs picked for it) and its watch
    // history (songs heard on YouTube anywhere). The rows use them along
    // with the songs played here.
    void set_account_feeds(const std::vector<yt::FeedItem> &home,
                           const std::vector<yt::FeedItem> &history);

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
    std::vector<yt::FeedItem> history_songs_; // the watch history's songs, newest first
    std::vector<yt::FeedItem> home_mixes_;
    std::vector<yt::FeedItem> home_songs_;
    std::string account_key_; // what set_account_feeds last saw
    std::uint64_t revision_ = 1;
    bool wanted_ = false;
    std::shared_ptr<Fetch> fetch_;
    std::string fetched_for_; // the seeds the last fetch grew from
    double fetched_at_ = -1.0;
};

} // namespace hui::app
