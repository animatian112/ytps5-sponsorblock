// youtube-tv - The Music tab, from what the viewer actually listens to.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/music_taste.hpp"

#include "yt/innertube.hpp"
#include "yt/log.hpp"

#include <pthread.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace hui::app
{

namespace
{

constexpr std::size_t kKept = 100;       // songs remembered
constexpr std::size_t kListenAgain = 20; // songs in "Listen again"
constexpr std::size_t kSeeds = 3;        // "Because you listened to" rows
constexpr std::size_t kRowLength = 20;
// The suggestions are asked again after this long, or when the seeds change.
constexpr double kRefetchSeconds = 30.0 * 60.0;

double now_seconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool ends_with(std::string_view text, std::string_view tail)
{
    return text.size() >= tail.size() && text.substr(text.size() - tail.size()) == tail;
}

// Tabs and newlines would break a line of the file.
std::string field(std::string text)
{
    for (char &c : text)
    {
        if (c == '\t' || c == '\n' || c == '\r')
            c = ' ';
    }
    return text;
}

} // namespace

struct MusicTaste::Fetch
{
    std::mutex mutex;
    bool done = false;
    std::vector<yt::FeedItem> rows;
    std::uint64_t revision = 0;
    std::vector<yt::FeedItem> seeds;
    std::string token;
    std::string gl;
    std::string hl;
};

namespace
{

void *fetch_entry(void *argument)
{
    std::unique_ptr<std::shared_ptr<MusicTaste::Fetch>> holder(
        static_cast<std::shared_ptr<MusicTaste::Fetch> *>(argument));
    MusicTaste::Fetch &fetch = **holder;
    yt::InnerTube tube;
    tube.set_timeout(15);
    tube.set_region(fetch.gl, fetch.hl);
    tube.set_access_token(fetch.token);
    std::vector<yt::FeedItem> rows;
    std::set<std::string> taken;
    for (const yt::FeedItem &seed : fetch.seeds)
        taken.insert(seed.video_id);
    for (const yt::FeedItem &seed : fetch.seeds)
    {
        yt::FeedPage page;
        if (!tube.related(seed.video_id, &page))
            continue;
        const std::string shelf = "Because you listened to " + seed.author;
        std::size_t count = 0;
        for (yt::FeedItem &item : page.items)
        {
            if (count == kRowLength)
                break;
            if (item.video_id.empty() || item.short_form || item.live || item.is_channel() ||
                item.is_playlist() || !taken.insert(item.video_id).second)
                continue;
            item.shelf = shelf;
            rows.push_back(std::move(item));
            ++count;
        }
        yt::log::line("music: %zu suggestions after %s (%s)", count, seed.video_id.c_str(),
                      seed.author.c_str());
    }
    const std::lock_guard<std::mutex> lock(fetch.mutex);
    fetch.rows = std::move(rows);
    fetch.done = true;
    ++fetch.revision;
    return nullptr;
}

} // namespace

void MusicTaste::parse(std::string_view data)
{
    songs_.clear();
    while (!data.empty())
    {
        const std::size_t end = data.find('\n');
        std::string_view line = data.substr(0, end);
        data = end == std::string_view::npos ? std::string_view() : data.substr(end + 1);
        // id, plays, title, author, thumbnail
        std::vector<std::string> parts;
        while (true)
        {
            const std::size_t tab = line.find('\t');
            parts.emplace_back(line.substr(0, tab));
            if (tab == std::string_view::npos)
                break;
            line.remove_prefix(tab + 1);
        }
        if (parts.size() < 5 || parts[0].empty() || songs_.size() >= kKept)
            continue;
        Song song;
        song.item.video_id = parts[0];
        song.plays = std::max(1, std::atoi(parts[1].c_str()));
        song.item.title = parts[2];
        song.item.author = parts[3];
        song.item.thumbnail_url = parts[4];
        songs_.push_back(std::move(song));
    }
    ++revision_;
}

std::string MusicTaste::serialize() const
{
    std::string data;
    for (const Song &song : songs_)
    {
        data += field(song.item.video_id) + '\t' + std::to_string(song.plays) + '\t' +
                field(song.item.title) + '\t' + field(song.item.author) + '\t' +
                field(song.item.thumbnail_url) + '\n';
    }
    return data;
}

bool MusicTaste::note(const yt::FeedItem &item)
{
    if (item.video_id.empty())
        return false;
    Song song;
    song.item.video_id = item.video_id;
    song.item.title = item.title;
    song.item.author = item.author;
    song.item.thumbnail_url = item.thumbnail_url;
    song.item.length_s = item.length_s;
    song.plays = 1;
    const auto found = std::find_if(songs_.begin(), songs_.end(), [&](const Song &kept)
                                    { return kept.item.video_id == item.video_id; });
    if (found != songs_.end())
    {
        song.plays = found->plays + 1;
        if (song.item.thumbnail_url.empty())
            song.item.thumbnail_url = found->item.thumbnail_url;
        songs_.erase(found);
    }
    songs_.insert(songs_.begin(), std::move(song));
    if (songs_.size() > kKept)
        songs_.resize(kKept);
    ++revision_;
    return true;
}

bool MusicTaste::is_song(const yt::VideoInfo &info, bool from_music_tab)
{
    if (info.live_now)
        return false;
    return info.music || from_music_tab || looks_like_music(info.title, info.author);
}

bool MusicTaste::looks_like_music(const std::string &title, const std::string &author)
{
    if (ends_with(author, " - Topic") || author.find("VEVO") != std::string::npos ||
        author.find("Official") != std::string::npos)
        return true;
    std::string lower = title;
    for (char &c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const char *const kMarks[] = {
        "official video", "official music video",
        "official audio", "official lyric",
        "lyric video",    "(lyrics)",
        "[lyrics]",       "(audio)",
        "[audio]",        "music video",
        "visualizer",     "visualiser",
        " ft. ",          " feat. ",
        "(feat.",         "(ft.",
        "official mv",    " m/v",
        "(live session)", "acoustic version",
    };
    for (const char *mark : kMarks)
    {
        if (lower.find(mark) != std::string::npos)
            return true;
    }
    return false;
}

bool MusicTaste::is_mix(const yt::FeedItem &item)
{
    return item.video_id.rfind("VLRD", 0) == 0 || item.title.rfind("Mix - ", 0) == 0 ||
           item.title.rfind("My Mix", 0) == 0;
}

void MusicTaste::set_account_feeds(const std::vector<yt::FeedItem> &home,
                                   const std::vector<yt::FeedItem> &history)
{
    std::vector<yt::FeedItem> mixes;
    std::vector<yt::FeedItem> picked;
    std::vector<yt::FeedItem> heard;
    std::string key;
    for (const yt::FeedItem &item : home)
    {
        if (item.short_form || item.live)
            continue;
        if (is_mix(item) && mixes.size() < 12)
        {
            yt::FeedItem mix = item;
            mixes.push_back(std::move(mix));
            key += item.video_id + ",";
        }
        else if (!item.is_playlist() && !item.is_channel() && !item.video_id.empty() &&
                 looks_like_music(item.title, item.author) && picked.size() < 20)
        {
            picked.push_back(item);
            key += item.video_id + ",";
        }
    }
    key += "|";
    for (const yt::FeedItem &item : history)
    {
        if (item.short_form || item.live || item.video_id.empty() || item.is_playlist() ||
            item.is_channel() || !looks_like_music(item.title, item.author))
            continue;
        if (heard.size() < 30)
        {
            heard.push_back(item);
            key += item.video_id + ",";
        }
    }
    if (key == account_key_)
        return;
    account_key_ = key;
    home_mixes_ = std::move(mixes);
    home_songs_ = std::move(picked);
    history_songs_ = std::move(heard);
    ++revision_;
}

std::vector<yt::FeedItem> MusicTaste::seeds(std::size_t count) const
{
    // Plays per artist among the newest 30, and each artist's newest song.
    std::map<std::string, int> plays;
    std::vector<std::string> order;
    std::map<std::string, yt::FeedItem> newest;
    const auto count_song = [&](const yt::FeedItem &item, int times)
    {
        const std::string &artist = item.author;
        if (artist.empty())
            return;
        if (newest.find(artist) == newest.end())
        {
            newest[artist] = item;
            order.push_back(artist);
        }
        plays[artist] += times;
    };
    const std::size_t window = std::min<std::size_t>(songs_.size(), 30);
    for (std::size_t i = 0; i < window; ++i)
        count_song(songs_[i].item, songs_[i].plays);
    // Songs heard on YouTube (the watch history) count once each.
    for (const yt::FeedItem &item : history_songs_)
        count_song(item, 1);
    // Most played first; a tie goes to the one heard last.
    std::stable_sort(order.begin(), order.end(), [&](const std::string &a, const std::string &b)
                     { return plays[a] > plays[b]; });
    std::vector<yt::FeedItem> out;
    for (const std::string &artist : order)
    {
        if (out.size() == count)
            break;
        out.push_back(newest[artist]);
    }
    return out;
}

std::vector<yt::FeedItem> MusicTaste::rows() const
{
    std::vector<yt::FeedItem> out;
    std::set<std::string> taken;
    const auto add = [&](const yt::FeedItem &source, const char *shelf)
    {
        if (source.video_id.empty() || !taken.insert(source.video_id).second)
            return;
        yt::FeedItem item = source;
        item.shelf = shelf;
        out.push_back(std::move(item));
    };
    // Listen again: the songs played here, then those in the watch history.
    std::size_t again = 0;
    for (const Song &song : songs_)
    {
        if (again++ == kListenAgain)
            break;
        add(song.item, "Listen again");
    }
    for (const yt::FeedItem &item : history_songs_)
    {
        if (out.size() >= kListenAgain)
            break;
        add(item, "Listen again");
    }
    for (const yt::FeedItem &item : home_mixes_)
        add(item, "Your mixes");
    for (const yt::FeedItem &item : home_songs_)
        add(item, "Picked for you");
    if (fetch_ != nullptr)
    {
        const std::lock_guard<std::mutex> lock(fetch_->mutex);
        for (const yt::FeedItem &item : fetch_->rows)
        {
            if (!item.video_id.empty() && taken.insert(item.video_id).second)
                out.push_back(item);
        }
    }
    return out;
}

std::uint64_t MusicTaste::revision() const
{
    std::uint64_t fetched = 0;
    if (fetch_ != nullptr)
    {
        const std::lock_guard<std::mutex> lock(fetch_->mutex);
        fetched = fetch_->revision;
    }
    return (revision_ << 20) + fetched;
}

bool MusicTaste::suggestions_wanted() const
{
    if (!wanted_ || (songs_.empty() && history_songs_.empty()))
        return false;
    if (fetch_ != nullptr)
    {
        const std::lock_guard<std::mutex> lock(fetch_->mutex);
        if (!fetch_->done)
            return false; // one at a time
    }
    std::string key;
    for (const yt::FeedItem &seed : seeds(kSeeds))
        key += seed.video_id + ",";
    return key != fetched_for_ || fetched_at_ < 0.0 ||
           now_seconds() - fetched_at_ > kRefetchSeconds;
}

void MusicTaste::fetch_suggestions(const std::string &access_token, const std::string &gl,
                                   const std::string &hl)
{
    wanted_ = false;
    const std::vector<yt::FeedItem> picked = seeds(kSeeds);
    fetched_for_.clear();
    for (const yt::FeedItem &seed : picked)
        fetched_for_ += seed.video_id + ",";
    fetched_at_ = now_seconds();
    auto fetch = std::make_shared<Fetch>();
    fetch->seeds = picked;
    fetch->token = access_token;
    fetch->gl = gl;
    fetch->hl = hl;
    // The rows shown so far stay until the new ones are in.
    if (fetch_ != nullptr)
    {
        const std::lock_guard<std::mutex> lock(fetch_->mutex);
        fetch->rows = fetch_->rows;
        fetch->revision = fetch_->revision;
    }
    auto *argument = new std::shared_ptr<Fetch>(fetch);
    pthread_attr_t attributes;
    pthread_t thread;
    bool created = false;
    if (pthread_attr_init(&attributes) == 0)
    {
        pthread_attr_setstacksize(&attributes, 1u << 20);
        pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
        created = pthread_create(&thread, &attributes, fetch_entry, argument) == 0;
        pthread_attr_destroy(&attributes);
    }
    if (!created)
    {
        delete argument;
        fetch->done = true;
    }
    fetch_ = std::move(fetch);
}

} // namespace hui::app
