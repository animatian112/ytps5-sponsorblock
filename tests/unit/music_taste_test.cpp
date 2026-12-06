// youtube-tv - The Music tab's own rows: the songs noted, the artists ranked.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/music_taste.hpp"

#include <gtest/gtest.h>

#include <string>

namespace
{

yt::FeedItem song(const std::string &id, const std::string &author)
{
    yt::FeedItem item;
    item.video_id = id;
    item.title = "Song " + id;
    item.author = author;
    item.thumbnail_url = "https://i.ytimg.com/vi/" + id + "/mqdefault.jpg";
    return item;
}

TEST(MusicTaste, NotesNewestFirstOnceEach)
{
    hui::app::MusicTaste taste;
    taste.note(song("a", "Artist A"));
    taste.note(song("b", "Artist B"));
    taste.note(song("a", "Artist A"));
    ASSERT_EQ(taste.songs().size(), 2u);
    EXPECT_EQ(taste.songs()[0].item.video_id, "a");
    EXPECT_EQ(taste.songs()[0].plays, 2);
    const std::vector<yt::FeedItem> rows = taste.rows();
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].shelf, "Listen again");
}

TEST(MusicTaste, SeedsAreTheMostPlayedArtists)
{
    hui::app::MusicTaste taste;
    taste.note(song("a1", "A"));
    taste.note(song("b1", "B"));
    taste.note(song("b2", "B"));
    taste.note(song("c1", "C"));
    const std::vector<yt::FeedItem> seeds = taste.seeds(2);
    ASSERT_EQ(seeds.size(), 2u);
    EXPECT_EQ(seeds[0].video_id, "b2"); // B: two plays, its newest song
    EXPECT_EQ(seeds[1].video_id, "c1"); // then the one heard last
}

TEST(MusicTaste, SurvivesTheFile)
{
    hui::app::MusicTaste taste;
    taste.note(song("a", "Artist\tA"));
    taste.note(song("a", "Artist\tA"));
    hui::app::MusicTaste back;
    back.parse(taste.serialize());
    ASSERT_EQ(back.songs().size(), 1u);
    EXPECT_EQ(back.songs()[0].plays, 2);
    EXPECT_EQ(back.songs()[0].item.author, "Artist A");
}

TEST(MusicTaste, KnowsASong)
{
    yt::VideoInfo info;
    info.author = "Someone - Topic";
    EXPECT_TRUE(hui::app::MusicTaste::is_song(info, false));
    info.author = "A vlogger";
    EXPECT_FALSE(hui::app::MusicTaste::is_song(info, false));
    EXPECT_TRUE(hui::app::MusicTaste::is_song(info, true));
    info.music = true;
    EXPECT_TRUE(hui::app::MusicTaste::is_song(info, false));
}

TEST(MusicTaste, TakesTheAccountsListening)
{
    hui::app::MusicTaste taste;
    std::vector<yt::FeedItem> home(3);
    home[0].video_id = "VLRDabc";
    home[0].title = "Mix - Some Band";
    home[1].video_id = "v1";
    home[1].title = "Some Band - Song (Official Video)";
    home[1].author = "Some Band";
    home[2].video_id = "v2";
    home[2].title = "My vlog";
    home[2].author = "Vlogger";
    std::vector<yt::FeedItem> history(1);
    history[0].video_id = "h1";
    history[0].title = "Other";
    history[0].author = "Artist - Topic";
    taste.set_account_feeds(home, history);
    const std::vector<yt::FeedItem> rows = taste.rows();
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(rows[0].video_id, "h1");
    EXPECT_EQ(rows[0].shelf, "Listen again");
    EXPECT_EQ(rows[1].shelf, "Your mixes");
    EXPECT_EQ(rows[2].video_id, "v1");
    EXPECT_EQ(rows[2].shelf, "Picked for you");
    ASSERT_EQ(taste.seeds(3).size(), 1u);
}

} // namespace
