// youtube-tv - The player screen.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The service resolves the formats and opens the demuxers on its worker;
// this screen only owns the picture: it uploads the frame the player hands
// over, draws the transport controls and mirrors their commands onto the
// player. Circle leaves (and closes the player through the app).

#include "app/player_screen.hpp"

#include "core/i18n.hpp"

#include "yt/comments.hpp"

#include "yt/chapters.hpp"

#include "platform/ps5/system.hpp"

#include "app/branding.hpp"
#include "app/feed_view.hpp"
#include "app/thumbs.hpp"
#include "yt/log.hpp"
#include "app/theme.hpp"
#include "gfx/gl_batch.hpp"
#include "gfx/video_upload.hpp"

#include <GL/glcorearb.h>

#include "yt/codec.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <utility>

namespace hui::app
{
namespace
{

// "1234567" -> "1,234,567".
std::string grouped_digits(const std::string &digits)
{
    std::string grouped;
    for (std::size_t i = 0; i < digits.size(); ++i)
    {
        if (i > 0 && (digits.size() - i) % 3 == 0)
            grouped += ',';
        grouped += digits[i];
    }
    return grouped;
}

// Days since 1970-01-01 of a civil date (Howard Hinnant's days_from_civil).
long long days_from_civil(int y, int m, int d)
{
    y -= m <= 2 ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<long long>(era) * 146097 + doe - 719468;
}

// When the video went up: "May 1, 2024 (2 years ago)" from the player's
// publish date, else the watch page's own line ("Premiered Oct 3, 2026").
std::string upload_line(const yt::VideoView &view, const std::string &card_age)
{
    int y = 0;
    int m = 0;
    int d = 0;
    if (std::sscanf(view.info.publish_date.c_str(), "%d-%d-%d", &y, &m, &d) == 3 && y > 2004 &&
        m >= 1 && m <= 12 && d >= 1 && d <= 31)
    {
        static const char *const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                              "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        char text[64];
        const std::string month = i18n::tr(kMonths[m - 1]);
        if (i18n::language() == "en")
            std::snprintf(text, sizeof(text), "%s %d, %d", month.c_str(), d, y);
        else
            std::snprintf(text, sizeof(text), "%d %s %d", d, month.c_str(), y);
        const long long now = static_cast<long long>(std::time(nullptr)) / 86400;
        const long long days = now - days_from_civil(y, m, d);
        // A week or newer: how long ago ("3 days ago"); older: the day itself
        // ("Apr 23, 2005"). A console clock that was never set says nothing.
        if (days >= 0 && days < 7 && now > 19000)
        {
            if (days == 0)
                return i18n::tr("today");
            std::string line = i18n::tr(days == 1 ? "%d day ago" : "%d days ago");
            const std::size_t at = line.find("%d");
            if (at != std::string::npos)
                line.replace(at, 2, std::to_string(days));
            return line;
        }
        return text;
    }
    if (!view.date_text.empty())
        return view.date_text;
    // Neither the player nor the watch page said: the age the card that
    // opened the video showed ("3 years ago").
    return card_age;
}

// The age at the end of a card's line ("1.2M views • 3 years ago").
std::string age_of(const std::string &detail)
{
    const std::string dot = "\xE2\x80\xA2";
    const std::size_t at = detail.rfind(dot);
    if (at == std::string::npos)
        return {};
    std::string age = detail.substr(at + dot.size());
    while (!age.empty() && age.front() == ' ')
        age.erase(age.begin());
    while (!age.empty() && age.back() == ' ')
        age.pop_back();
    // "3 years ago" has a digit; a views count alone has "views" in it.
    bool digit = false;
    for (const char c : age)
        digit = digit || (c >= '0' && c <= '9');
    return digit && age.find("view") == std::string::npos ? age : std::string();
}

// Settings > Developer > Show log on screen: the log's last lines, bottom
// left, newest last.
void draw_log_lines(ui::Canvas &canvas, const Context &context, int count)
{
    if (!context.settings.dev_log || context.fonts.mono.font == nullptr)
        return;
    std::string lines[12];
    const std::size_t got = yt::log::recent(lines, static_cast<std::size_t>(std::min(count, 12)));
    float y = 1040.0f - static_cast<float>(got) * 22.0f;
    for (std::size_t i = 0; i < got; ++i)
    {
        std::string shown = lines[i];
        if (shown.size() > 120)
            shown.resize(120);
        ui::text(canvas.list, context.fonts.mono, shown, 40.0f, y, 17.0f,
                 gfx::Color::rgb(0x9a9a9a));
        y += 22.0f;
    }
}

// "Fri Oct 16  10:34 AM", as SmartTube shows it in the player.
// "0:00", "12:05", "1:02:03" for a chapter's start.
std::string chapter_time(double seconds)
{
    const int total = static_cast<int>(seconds + 0.5);
    char text[24];
    if (total >= 3600)
        std::snprintf(text, sizeof(text), "%d:%02d:%02d", total / 3600, (total % 3600) / 60,
                      total % 60);
    else
        std::snprintf(text, sizeof(text), "%d:%02d", total / 60, total % 60);
    return text;
}

std::string clock_line(bool hours24)
{
    static const char *const kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    std::string line;
    int weekday = 0;
    int month = 0;
    int day = 0;
    if (sys::local_date(&weekday, &month, &day) && month >= 1 && month <= 12)
        line = i18n::language() == "en"
                   ? i18n::tr(kDays[weekday % 7]) + " " + i18n::tr(kMonths[month - 1]) + " " +
                         std::to_string(day) + "  "
                   : i18n::tr(kDays[weekday % 7]) + " " + std::to_string(day) + " " +
                         i18n::tr(kMonths[month - 1]) + "  ";
    int hour = 0;
    int minute = 0;
    bool twelve = true;
    if (sys::local_clock(&hour, &minute, &twelve))
    {
        char text[16];
        if (!hours24)
            std::snprintf(text, sizeof(text), "%d:%02d %s", hour % 12 == 0 ? 12 : hour % 12, minute,
                          hour < 12 ? "AM" : "PM");
        else
            std::snprintf(text, sizeof(text), "%02d:%02d", hour, minute);
        line += text;
    }
    return line;
}

const TourStep kTour[] = {
    // Playing: the controls hide on their own, the picture is clear.
    {5.0f, 0, Direction::none, "video", 0, 0, 0, 0, 0},
    // Any button brings them back with the focus on play/pause (top row).
    {0.9f, 0, Direction::up, nullptr, 0, 0, 0, 0, 0},
    {0.9f, 0, Direction::none, "controls", 0, 0, 0, 0, 0},
    // Down to the seek bar, down again to the bottom row (quality first).
    {0.6f, 0, Direction::down, nullptr, 0, 0, 0, 0, 0},
    {0.9f, 0, Direction::none, "seek", 0, 0, 0, 0, 0},
    {0.6f, 0, Direction::down, nullptr, 0, 0, 0, 0, 0},
    {0.9f, 0, Direction::none, "buttons", 0, 0, 0, 0, 0},
    {0.9f, hui::action_bit(Action::confirm), Direction::none, nullptr, 0, 0, 0, 0, 0},
    {0.9f, 0, Direction::none, "quality-menu", 0, 0, 0, 0, 0},
    {0.9f, hui::action_bit(Action::back), Direction::none, nullptr, 0, 0, 0, 0, 0},
    // Down from the bottom row: the suggestions.
    {0.9f, 0, Direction::down, nullptr, 0, 0, 0, 0, 0},
    {0.9f, 0, Direction::right, nullptr, 0, 0, 0, 0, 0},
    {1.0f, 0, Direction::none, "related", 0, 0, 0, 0, 0},
};

constexpr const char *kNoStream = "No stream for the enabled codecs";

// SponsorBlock's own category colours, so the bar reads like everywhere else.
gfx::Color segment_color(const std::string &category)
{
    if (category == "sponsor")
        return gfx::Color::rgb(0x00d400);
    if (category == "selfpromo")
        return gfx::Color::rgb(0xffff00);
    if (category == "interaction")
        return gfx::Color::rgb(0xcc00ff);
    if (category == "intro")
        return gfx::Color::rgb(0x00ffff);
    if (category == "outro")
        return gfx::Color::rgb(0x0202ed);
    if (category == "preview")
        return gfx::Color::rgb(0x008fd6);
    if (category == "music_offtopic")
        return gfx::Color::rgb(0xff9900);
    if (category == "filler")
        return gfx::Color::rgb(0x7300ff);
    if (category == "poi_highlight")
        return gfx::Color::rgb(0xff1684);
    return gfx::Color::rgb(0xaaaaaa);
}

} // namespace

PlayerScreen::PlayerScreen(Context &context) : context_(context)
{
    related_.style.theme = card_theme();
    related_.style.card.art_aspect = 16.0f / 9.0f;
    related_.style.card.text = ui::CardText::below;
    related_.style.card.title_size = 21.0f;
    related_.style.card.subtitle_size = 18.0f;
    related_.style.card.badge_corner = ui::CardCorner::bottom_right;
    related_.style.card.radius = 12.0f;
    related_.style.card.info_box = true;
    related_.style.card.ring = false;
    related_.style.card.info_color = gfx::Color::rgb(0x1f1f1f);
    related_.style.card.info_focus = gfx::Color::rgb(0xe3e3e3);
    related_.style.card.info_focus_text = gfx::Color::rgb(0x4a4a4a);
    related_.style.item_width = 330.0f;
    related_.style.counter = false;
    related_.title = "Recommended";
    related_.set_bounds({96.0f, 1080.0f, 1728.0f, 370.0f});
    chapters_row_.style = related_.style;
    chapters_row_.style.item_width = 240.0f;
    chapters_row_.style.card.title_lines = 1;
    chapters_row_.style.card.title_size = 19.0f;
    chapters_row_.style.card.subtitle_size = 16.0f;
    chapters_row_.style.title_size = 26.0f;
    chapters_row_.title = "Chapters";
    chapters_row_.set_bounds({96.0f, 1080.0f, 1728.0f, 250.0f});
    related_.set_active(false);
}

PlayerScreen::~PlayerScreen()
{
    drop_texture();
}

void PlayerScreen::drop_texture()
{
    // The uploader owns the textures; this frees them all.
    uploader_.release();
    context_.batch.set_video_source(0, 0, 0); // its buffer textures are gone
    texture_ = 0;
    texture_width_ = 0;
    texture_height_ = 0;
    last_pts_ = -1.0;
}

void PlayerScreen::enter()
{
    login_retry_sent_ = false;
    ended_ = false;
    in_related_ = false;
    in_chapters_ = false;
    related_.set_active(false);
    chrome_.set_lifted(false);
    chrome_.show();
    if (!context_.active_video.empty() && context_.active_video != playing_id_)
        request_video(context_.active_video);
}

void PlayerScreen::leave()
{
    live_chat_.stop();
    if (player_ != nullptr)
    {
        context_.service.report_watch_progress(player_->clock_s());
        const std::string id = playing_id_.empty() ? requested_id_ : playing_id_;
        if (!id.empty())
            context_.resume.remember(id, player_->clock_s(), player_->duration_s());
    }
    context_.remote.state = -1;
    context_.remote.video.clear();
    reset_sponsorblock();
    player_.reset();
    drop_texture();
    playing_id_.clear();
    requested_id_.clear();
    related_items_.clear();
}

yt::CodecChoice PlayerScreen::codec_choice() const
{
    yt::CodecChoice choice;
    choice.avc = context_.settings.codec_avc;
    choice.vp9 = context_.settings.codec_vp9;
    choice.av1 = context_.settings.codec_av1;
    choice.max_height = context_.settings.max_height;
    choice.decode = context_.settings.decode_mode;
    if (context_.settings.prefer_avc && choice.avc)
    {
        // Settings > Player > Prefer AVC: VP9 and AV1 only when AVC is off.
        choice.vp9 = false;
        choice.av1 = false;
    }
    if (quality_override_ > 0)
    {
        choice.max_height = quality_override_;
        choice.exact_height = quality_override_;
    }
    else if (context_.settings.remember_quality && context_.settings.picked_quality > 0)
        // A quality picked in an earlier video (or session) caps the next.
        choice.max_height = context_.settings.picked_quality;
    choice.exact_itag = itag_override_;
    choice.audio_track = audio_track_;
    choice.audio_only = context_.settings.audio_only;
    return choice;
}

void PlayerScreen::request_video(const std::string &video_id)
{
    if (player_ != nullptr)
        context_.service.report_watch_progress(player_->clock_s());
    history_reported_s_ = 0.0;
    const std::string current = playing_id_.empty() ? requested_id_ : playing_id_;
    if (player_ != nullptr && !current.empty())
        context_.resume.remember(current, player_->clock_s(), player_->duration_s());
    if (video_id != current)
    {
        // Continue where this video was left last time (0: from the start).
        const double saved = context_.settings.resume ? context_.resume.position(video_id) : 0.0;
        resume_s_ = saved > 0.0 ? saved : -1.0;
        // Settings > Player > Remember speed off: each video starts at the
        // default speed.
        if (!context_.settings.remember_speed)
            speed_ = context_.settings.speed();
        skipped_ends_.clear();
        audio_track_.clear(); // a track id belongs to one video
        itag_override_ = 0;   // ... and so does a format (its height carries on)
    }
    // The phone asked for this video from a point (Cast from the phone).
    Remote &remote = context_.remote;
    if (remote.start_s >= 0.0 && remote.start_video == video_id)
        resume_s_ = remote.start_s > 1.0 ? remote.start_s : -1.0;
    remote.start_s = -1.0;
    remote.start_video.clear();
    requested_id_ = video_id;
    // The card's own age, for when the watch page carries no date: whichever
    // feed shows this video (before the related row is replaced).
    card_age_.clear();
    for (const yt::FeedKind kind :
         {yt::FeedKind::related, yt::FeedKind::home, yt::FeedKind::subscriptions,
          yt::FeedKind::search, yt::FeedKind::channel, yt::FeedKind::topic, yt::FeedKind::history})
    {
        const yt::FeedView feed = kind == yt::FeedKind::search ? context_.service.search_feed()
                                                               : context_.service.feed(kind);
        for (const yt::FeedItem &item : feed.items)
        {
            if (item.video_id == video_id && card_age_.empty())
                card_age_ = age_of(item.detail);
        }
        if (!card_age_.empty())
            break;
    }
    yt::log::line("player: %s card age '%s'", video_id.c_str(), card_age_.c_str());
    // Keep the app's notion of the open video in step, so the divergence check
    // in update() only fires on a video genuinely handed in from outside.
    context_.active_video = video_id;
    consumed_player_ = false;
    ended_ = false;
    reset_sponsorblock();
    player_.reset();
    drop_texture();
    context_.service.request_video(video_id, codec_choice());
}

void PlayerScreen::reset_sponsorblock()
{
    sponsor_.clear();
    sponsor_video_.clear();
    sponsor_here_.clear();
    sponsor_pill_ = false;
    sponsor_highlight_offer_.reset();
    sponsor_revision_ = sponsor_.revision();
    chrome_.set_ranges({});
}

void PlayerScreen::update_sponsorblock(const InputFrame &input, ui::Feedback &feedback)
{
    namespace sb = yt::sponsorblock;
    const Settings &settings = context_.settings;
    const yt::VideoView &view = video_view();
    // SponsorBlock off, or this channel excluded from it (video menu).
    const bool excluded = !view.info.channel_id.empty() &&
                          std::find(context_.sb_excluded.begin(), context_.sb_excluded.end(),
                                    view.info.channel_id) != context_.sb_excluded.end();
    if (!settings.sb_enabled || excluded || player_ == nullptr || playing_id_.empty())
    {
        if (!sponsor_video_.empty())
            reset_sponsorblock();
        return;
    }
    // SmartTube's per-category settings; a change reloads the list.
    sb::Options options;
    for (int i = 0; i < sb::kCategoryCount && i < Settings::kSbCategories; ++i)
        options.action[i] = static_cast<sb::Action>(std::clamp(settings.sb_act[i], 0, 4));
    options.min_skip_ms = static_cast<long>(settings.sb_min_seconds) * 1000;
    options.skip_once = settings.sb_once;
    options.alt_server = settings.sb_alt_server;
    if (sponsor_video_ != playing_id_ || !(sponsor_options_ == options))
    {
        reset_sponsorblock();
        sponsor_video_ = playing_id_;
        sponsor_options_ = options;
        sponsor_.load(playing_id_, options);
    }

    const double position = player_->clock_s();
    const double duration = player_->duration_s();
    const bool playing = !player_->paused() && !ended_ && player_->buffered_s() > 0.0;
    const sb::Decision decision = sponsor_.poll(position, duration, playing);

    // A new segment list: paint it onto the seek bar (Color markers), say
    // what a whole video is labelled, and remember the highlight.
    if (sponsor_.revision() != sponsor_revision_ || sponsor_markers_ != settings.sb_markers)
    {
        sponsor_revision_ = sponsor_.revision();
        sponsor_markers_ = settings.sb_markers;
        std::vector<ui::MediaRange> ranges;
        for (const sb::Segment &segment : sponsor_.segments())
        {
            if (segment.action == "full" || !settings.sb_markers)
                continue;
            ui::MediaRange range;
            range.start = static_cast<float>(segment.start_s);
            // A highlight is a point: a short mark.
            range.end = segment.action == "poi"
                            ? static_cast<float>(segment.start_s) +
                                  std::max(1.0f, static_cast<float>(duration) * 0.004f)
                            : static_cast<float>(segment.end_s);
            range.color = segment_color(segment.category);
            ranges.push_back(range);
        }
        chrome_.set_ranges(std::move(ranges));
        yt::log::line("sponsorblock: %zu segments on the bar (%s)", sponsor_.segments().size(),
                      sponsor_.status().c_str());
        // Every segment with what Settings make of it, so a missed skip in
        // yt.log can be matched to its category and setting.
        sponsor_missed_.clear();
        for (const sb::Segment &segment : sponsor_.segments())
        {
            const int act = segment.index >= 0 && segment.index < Settings::kSbCategories
                                ? settings.sb_act[segment.index]
                                : -1;
            yt::log::line("sponsorblock:   %s (%s) %.1f-%.1f s, setting %d",
                          segment.category.c_str(), segment.action.c_str(), segment.start_s,
                          segment.end_s, act);
        }
        const std::string label = sponsor_.whole_video_label();
        if (!label.empty() && settings.sb_act[9] != 0 && sponsor_notice_for_ != playing_id_)
        {
            sponsor_notice_for_ = playing_id_;
            context_.toasts.push(ui::StatusKind::info, "This video: " + label, "SponsorBlock",
                                 4.0f);
        }
    }

    // "Don't skip segments again" is the tracker's; the one-shot list here
    // keeps a skipped segment from being skipped on every poll after a seek.
    const bool skipped_before =
        settings.sb_once && std::any_of(skipped_ends_.begin(), skipped_ends_.end(), [&](double end)
                                        { return std::abs(end - decision.target_s) < 0.5; });
    if (decision.kind == sb::Kind::skip && !skipped_before)
    {
        skipped_ends_.push_back(decision.target_s);
        player_->seek(decision.target_s);
        if (!decision.silent)
            context_.toasts.push(ui::StatusKind::info, "Skipped " + decision.label, "SponsorBlock",
                                 2.5f);
        if (settings.sb_stats)
            sb::report_viewed(decision.uuid, settings.sb_alt_server);
        yt::log::line("sponsorblock: skipped %s to %.1f s", decision.label.c_str(),
                      decision.target_s);
    }

    // A segment set to skip that the playhead is well inside, with no skip:
    // logged once each, with what the skip rules saw (diagnosis of reports
    // that sponsors and endcards play through).
    for (std::size_t i = 0; i < sponsor_.segments().size(); ++i)
    {
        const sb::Segment &segment = sponsor_.segments()[i];
        if (segment.action != "skip" || segment.index < 0 ||
            segment.index >= Settings::kSbCategories)
            continue;
        const int act = settings.sb_act[segment.index];
        if ((act != 1 && act != 2) || position < segment.start_s + 2.5 ||
            position > segment.end_s - 1.0)
            continue;
        if (std::find(sponsor_missed_.begin(), sponsor_missed_.end(), i) != sponsor_missed_.end())
            continue;
        sponsor_missed_.push_back(i);
        yt::log::line("sponsorblock: inside %s %.1f-%.1f at %.1f s without a skip (playing=%d "
                      "paused=%d ended=%d buffered=%.1f duration=%.1f)",
                      segment.category.c_str(), segment.start_s, segment.end_s, position,
                      playing ? 1 : 0, player_->paused() ? 1 : 0, ended_ ? 1 : 0,
                      player_->buffered_s(), duration);
    }

    // The segment under the playhead, for the Triangle hint; without one, a
    // highlight still ahead (Settings: Highlight > Offer jump).
    sponsor_here_.clear();
    sponsor_highlight_ = -1.0;
    sponsor_pill_ = false;
    for (const sb::Segment &segment : sponsor_.segments())
    {
        if (segment.action == "poi" || segment.action == "full")
            continue;
        if (segment.index >= 0 && segment.index < Settings::kSbCategories &&
            settings.sb_act[segment.index] == 0)
            continue;
        if (position >= segment.start_s && position < segment.end_s - 0.5)
        {
            sponsor_here_ = segment.label;
            sponsor_pill_ = true;
            break;
        }
    }
    const double highlight = sponsor_.highlight_s();
    if (sponsor_here_.empty() && settings.sb_act[8] != 0 && highlight > position + 2.0)
    {
        sponsor_highlight_ = highlight;
        sponsor_here_ = "to highlight";
        // The highlight may be minutes away: the pill shows for a while and
        // then steps aside (issue #36). The jump itself stays on Triangle and
        // on the controls' Skip button until the highlight is reached.
        sponsor_pill_ = sponsor_highlight_offer_.update(position, highlight);
    }
    else
        sponsor_highlight_offer_.reset();

    if (input.is_pressed(Action::north) && !sponsor_here_.empty())
        skip_segment_now(feedback);
}

void PlayerScreen::skip_segment_now(ui::Feedback &feedback)
{
    if (player_ == nullptr)
        return;
    if (sponsor_highlight_ > 0.0)
    {
        // Triangle before the highlight: jump to the best part.
        player_->seek(sponsor_highlight_);
        context_.toasts.push(ui::StatusKind::info, "Jumped to the highlight", "SponsorBlock", 2.0f);
        sponsor_highlight_ = -1.0;
        sponsor_here_.clear();
        return;
    }
    const yt::sponsorblock::Decision manual =
        sponsor_.skip_now(player_->clock_s(), player_->duration_s());
    if (manual.kind == yt::sponsorblock::Kind::skip)
    {
        player_->seek(manual.target_s);
        context_.toasts.push(ui::StatusKind::info, "Skipped " + manual.label, "SponsorBlock", 2.5f);
        feedback.rumble(0.2f, 0.02f);
        sponsor_here_.clear();
    }
}

void PlayerScreen::update(const InputFrame &input, float dt, ui::Feedback &feedback)
{
    clock_ += dt;
    check_buffer_support();
    const Settings &settings = context_.settings;
    // Settings > Player > Video speed: a new default applies at once.
    if (settings.speed_index != applied_speed_index_)
    {
        applied_speed_index_ = settings.speed_index;
        speed_ = settings.speed();
        if (player_ != nullptr)
            player_->set_speed(speed_);
    }
    {
        PlayerChrome::Options options;
        options.seek_step = static_cast<double>(settings.seek_seconds);
        options.hide_after = static_cast<float>(settings.ui_hide_seconds);
        options.clock = settings.show_clock;
        options.remaining = settings.show_remaining;
        options.quality = settings.show_quality;
        options.tooltips = settings.show_tooltips;
        options.ok_behavior = settings.ok_behavior;
        options.hidden_buttons = settings.hidden_buttons;
        chrome_.set_options(options);
    }

    // Adopt the player the worker opened.
    if (!consumed_player_)
    {
        std::unique_ptr<yt::Player> fresh = context_.service.take_player();
        if (fresh != nullptr)
        {
            player_ = std::move(fresh);
            playing_id_ = requested_id_;
            consumed_player_ = true;
            ended_ = false;
            // The kept stats lines name the previous video's format.
            stats_.invalidate();
            yt::log::line("player: date: publish '%s' page '%s' card '%s'",
                          video_view().info.publish_date.c_str(), video_view().date_text.c_str(),
                          card_age_.c_str());
            // Videos under 5 minutes start over unless the setting keeps them.
            const double length = video_view().info.length_s;
            if (resume_s_ > 0.0 && (resume_exact_ || context_.settings.resume_short ||
                                    length <= 0.0 || length >= 300.0))
                player_->seek(resume_s_);
            resume_s_ = -1.0;
            resume_exact_ = false;
            // Settings > Player > Speed per channel: this channel's speed,
            // else the default again after another channel's.
            if (context_.settings.channel_speed)
            {
                const double kept = context_.resume.channel_speed(video_view().info.channel_id);
                if (kept > 0.0)
                {
                    speed_ = kept;
                    channel_speed_on_ = true;
                }
                else if (channel_speed_on_)
                {
                    speed_ = context_.settings.speed();
                    channel_speed_on_ = false;
                }
            }
            if (speed_ != 1.0)
                player_->set_speed(speed_);
        }
    }

    const yt::VideoView &view = video_view();
    waiting_s_ = player_ == nullptr && view.state == yt::Load::loading ? waiting_s_ + dt : 0.0f;

    // A new video handed to an already open player must start: the app only
    // moved active_video, so kick the service when the target diverges.
    if (!context_.active_video.empty() && context_.active_video != requested_id_ &&
        view.state != yt::Load::loading)
    {
        request_video(context_.active_video);
        return;
    }

    update_remote();
    update_extras(dt);
    refresh_stats(dt);

    if (view.revision != video_revision_)
    {
        video_revision_ = view.revision;
        yt::log::line("player: state=%d stage=%s error=%s", static_cast<int>(view.state),
                      view.stage.c_str(), view.error.c_str());
    }
    if (view.state == yt::Load::failed && player_ == nullptr)
    {
        if (view.error == "login_required")
        {
            // A signed-out refusal is the one failure the user can fix: X goes
            // to the sign-in screen, and the video starts by itself after it.
            if (input.is_pressed(Action::confirm))
                context_.nav.start_login = true;
            else if (context_.service.signed_in() && !login_retry_sent_)
            {
                // The account arrived while this screen was up: try once more.
                const std::string id = playing_id_.empty() ? context_.active_video : playing_id_;
                if (!id.empty())
                {
                    login_retry_sent_ = true;
                    request_video(id);
                }
            }
        }
        if (input.is_pressed(Action::back))
            context_.nav.leave_player = true;
        return;
    }

    if (player_ != nullptr)
    {
        const auto update_start = std::chrono::steady_clock::now();
        player_->update();
        const long long update_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                        std::chrono::steady_clock::now() - update_start)
                                        .count();
        update_us_ += update_us;
        update_max_us_ = std::max(update_max_us_, update_us);
        ++update_count_;
        const yt::VideoFrameView frame = player_->poll_frame();
        if (frame.fresh && frame.rgba != nullptr && frame.width > 0 && frame.height > 0 &&
            frame.nv12)
        {
            // GPU conversion: the decoder's planes as they are, into a
            // buffer texture the video program converts while drawing.
            const auto upload_start = std::chrono::steady_clock::now();
            const std::uint32_t uploaded = uploader_.upload_nv12(frame.rgba, frame.bytes);
            if (uploaded == gfx::kVideoBufferHandle)
            {
                texture_ = uploaded;
                context_.batch.set_video_source(uploader_.buffer_texture(), frame.width,
                                                frame.height, true);
                texture_width_ = frame.width;
                texture_height_ = frame.height;
                last_pts_ = frame.pts;
            }
            else if (!nv12_refused_logged_)
            {
                nv12_refused_logged_ = true;
                yt::log::line("upload: NV12 %dx%d (%zu bytes) does not fit a buffer texture",
                              frame.width, frame.height, frame.bytes);
            }
            upload_us_ += std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - upload_start)
                              .count();
            ++upload_count_;
            const auto now = std::chrono::steady_clock::now();
            if (now - last_upload_log_ >= std::chrono::seconds(10))
            {
                last_upload_log_ = now;
                yt::log::line(
                    "ffmpeg: texture upload (NV12 buffer) %dx%d (%d in the last 10 seconds, "
                    "%.1f ms avg); player update %.1f ms avg, %.1f ms max over %d frames",
                    frame.width, frame.height, upload_count_,
                    upload_count_ > 0 ? static_cast<double>(upload_us_) / 1000.0 / upload_count_
                                      : 0.0,
                    update_count_ > 0 ? static_cast<double>(update_us_) / 1000.0 / update_count_
                                      : 0.0,
                    static_cast<double>(update_max_us_) / 1000.0, update_count_);
                upload_us_ = 0;
                upload_count_ = 0;
                update_us_ = 0;
                update_max_us_ = 0;
                update_count_ = 0;
            }
        }
        else if (frame.fresh && frame.rgba != nullptr && frame.width > 0 && frame.height > 0)
        {
            const auto upload_start = std::chrono::steady_clock::now();
            uploader_.set_method(static_cast<gfx::UploadMethod>(context_.settings.dev_upload));
            check_buffer_support();
            texture_ = uploader_.upload(frame.width, frame.height, frame.rgba);
            if (texture_ == gfx::kVideoBufferHandle && !buffer_verified_)
            {
                // Once: the middle pixel read back through the video
                // program. A GL that gets it wrong keeps 2D textures.
                buffer_verified_ = true;
                const int index = (frame.height / 2) * frame.width + frame.width / 2;
                if (!context_.batch.verify_video_buffer(uploader_.buffer_texture(), index,
                                                        frame.rgba +
                                                            static_cast<std::size_t>(index) * 4u))
                {
                    yt::log::line("upload: buffer texture check failed, using 2D textures");
                    uploader_.set_buffer_support(false, 0);
                    context_.video_buffers_ok = false;
                    texture_ = uploader_.upload(frame.width, frame.height, frame.rgba);
                }
            }
            if (texture_ == gfx::kVideoBufferHandle)
                context_.batch.set_video_source(uploader_.buffer_texture(), frame.width,
                                                frame.height);
            if (!upload_report_logged_ && !uploader_.benchmark_report().empty())
            {
                upload_report_logged_ = true;
                const std::string &report = uploader_.benchmark_report();
                std::size_t start = 0;
                while (start < report.size())
                {
                    std::size_t end = report.find('\n', start);
                    if (end == std::string::npos)
                        end = report.size();
                    yt::log::line("upload: %s", report.substr(start, end - start).c_str());
                    start = end + 1;
                }
            }
            upload_us_ += std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - upload_start)
                              .count();
            ++upload_count_;
            texture_width_ = frame.width;
            texture_height_ = frame.height;
            last_pts_ = frame.pts;
            // The upload reads width*height*4 bytes out of the player's pool
            // slot. The first one is logged at once and afterwards one line every
            // 10 seconds at most, so yt.log's last lines name this step when the
            // run dies around it without logging every frame.
            const auto now = std::chrono::steady_clock::now();
            if (now - last_upload_log_ >= std::chrono::seconds(10))
            {
                last_upload_log_ = now;
                // Where the frame thread's time goes: the player's own work
                // (read, decode, convert) and the texture upload.
                yt::log::line(
                    "ffmpeg: texture upload (%s) %dx%dx4 (%d in the last 10 seconds, %.1f ms avg); "
                    "player update %.1f ms avg, %.1f ms max over %d frames",
                    gfx::upload_method_name(uploader_.active_method()), frame.width, frame.height,
                    upload_count_,
                    upload_count_ > 0 ? static_cast<double>(upload_us_) / 1000.0 / upload_count_
                                      : 0.0,
                    update_count_ > 0 ? static_cast<double>(update_us_) / 1000.0 / update_count_
                                      : 0.0,
                    static_cast<double>(update_max_us_) / 1000.0, update_count_);
                upload_us_ = 0;
                upload_count_ = 0;
                update_us_ = 0;
                update_max_us_ = 0;
                update_count_ = 0;
            }
        }
        ended_ = player_->ended();
    }

    // A playlist or a channel row plays in order: more of its videos as the
    // end comes near (a playlist arrives a page at a time).
    follow_section();

    // The row under the controls: the playlist or channel row the video was
    // opened from (autoplay goes through it), else YouTube's suggestions.
    const bool from_section = context_.section_ordered && !context_.section.empty();
    // YouTube's suggestions, kept apart: autoplay goes on with them past the
    // end of a Home row whose videos the row under the player shows.
    if (const std::uint64_t suggested = context_.service.revision(yt::FeedKind::related);
        suggested != suggestion_revision_)
    {
        suggestion_revision_ = suggested;
        suggestion_items_ = context_.service.feed(yt::FeedKind::related).items;
    }
    const std::uint64_t related_revision = from_section
                                               ? (context_.section_revision | (1ull << 63))
                                               : context_.service.revision(yt::FeedKind::related);
    if (related_revision != related_revision_)
    {
        related_revision_ = related_revision;
        if (from_section)
        {
            related_items_.clear();
            for (const yt::FeedItem &item : context_.section)
                if (item.video_id.size() == 11)
                    related_items_.push_back(item);
            related_.title =
                context_.section_title.empty() ? std::string("Up next") : context_.section_title;
        }
        else
        {
            related_items_ = context_.service.feed(yt::FeedKind::related).items;
            related_.title = "Recommended";
        }
        std::vector<ui::CardItem> cards;
        cards.reserve(related_items_.size());
        for (const yt::FeedItem &item : related_items_)
        {
            ui::CardItem card;
            card.verbatim = true;
            card.title = item.title.empty() ? item.video_id : item.title;
            // The channel, then the views and how long ago it went up.
            card.subtitle = item.author;
            if (!item.detail.empty())
                card.subtitle += (card.subtitle.empty() ? "" : " \xE2\x80\xA2 ") + item.detail;
            card.texture = context_.thumbs.texture(card_thumbnail(item));
            card.image_aspect = 16.0f / 9.0f;
            if (item.live)
                card.badge = "LIVE";
            else
                card.badge = item.length_s > 0.0 ? format_duration(item.length_s) : item.badge;
            cards.push_back(std::move(card));
        }
        related_.set_items(std::move(cards));
    }

    // Watch history: the span watched, first after 10 s, then every 30 s.
    if (player_ != nullptr && !player_->paused() &&
        player_->clock_s() >= history_reported_s_ + (history_reported_s_ <= 0.0 ? 10.0 : 30.0))
    {
        history_reported_s_ = player_->clock_s();
        context_.service.report_watch_progress(history_reported_s_);
    }

    // Suggestion thumbnails that arrived after the row was filled, and
    // DeArrow's titles and thumbnails (Settings > SponsorBlock).
    for (int index = 0; index < static_cast<int>(related_.items().size()) &&
                        index < static_cast<int>(related_items_.size());
         ++index)
    {
        const yt::FeedItem &item = related_items_[static_cast<std::size_t>(index)];
        ui::CardItem &card = related_.item(index);
        const CardBrand brand = card_brand(item.video_id, context_.settings);
        if (!brand.title.empty() && card.title != brand.title)
            card.title = brand.title;
        if (!brand.thumbnail_url.empty())
        {
            const std::uint32_t branded = context_.thumbs.texture(brand.thumbnail_url);
            if (branded != 0)
            {
                card.texture = branded;
                continue;
            }
        }
        if (card.texture == 0)
            card.texture = context_.thumbs.texture(card_thumbnail(item));
    }

    // Transport.
    if (player_ != nullptr)
    {
        chrome_.set_times(player_->clock_s(), player_->duration_s(),
                          player_->clock_s() + player_->buffered_s());
        chrome_.set_live(video_view().info.live_now);
        chrome_.set_playing(!player_->paused() && !ended_);
    }
    // Shuffle picks once per video (and again when the section arrives).
    if (settings.playback_mode == 4)
    {
        const std::string current = playing_id_.empty() ? requested_id_ : playing_id_;
        if (shuffle_for_ != current || shuffle_pick_.empty())
            choose_shuffle();
    }
    chrome_.set_mode(settings.playback_mode);
    chrome_.set_stats_on(settings.dev_stats);
    chrome_.set_audio_only(settings.audio_only);
    chrome_.set_has_next(next_suggestion() != nullptr);
    {
        // The line under the title: channel, views and when it went up
        // first, so a long line loses the extras at its end, not the date.
        std::string meta = view.info.author;
        if (!view.info.view_count.empty())
            meta += (meta.empty() ? "" : "  \xE2\x80\xA2  ") +
                    grouped_digits(view.info.view_count) + i18n::tr(" views");
        if (const std::string uploaded = upload_line(view, card_age_); !uploaded.empty())
            meta += (meta.empty() ? "" : "  \xE2\x80\xA2  ") + uploaded;
        if (!view.subscribers.empty())
            meta += (meta.empty() ? "" : "  \xE2\x80\xA2  ") + view.subscribers;
        // Return YouTube Dislike's counts.
        if (view.likes >= 0 && view.dislikes >= 0)
            meta += (meta.empty() ? "" : "  \xE2\x80\xA2  ") + yt::compact_count(view.likes) +
                    i18n::tr(" likes / ") + yt::compact_count(view.dislikes) +
                    i18n::tr(" dislikes");
        // The chapter playing, after the channel and views.
        if (player_ != nullptr && !chapters_.empty())
        {
            const int at = yt::chapter_at(chapters_, player_->clock_s());
            if (at >= 0)
                meta += (meta.empty() ? "" : "  \xE2\x80\xA2  ") +
                        chapters_[static_cast<std::size_t>(at)].title;
        }
        const CardBrand brand = card_brand(playing_id_, context_.settings);
        const std::string &title = !brand.title.empty() ? brand.title : view.info.title;
        // The title and the channel are the video's own words.
        chrome_.set_info(i18n::kVerbatim + (title.empty() ? playing_id_ : title),
                         meta.empty() ? meta : i18n::kVerbatim + meta,
                         player_ != nullptr ? player_->quality_label() : std::string());
        chrome_.set_clock(clock_line(context_.settings.time_24h));
    }

    // Settings > Player > Live chat: the chat of a stream on the air.
    {
        const bool wanted = context_.settings.live_chat && view.info.live_now &&
                            !playing_id_.empty() && view.info.video_id == playing_id_;
        if (wanted && live_chat_.video_id() != playing_id_)
            live_chat_.start(playing_id_);
        else if (!wanted && !live_chat_.video_id().empty())
            live_chat_.stop();
    }

    // Chapters: the watch page's, else the description's timestamps.
    if (view.revision != chapters_revision_ || playing_id_ != chapters_for_)
    {
        chapters_revision_ = view.revision;
        chapters_for_ = playing_id_;
        chapters_ =
            !view.chapters.empty() ? view.chapters : yt::parse_chapters(view.info.description);
        chrome_.set_chapters(chapters_);
    }
    if (chrome_.take_seek() && player_ != nullptr)
        player_->seek(chrome_.seek_target());
    // Seek preview: the storyboard frame the bar points at.
    if (storyboard_for_ != playing_id_ && !view.info.storyboard_spec.empty())
    {
        storyboard_for_ = playing_id_;
        const double length = view.info.length_s > 0.0
                                  ? view.info.length_s
                                  : (player_ != nullptr ? player_->duration_s() : 0.0);
        if (!storyboard_.parse(view.info.storyboard_spec, length))
            yt::log::line("storyboard: unreadable spec");
    }
    if (chrome_.previewing() && storyboard_for_ == playing_id_ && !storyboard_.empty())
    {
        const yt::StoryboardFrame frame = storyboard_.frame_at(chrome_.preview_time());
        chrome_.set_preview(
            context_.thumbs.texture(frame.url), {frame.u, frame.v, frame.w, frame.h},
            frame.height > 0 ? static_cast<float>(frame.width) / static_cast<float>(frame.height)
                             : 16.0f / 9.0f);
    }
    else
        chrome_.set_preview(0, {0.0f, 0.0f, 1.0f, 1.0f}, 16.0f / 9.0f);

    update_sponsorblock(input, feedback);
    chrome_.set_segment(sponsor_here_);
    {
        static const char *const kSpeedLabels[] = {"0.25x", "0.5x", "0.75x", "1x",
                                                   "1.25x", "1.5x", "1.75x", "2x"};
        static const double kSpeeds[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0};
        std::string speed = "1x";
        for (std::size_t i = 0; i < 8; ++i)
        {
            if (std::abs(kSpeeds[i] - speed_) < 0.01)
                speed = kSpeedLabels[i];
        }
        std::string quality = player_ != nullptr ? player_->quality_label() : std::string();
        quality = quality.substr(0, quality.find(' '));
        chrome_.set_badges(!caption_language_.empty() && !caption_url_.empty(), speed, quality,
                           yt::audio_tracks(view.info.formats).size() > 1);
    }
    chrome_.set_has_channel(!view.info.channel_id.empty());
    chrome_.set_channel_avatar(
        view.channel_avatar.empty() ? 0u : context_.thumbs.texture(view.channel_avatar));
    chrome_.set_account(context_.service.signed_in() && view.state == yt::Load::ready,
                        view.like_status == "LIKE", view.like_status == "DISLIKE", view.subscribed);
    // Say once whether YouTube took the video into the account's history.
    if (!view.history_status.empty() && history_toast_for_ != view.info.video_id)
    {
        history_toast_for_ = view.info.video_id;
        // Only a failure is worth a word now that history works.
        if (view.history_status != "ok")
            context_.toasts.push(ui::StatusKind::warning, "Not added to YouTube history",
                                 view.history_status, 4.0f);
    }
    update_captions();

    // A transport key, so unlike X it does not depend on which button the
    // controls have highlighted, or on the controls being up at all.
    if (input.is_pressed(Action::play_pause) && player_ != nullptr)
    {
        if (ended_)
            player_->seek(0.0);
        player_->set_paused(ended_ ? false : !player_->paused());
        chrome_.show();
        feedback.play(audio::Cue::select);
    }

    update_volume(input, dt, feedback);

    bool back_used = false;
    // Shorts: a tall video with the controls away is a vertical feed, Down
    // the next Short and Up the one before (the controls come with X or
    // Left/Right).
    bool swiped = false;
    if (!in_related_ && shorts_view() && !chrome_.shown() &&
        (input.nav == Direction::up || input.nav == Direction::down))
    {
        swiped = true;
        yt::FeedItem short_item;
        if (input.nav == Direction::down && next_short(&short_item))
        {
            feedback.play(audio::Cue::focus);
            yt::log::line("player: next Short -> %s", short_item.video_id.c_str());
            if (!playing_id_.empty())
                played_.push_back(playing_id_);
            request_video(short_item.video_id);
            chrome_.hide();
            shorts_swipe_s_ = clock_;
            shorts_swipe_down_ = true;
            return;
        }
        if (input.nav == Direction::up && !played_.empty())
        {
            feedback.play(audio::Cue::focus);
            const std::string previous = played_.back();
            played_.pop_back();
            yt::log::line("player: previous Short -> %s", previous.c_str());
            request_video(previous);
            chrome_.hide();
            shorts_swipe_s_ = clock_;
            shorts_swipe_down_ = false;
            return;
        }
        feedback.play(audio::Cue::error);
    }
    if (!in_related_ && !swiped)
    {
        const PlayerChrome::Command command = chrome_.handle(input, feedback, &back_used);
        switch (command)
        {
        case PlayerChrome::Command::toggle_pause:
            if (player_ != nullptr)
            {
                if (ended_)
                    player_->seek(0.0);
                player_->set_paused(ended_ ? false : !player_->paused());
            }
            break;
        case PlayerChrome::Command::seek:
            if (player_ != nullptr)
                player_->seek(chrome_.seek_target());
            break;
        case PlayerChrome::Command::restart:
            if (player_ != nullptr)
                player_->seek(0.0);
            break;
        case PlayerChrome::Command::next:
            play_next();
            break;
        case PlayerChrome::Command::skip_segment:
            skip_segment_now(feedback);
            break;
        case PlayerChrome::Command::suggestions:
            // Down from the controls: the chapters first, then the
            // suggestions.
            if (!chapters_.empty() || (!related_items_.empty() && settings.suggestions))
            {
                in_related_ = true;
                in_chapters_ = !chapters_.empty();
                if (in_chapters_ && player_ != nullptr)
                    chapters_row_.set_focus(
                        std::max(0, yt::chapter_at(chapters_, player_->clock_s())));
                chrome_.set_lifted(true);
                feedback.play(audio::Cue::tab);
            }
            else
                feedback.play(audio::Cue::error);
            break;
        case PlayerChrome::Command::open_captions:
        case PlayerChrome::Command::open_speed:
        case PlayerChrome::Command::open_quality:
        case PlayerChrome::Command::open_audio:
        case PlayerChrome::Command::open_info:
        case PlayerChrome::Command::open_chapters:
        case PlayerChrome::Command::open_comments:
        case PlayerChrome::Command::open_sleep:
        case PlayerChrome::Command::open_dim:
            open_menu(command);
            break;
        case PlayerChrome::Command::toggle_stats:
            context_.settings.dev_stats = !context_.settings.dev_stats;
            context_.settings_changed = true;
            break;
        case PlayerChrome::Command::toggle_audio_only:
            context_.settings.audio_only = !context_.settings.audio_only;
            context_.settings_changed = true;
            context_.toasts.push(
                ui::StatusKind::info, context_.settings.audio_only ? "Audio only" : "Video back on",
                context_.settings.audio_only ? "The smallest picture is fetched to save the network"
                                             : "The picture returns at your quality",
                3.0f);
            reopen();
            break;
        case PlayerChrome::Command::lock_controls:
            // The app swallows the controller from here (App::gate_input).
            context_.controls_locked = true;
            chrome_.hide();
            context_.toasts.push(ui::StatusKind::info, "Controls locked",
                                 "Hold Circle for 2 seconds to unlock", 4.0f);
            break;
        case PlayerChrome::Command::cycle_mode:
        {
            // SmartTube's playback mode button: next, shuffle, repeat,
            // pause, close, and round again. It is the setting itself.
            static const int kOrder[] = {0, 4, 1, 2, 3};
            static const char *const kNames[] = {"Play next", "Repeat the video",
                                                 "Pause at the end", "Close at the end", "Shuffle"};
            int at = 0;
            for (int i = 0; i < 5; ++i)
                if (kOrder[i] == context_.settings.playback_mode)
                    at = i;
            context_.settings.playback_mode = kOrder[(at + 1) % 5];
            context_.settings_changed = true;
            shuffle_pick_.clear();
            context_.toasts.push(ui::StatusKind::info, kNames[context_.settings.playback_mode],
                                 "Playback mode", 1.5f);
            break;
        }
        case PlayerChrome::Command::pick:
            apply_pick();
            break;
        case PlayerChrome::Command::like:
        case PlayerChrome::Command::dislike:
        {
            // A second press on the lit button takes the rating back.
            const bool like = command == PlayerChrome::Command::like;
            const bool lit = view.like_status == (like ? "LIKE" : "DISLIKE");
            const std::string id = playing_id_.empty() ? requested_id_ : playing_id_;
            context_.service.rate_video(id, lit ? "removelike" : (like ? "like" : "dislike"));
            break;
        }
        case PlayerChrome::Command::save:
            context_.nav.add_to_playlist = true;
            context_.nav.playlist_item.video_id = playing_id_.empty() ? requested_id_ : playing_id_;
            context_.nav.playlist_item.title = view.info.title;
            context_.nav.playlist_item.author = view.info.author;
            break;
        case PlayerChrome::Command::channel:
            if (!view.info.channel_id.empty())
            {
                context_.pending_channel = {view.info.channel_id, view.info.author, {}, {}};
                context_.nav.open_channel = true;
            }
            break;
        case PlayerChrome::Command::subscribe:
            if (!view.info.channel_id.empty())
            {
                context_.service.set_subscribed(view.info.channel_id, !view.subscribed);
                context_.toasts.push(ui::StatusKind::info,
                                     view.subscribed ? "Unsubscribed" : "Subscribed",
                                     view.info.author, 2.0f);
            }
            break;
        case PlayerChrome::Command::none:
            break;
        }
        // L2 / R2: the previous / next chapter, when Settings > Player >
        // Triggers jump chapters is on (off by default: easy to hit).
        if (settings.trigger_chapters && input.is_pressed(Action::jump_prev))
            jump_chapter(-1);
        if (settings.trigger_chapters && input.is_pressed(Action::jump_next))
            jump_chapter(1);
        if (input.is_pressed(Action::page_prev) && player_ != nullptr)
        {
            player_->seek(player_->clock_s() - static_cast<double>(settings.seek_seconds));
            chrome_.show();
        }
        if (input.is_pressed(Action::page_next) && player_ != nullptr)
        {
            player_->seek(player_->clock_s() + static_cast<double>(settings.seek_seconds));
            chrome_.show();
        }
    }
    else if (in_chapters_)
    {
        chrome_.show();
        const ui::Event event = chapters_row_.handle(input, feedback);
        if (event == ui::Event::activated)
        {
            const std::size_t index = static_cast<std::size_t>(chapters_row_.focus());
            if (index < chapters_.size() && player_ != nullptr)
                player_->seek(chapters_[index].start_s);
            in_related_ = false;
            in_chapters_ = false;
            chrome_.set_lifted(false);
        }
        else if (input.nav == Direction::down && !related_items_.empty() && settings.suggestions)
        {
            in_chapters_ = false;
            feedback.play(audio::Cue::focus);
        }
        else if (event == ui::Event::cancelled || input.nav == Direction::up)
        {
            in_related_ = false;
            in_chapters_ = false;
            chrome_.set_lifted(false);
            back_used = event == ui::Event::cancelled;
            if (input.nav == Direction::up)
                feedback.play(audio::Cue::focus);
        }
    }
    else
    {
        chrome_.show(); // the row keeps the controls up
        const ui::Event event = related_.handle(input, feedback);
        if (event == ui::Event::activated)
        {
            const std::size_t index = static_cast<std::size_t>(related_.focus());
            if (index < related_items_.size())
            {
                const std::string next = related_items_[index].video_id;
                in_related_ = false;
                chrome_.set_lifted(false);
                request_video(next);
            }
        }
        else if (input.nav == Direction::up && !chapters_.empty())
        {
            in_chapters_ = true; // up: the chapters row above
            feedback.play(audio::Cue::focus);
        }
        else if (event == ui::Event::cancelled || input.nav == Direction::up)
        {
            in_related_ = false;
            chrome_.set_lifted(false);
            back_used = event == ui::Event::cancelled;
            if (input.nav == Direction::up)
                feedback.play(audio::Cue::focus);
        }
    }
    related_.set_active(in_related_ && !in_chapters_);
    chapters_row_.set_active(in_related_ && in_chapters_);

    // The end of a video, as Settings > Player > Playback mode says: the next
    // suggestion (autoplay), the same video again, a pause, or back out.
    // A Short loops instead when "Loop Shorts" is on.
    if (!ended_)
    {
        end_handled_ = false;
        // A minute of playing after a reopen: the stream is healthy again,
        // and a later break gets the full budget.
        if (player_ != nullptr && !player_->paused())
        {
            healthy_s_ += dt;
            if (healthy_s_ >= 60.0f)
                stream_retries_.reset();
        }
    }
    else if (!end_handled_ && player_ != nullptr &&
             ended_early(player_->error(), player_->clock_s(), player_->duration_s()))
    {
        // The stream broke, the video did not end (issue #29): autoplay, a
        // pause or "Close at the end" would all act on an end that never came.
        // Open it again where it stopped; when that keeps failing, stay here
        // and say so instead of moving on.
        end_handled_ = true;
        const std::string id = playing_id_.empty() ? requested_id_ : playing_id_;
        yt::log::line("player: stream stopped at %.1f of %.1f s (%s)", player_->clock_s(),
                      player_->duration_s(),
                      player_->error().empty() ? "no error" : player_->error().c_str());
        if (stream_retries_.take(id))
        {
            yt::log::line("player: reopening (%d/%d)", stream_retries_.used(),
                          StreamRetries::kMaxRetries);
            healthy_s_ = 0.0f;
            reopen();
            return;
        }
        player_->set_paused(true);
        context_.toasts.push(ui::StatusKind::warning, "Playback stopped",
                             "The video's stream kept breaking. Open it again to retry", 6.0f);
    }
    else if (!in_related_ && !end_handled_ && player_ != nullptr)
    {
        end_handled_ = true;
        const bool tall = texture_width_ > 0 && texture_height_ > texture_width_;
        int mode = settings.loop_shorts && tall ? 1 : settings.playback_mode;
        if (sleep_at_end_)
        {
            // Sleep timer "End of this video": stop here, whatever comes next.
            sleep_at_end_ = false;
            chrome_.set_sleep_on(false);
            mode = 2;
            context_.toasts.push(ui::StatusKind::info, "Sleep timer", "Playback stopped", 4.0f);
        }
        if (mode == 1)
        {
            player_->seek(0.0);
            player_->set_paused(false);
        }
        else if ((mode == 0 || mode == 4) && next_suggestion() != nullptr)
        {
            play_next();
            return;
        }
        else if (mode == 3)
        {
            context_.nav.leave_player = true;
            return;
        }
    }

    // Circle leaves the player; with "double back" the first press only asks.
    back_armed_ = std::max(0.0f, back_armed_ - dt);
    if (input.is_pressed(Action::back) && !back_used)
    {
        if (!settings.player_double_back || back_armed_ > 0.0f)
            context_.nav.leave_player = true;
        else
        {
            back_armed_ = 2.0f;
            context_.toasts.push(ui::StatusKind::info, "Press Circle again to exit", {}, 2.0f);
        }
    }

    // The rows sit under the block and slide up with it: the chapters,
    // then the suggestions.
    fill_chapter_row();
    const float top = 1080.0f - rise() + 10.0f;
    if (!chapters_.empty())
    {
        chapters_row_.set_bounds({96.0f, top, 1728.0f, 270.0f});
        related_.set_bounds({96.0f, top + 300.0f, 1728.0f, 370.0f});
    }
    else
        related_.set_bounds({96.0f, top, 1728.0f, 370.0f});
    chrome_.update(dt);
    related_.update(dt);
    chapters_row_.update(dt);
}

void PlayerScreen::check_buffer_support()
{
    // Once per run: builds the buffer-texture video program. Done before the
    // first video opens, so its hardware path knows whether NV12 pictures
    // can be shown (Settings > Developer > Convert on the GPU).
    if (buffer_support_checked_)
        return;
    buffer_support_checked_ = true;
    const bool supported = context_.batch.video_buffers_supported();
    const long long texels = context_.batch.max_buffer_texels();
    uploader_.set_buffer_support(supported, texels);
    context_.video_buffers_ok = supported;
    yt::log::line("upload: buffer textures %s (up to %lld texels)",
                  supported ? "available" : "unavailable", texels);
}

float PlayerScreen::rise() const
{
    return (chapters_.empty() ? 400.0f : 700.0f) * chrome_.lift() + peek();
}

float PlayerScreen::peek() const
{
    // As in SmartTube: while the controls show, the first row's heading and
    // the top of its pictures wait under them (Down opens the row).
    if (chapters_.empty() && (related_items_.empty() || !context_.settings.suggestions))
        return 0.0f;
    return kRowPeek * chrome_.visibility() * (1.0f - chrome_.lift());
}

void PlayerScreen::fill_chapter_row()
{
    if (chapters_.empty())
        return;
    // Built when the chapters (or the storyboard) arrive; the pictures are
    // patched in as their sheets load.
    if (chapters_row_for_ != chapters_revision_ + 1 ||
        chapters_row_.items().size() != chapters_.size())
    {
        chapters_row_for_ = chapters_revision_ + 1;
        std::vector<ui::CardItem> cards;
        for (const yt::Chapter &chapter : chapters_)
        {
            ui::CardItem card;
            card.verbatim = true;
            card.title = chapter.title;
            card.subtitle = chapter_time(chapter.start_s);
            card.image_aspect = 16.0f / 9.0f;
            cards.push_back(std::move(card));
        }
        chapters_row_.set_items(std::move(cards));
    }
    if (storyboard_.empty() || storyboard_for_ != playing_id_ || chrome_.lift() < 0.01f)
        return;
    for (std::size_t i = 0; i < chapters_.size(); ++i)
    {
        ui::CardItem &card = chapters_row_.item(static_cast<int>(i));
        // A moment into the chapter: its first frame is often a title card.
        const yt::StoryboardFrame frame = storyboard_.frame_at(chapters_[i].start_s + 2.0);
        card.texture = context_.thumbs.texture(frame.url);
        card.uv = {frame.u, frame.v, frame.w, frame.h};
    }
}

void PlayerScreen::choose_shuffle()
{
    const std::string current = playing_id_.empty() ? requested_id_ : playing_id_;
    shuffle_for_ = current;
    shuffle_pick_.clear();
    const auto candidates = [&](bool skip_played)
    {
        std::vector<const yt::FeedItem *> out;
        for (const std::vector<yt::FeedItem> *list :
             std::initializer_list<const std::vector<yt::FeedItem> *>{&context_.section,
                                                                      &related_items_})
        {
            for (const yt::FeedItem &item : *list)
            {
                if (item.video_id.size() != 11 || item.video_id == current)
                    continue;
                if (skip_played &&
                    std::find(played_.begin(), played_.end(), item.video_id) != played_.end())
                    continue;
                out.push_back(&item);
            }
            if (!out.empty())
                break; // the section first; the suggestions only without one
        }
        return out;
    };
    std::vector<const yt::FeedItem *> pool = candidates(true);
    if (pool.empty())
    {
        // The section played through: YouTube's suggestions that have not
        // played, before the same videos come round again.
        for (const yt::FeedItem &item : suggestion_items_)
            if (item.video_id.size() == 11 && item.video_id != current && item.watched < 0.9f &&
                std::find(played_.begin(), played_.end(), item.video_id) == played_.end())
                pool.push_back(&item);
    }
    if (pool.empty())
    {
        played_.clear(); // everything played: start a new round
        pool = candidates(false);
    }
    if (pool.empty())
        return;
    // xorshift: no <random> needed for one pick a video.
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    rng_ ^= static_cast<std::uint32_t>(clock_ * 1000.0f);
    shuffle_pick_ = pool[rng_ % pool.size()]->video_id;
}

const yt::VideoView &PlayerScreen::video_view() const
{
    const std::uint64_t revision = context_.service.video_revision();
    if (revision != view_cache_revision_)
    {
        view_cache_revision_ = revision;
        view_cache_ = context_.service.video();
    }
    return view_cache_;
}

// Shorts: the next Short, not the next suggested video. From the list the
// Short was opened from (a row, the Shorts tab), else a Short among the
// suggestions. Kept in the screen (copied) since the feeds change under it.
bool PlayerScreen::next_short(yt::FeedItem *out) const
{
    const std::string current = playing_id_.empty() ? requested_id_ : playing_id_;
    const auto pick = [&](const std::vector<yt::FeedItem> &list, bool need_flag) -> bool
    {
        const auto at = std::find_if(list.begin(), list.end(), [&](const yt::FeedItem &item)
                                     { return item.video_id == current; });
        if (at == list.end())
            return false;
        for (auto it = at + 1; it != list.end(); ++it)
            if (it->video_id.size() == 11 && (!need_flag || it->short_form) &&
                !already_played(it->video_id))
            {
                *out = *it;
                return true;
            }
        return false;
    };
    if (pick(context_.section, true))
        return true;
    if (context_.service.topic_id() == "FEshorts")
    {
        const yt::FeedView shorts = context_.service.feed(yt::FeedKind::topic);
        if (pick(shorts.items, false))
            return true;
        if (shorts.items.size() > 3)
            context_.service.request_more(yt::FeedKind::topic);
    }
    for (const yt::FeedItem &item : related_items_)
        if (item.short_form && item.video_id.size() == 11 && item.video_id != current &&
            !already_played(item.video_id))
        {
            *out = item;
            return true;
        }
    return false;
}

const yt::FeedItem *PlayerScreen::next_suggestion() const
{
    // The first suggestion that is not this video: the list YouTube answers
    // can start with the one playing.
    const std::string current = playing_id_.empty() ? requested_id_ : playing_id_;
    // "Play next" picks come first.
    for (const yt::FeedItem &item : context_.play_queue)
    {
        if (!item.video_id.empty() && item.video_id != current)
            return &item;
    }
    // Shuffle: the pick made for this video, from the section.
    if (context_.settings.playback_mode == 4 && !shuffle_pick_.empty())
        for (const std::vector<yt::FeedItem> *list :
             std::initializer_list<const std::vector<yt::FeedItem> *>{
                 &context_.section, &related_items_, &suggestion_items_})
            for (const yt::FeedItem &item : *list)
                if (item.video_id == shuffle_pick_)
                    return &item;
    if (context_.section_ordered && !context_.section.empty())
    {
        // In order through the playlist or channel row; at its end autoplay
        // stops (it only plays from where the video was opened).
        const auto &section = context_.section;
        const auto at = std::find_if(section.begin(), section.end(), [&](const yt::FeedItem &item)
                                     { return item.video_id == current; });
        if (at != section.end())
        {
            for (auto it = at + 1; it != section.end(); ++it)
                if (it->video_id.size() == 11 && !already_played(it->video_id))
                    return &*it;
            if (!context_.section_then_related)
                return nullptr;
        }
    }
    // The suggestions: not a video played this session, nor one watched to
    // the end before (YouTube suggests the same few again and again, and
    // the one just left often comes first).
    const std::vector<yt::FeedItem> &suggestions =
        context_.section_ordered ? suggestion_items_ : related_items_;
    for (const yt::FeedItem &item : suggestions)
    {
        if (item.video_id.size() == 11 && item.video_id != current &&
            !already_played(item.video_id) && item.watched < 0.9f)
            return &item;
    }
    for (const yt::FeedItem &item : suggestions)
    {
        if (item.video_id.size() == 11 && item.video_id != current &&
            !already_played(item.video_id))
            return &item;
    }
    for (const yt::FeedItem &item : suggestions)
    {
        if (!item.video_id.empty() && item.video_id != current)
            return &item;
    }
    return nullptr;
}

bool PlayerScreen::already_played(const std::string &video_id) const
{
    return std::find(played_.begin(), played_.end(), video_id) != played_.end();
}

void PlayerScreen::follow_section()
{
    if (!context_.section_ordered || context_.section_kind != static_cast<int>(yt::FeedKind::topic))
        return;
    const std::string current = playing_id_.empty() ? requested_id_ : playing_id_;
    auto &section = context_.section;
    const auto at = std::find_if(section.begin(), section.end(), [&](const yt::FeedItem &item)
                                 { return item.video_id == current; });
    if (at == section.end())
        return;
    const auto kind = yt::FeedKind::topic;
    // The feed grew (a page arrived): take what is new, if it is still the
    // same playlist (it holds the section's first video).
    const std::uint64_t revision = context_.service.revision(kind);
    if (revision != section_feed_revision_)
    {
        section_feed_revision_ = revision;
        const yt::FeedView feed = context_.service.feed(kind);
        const bool same =
            !section.empty() &&
            std::any_of(feed.items.begin(), feed.items.end(), [&](const yt::FeedItem &item)
                        { return item.video_id == section.front().video_id; });
        if (same && feed.items.size() > section.size())
        {
            section = feed.items;
            ++context_.section_revision;
            section_more_asked_ = false;
            return;
        }
    }
    // Three from the end: ask for the next page once.
    const std::size_t index = static_cast<std::size_t>(at - section.begin());
    if (!section_more_asked_ && index + 3 >= section.size())
    {
        section_more_asked_ = true;
        context_.service.request_more(kind);
    }
}

void PlayerScreen::update_volume(const InputFrame &input, float dt, ui::Feedback &feedback)
{
    // Nothing else in the player reads the right stick, so it works whether
    // the controls are up or not, like the TV remote's volume would. It sets
    // the app's own video volume: the TV's is out of the app's reach.
    const int step = volume_stick_.step(-input.stick2_y, dt); // up is negative
    if (step == 0 || player_ == nullptr)
        return;
    int &volume = context_.settings.video_volume;
    const int next = std::clamp(volume + step, 0, 10);
    if (next == volume)
    {
        // At the top or the bottom: say so once, not on every repeat.
        if (!volume_stick_.repeating())
            feedback.play(audio::Cue::error);
        return;
    }
    volume = next;
    // main.cpp applies the gain with a short glide, and the settings file is
    // written a moment after the last step rather than on each one.
    context_.settings_changed = true;
    feedback.play(audio::Cue::slider);
    // One toast for the whole adjustment, rewritten on each step.
    volume_toast_ = context_.toasts.replace(
        volume_toast_, ui::StatusKind::info, volume == 0 ? "Muted" : "Video volume",
        volume == 0 ? std::string() : std::to_string(volume * 10) + "%", 1.5f);
}

void PlayerScreen::update_remote()
{
    Remote &remote = context_.remote;
    if (remote.next)
    {
        remote.next = false;
        play_next();
        return;
    }
    if (remote.previous)
    {
        remote.previous = false;
        if (!played_.empty() && (player_ == nullptr || player_->clock_s() < 5.0))
        {
            const std::string id = played_.back();
            played_.pop_back();
            request_video(id);
        }
        else if (player_ != nullptr)
            player_->seek(0.0);
        chrome_.show();
        return;
    }
    // Pause, play and seek wait for the video to be open.
    if (player_ != nullptr)
    {
        if (remote.paused >= 0)
        {
            if (remote.paused == 0 && ended_)
            {
                ended_ = false;
                player_->seek(0.0);
            }
            player_->set_paused(remote.paused == 1);
            remote.paused = -1;
            chrome_.show();
        }
        if (remote.seek_s >= 0.0)
        {
            player_->seek(remote.seek_s);
            remote.seek_s = -1.0;
            chrome_.show();
        }
    }
    // What the phone shows.
    remote.video = playing_id_.empty() ? requested_id_ : playing_id_;
    if (player_ == nullptr)
    {
        remote.state = remote.video.empty() ? -1 : 3;
        remote.position_s = resume_s_ > 0.0 ? resume_s_ : 0.0;
        remote.duration_s = 0.0;
        return;
    }
    remote.position_s = player_->clock_s();
    remote.duration_s = player_->duration_s();
    remote.state = ended_ ? 0 : player_->paused() ? 2 : player_->buffered_s() <= 0.0 ? 3 : 1;
}

void PlayerScreen::play_next()
{
    const yt::FeedItem *next = next_suggestion();
    if (next == nullptr)
        return;
    const std::string id = next->video_id;
    const std::string current = playing_id_.empty() ? requested_id_ : playing_id_;
    if (!current.empty())
        played_.push_back(current);
    if (played_.size() > 500)
        played_.erase(played_.begin());
    // A queued pick is played once.
    auto &queue = context_.play_queue;
    queue.erase(std::remove_if(queue.begin(), queue.end(),
                               [&](const yt::FeedItem &item) { return item.video_id == id; }),
                queue.end());
    yt::log::line("player: next -> %s", id.c_str());
    request_video(id);
    chrome_.show();
}

void PlayerScreen::reopen()
{
    const std::string id = playing_id_.empty() ? requested_id_ : playing_id_;
    if (id.empty())
        return;
    const double at = player_ != nullptr ? player_->clock_s() : 0.0;
    request_video(id);
    resume_s_ = at; // after request_video: the same id keeps its place
    resume_exact_ = true;
}

void PlayerScreen::open_menu(PlayerChrome::Command command)
{
    const yt::VideoView &view = video_view();
    switch (command)
    {
    case PlayerChrome::Command::open_captions:
    {
        std::vector<std::string> options{"Off"};
        int selected = 0;
        for (std::size_t i = 0; i < view.info.captions.size(); ++i)
        {
            options.push_back(view.info.captions[i].name);
            if (!caption_url_.empty() && view.info.captions[i].url == caption_url_)
                selected = static_cast<int>(i) + 1;
        }
        if (options.size() == 1)
            options[0] = "Off (this video has no subtitles)";
        chrome_.open_panel(PlayerChrome::Panel::captions, "Subtitles", std::move(options),
                           selected);
        break;
    }
    case PlayerChrome::Command::open_speed:
    {
        static const double kSpeeds[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0};
        std::vector<std::string> options{"0.25x", "0.5x", "0.75x", "Normal",
                                         "1.25x", "1.5x", "1.75x", "2x"};
        int selected = 3;
        for (int i = 0; i < 8; ++i)
        {
            if (std::abs(kSpeeds[i] - speed_) < 0.01)
                selected = i;
        }
        chrome_.open_panel(PlayerChrome::Panel::speed, "Playback speed", std::move(options),
                           selected);
        break;
    }
    case PlayerChrome::Command::open_quality:
    {
        // SmartTube's "Video formats": every picture this video offers, the
        // highest first - "2160p, 60fps, 30.57Mbps, vp9, HDR".
        std::vector<const yt::Format *> formats;
        for (const yt::Format &format : view.info.formats)
            if (yt::is_video_codec(format.codec) && format.height > 0 && !format.url.empty())
                formats.push_back(&format);
        std::stable_sort(formats.begin(), formats.end(),
                         [](const yt::Format *a, const yt::Format *b)
                         {
                             if (a->height != b->height)
                                 return a->height > b->height;
                             if (static_cast<int>(a->fps + 0.5) != static_cast<int>(b->fps + 0.5))
                                 return a->fps > b->fps;
                             return a->bitrate > b->bitrate;
                         });
        menu_heights_.clear();
        menu_itags_.clear();
        std::vector<std::string> options{"Auto (up to " +
                                         std::to_string(context_.settings.max_height) + "p)"};
        int selected = quality_override_ == 0 && itag_override_ == 0 ? 0 : -1;
        for (const yt::Format *format : formats)
        {
            if (std::find(menu_itags_.begin(), menu_itags_.end(), format->itag) !=
                menu_itags_.end())
                continue;
            if (format->codec == yt::Codec::av1)
                continue; // no decoder here keeps up with AV1 (settings.cpp)
            char line[96];
            std::snprintf(line, sizeof(line), "%dp, %dfps, %.2fMbps, %s%s", format->height,
                          static_cast<int>(format->fps + 0.5),
                          static_cast<double>(format->bitrate) / 1e6,
                          yt::codec_label(format->codec), format->hdr ? ", HDR" : "");
            // What the console's processor can hardly decode in time.
            // Above 1080p the console's decoder takes over (VP9): still
            // experimental, so those picks keep a note. An HDR pick gets its
            // own note instead: nothing here tone-maps PQ/HLG (the picture
            // comes out pale and grey) and the console decoder refuses 10-bit
            // VP9, so it never takes the hardware path either.
            const char *note = format->hdr             ? "  (HDR: no HDR output yet, looks pale)"
                               : format->height > 1080 ? "  (console decoder, experimental)"
                                                       : "";
            options.emplace_back(std::string(line) + note);
            menu_heights_.push_back(format->height);
            menu_itags_.push_back(format->itag);
            if (format->itag == itag_override_)
                selected = static_cast<int>(menu_itags_.size());
        }
        if (selected < 0)
            for (std::size_t i = 0; i < menu_heights_.size(); ++i)
                if (menu_heights_[i] == quality_override_)
                {
                    selected = static_cast<int>(i) + 1;
                    break;
                }
        chrome_.open_panel(PlayerChrome::Panel::quality, "Video formats", std::move(options),
                           std::max(0, selected));
        break;
    }
    case PlayerChrome::Command::open_chapters:
    {
        // SmartTube's chapter list: the start and the name; the current one
        // is marked, a pick jumps there.
        std::vector<std::string> options;
        for (const yt::Chapter &chapter : chapters_)
            options.push_back(chapter_time(chapter.start_s) + "   " + chapter.title);
        const int at = player_ != nullptr ? yt::chapter_at(chapters_, player_->clock_s()) : 0;
        chrome_.open_panel(PlayerChrome::Panel::chapters, "Chapters", std::move(options),
                           std::max(0, at));
        break;
    }
    case PlayerChrome::Command::open_info:
    {
        // The description, wrapped to the panel; Up/Down scroll it.
        std::vector<std::string> lines;
        std::string head = view.info.author;
        if (!view.info.view_count.empty())
        {
            // "1234567" -> "1,234,567 views"
            std::string digits = view.info.view_count;
            std::string grouped;
            for (std::size_t i = 0; i < digits.size(); ++i)
            {
                if (i > 0 && (digits.size() - i) % 3 == 0)
                    grouped += ',';
                grouped += digits[i];
            }
            head += (head.empty() ? "" : "  \xE2\x80\xA2  ") + grouped + i18n::tr(" views");
        }
        if (const std::string uploaded = upload_line(view, card_age_); !uploaded.empty())
            head += (head.empty() ? "" : "  \xE2\x80\xA2  ") + uploaded;
        if (view.likes >= 0 && view.dislikes >= 0)
            head += (head.empty() ? "" : "  \xE2\x80\xA2  ") + yt::compact_count(view.likes) +
                    i18n::tr(" likes / ") + yt::compact_count(view.dislikes) +
                    i18n::tr(" dislikes");
        // The video's own words (names, the description) are shown as written.
        const gfx::VerbatimText verbatim;
        if (!head.empty())
            lines.push_back(i18n::kVerbatim + head);
        const std::string text =
            view.info.description.empty() ? std::string("No description.") : view.info.description;
        std::size_t at = 0;
        while (at <= text.size() && context_.fonts.regular.font != nullptr)
        {
            const std::size_t end = text.find('\n', at);
            const std::string paragraph =
                text.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (paragraph.empty())
                lines.push_back(" ");
            else
                for (const std::string &line :
                     context_.fonts.regular.font->wrap(paragraph, 26.0f, 440.0f))
                    lines.push_back(i18n::kVerbatim + line);
            if (end == std::string::npos || lines.size() > 400)
                break;
            at = end + 1;
        }
        chrome_.open_panel(PlayerChrome::Panel::info,
                           view.info.title.empty() ? std::string("Info")
                                                   : i18n::kVerbatim + view.info.title,
                           std::move(lines), -1);
        break;
    }
    case PlayerChrome::Command::open_comments:
    {
        const std::string id = playing_id_.empty() ? requested_id_ : playing_id_;
        if (!id.empty())
            context_.service.request_comments(id, false);
        comments_seen_ = context_.service.comments_revision();
        comments_asked_more_ = false;
        chrome_.open_panel(PlayerChrome::Panel::comments, "Comments", comment_lines(), -1);
        break;
    }
    case PlayerChrome::Command::open_sleep:
    {
        // SmartTube's sleep timer: stop after a while, or at the video's end.
        std::vector<std::string> options{
            "Off",        "15 minutes", "30 minutes",       "45 minutes",
            "60 minutes", "90 minutes", "End of this video"};
        int selected = sleep_at_end_ ? 6 : sleep_left_s_ > 0.0f ? -1 : 0;
        if (sleep_left_s_ > 0.0f)
            options[0] = "Off (" + std::to_string(static_cast<int>(sleep_left_s_ / 60.0f) + 1) +
                         " min left)";
        chrome_.open_panel(PlayerChrome::Panel::sleep, "Sleep timer", std::move(options), selected);
        break;
    }
    case PlayerChrome::Command::open_dim:
    {
        // SmartTube's screen dimming: 100% is the picture as it is, 0% black
        // (the sound plays on).
        std::vector<std::string> options;
        int selected = 0;
        for (int level = 100, i = 0; level >= 0; level -= 10, ++i)
        {
            options.push_back(std::to_string(level) + "%" +
                              (level == 100 ? "  (no dimming)"
                               : level == 0 ? "  (screen off)"
                                            : ""));
            if (level == context_.settings.video_brightness)
                selected = i;
        }
        chrome_.open_panel(PlayerChrome::Panel::dim, "Screen dimming", std::move(options),
                           selected);
        break;
    }
    case PlayerChrome::Command::open_audio:
    {
        const std::vector<yt::AudioTrack> tracks = yt::audio_tracks(view.info.formats);
        menu_tracks_.clear();
        std::vector<std::string> options;
        int selected = 0;
        for (std::size_t i = 0; i < tracks.size(); ++i)
        {
            menu_tracks_.push_back(tracks[i].id);
            options.push_back(tracks[i].name + (tracks[i].is_default ? "  (original)" : ""));
            if ((audio_track_.empty() && tracks[i].is_default) || tracks[i].id == audio_track_)
                selected = static_cast<int>(i);
        }
        chrome_.open_panel(PlayerChrome::Panel::audio, "Audio track", std::move(options), selected);
        break;
    }
    default:
        break;
    }
}

void PlayerScreen::apply_pick()
{
    const int pick = chrome_.picked();
    const PlayerChrome::Panel panel = chrome_.panel();
    chrome_.close_panel();
    const yt::VideoView &view = video_view();
    switch (panel)
    {
    case PlayerChrome::Panel::captions:
        captions_chosen_ = true;
        if (pick <= 0 || pick > static_cast<int>(view.info.captions.size()))
        {
            caption_language_.clear();
            caption_url_.clear();
            captions_.clear();
        }
        else
        {
            const yt::CaptionTrack &track = view.info.captions[static_cast<std::size_t>(pick - 1)];
            caption_language_ = track.language;
            caption_url_ = track.url;
            captions_for_ = playing_id_;
            captions_.load(track.url);
            yt::log::line("captions: %s (%s)", track.name.c_str(), track.language.c_str());
        }
        break;
    case PlayerChrome::Panel::speed:
    {
        static const double kSpeeds[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0};
        if (pick >= 0 && pick < 8)
        {
            speed_ = kSpeeds[pick];
            if (player_ != nullptr)
                player_->set_speed(speed_);
            const std::string &channel = video_view().info.channel_id;
            if (context_.settings.channel_speed && !channel.empty())
            {
                // The default speed forgets the channel's.
                const bool is_default = speed_ == context_.settings.speed();
                context_.resume.remember_channel_speed(channel, is_default ? 0.0 : speed_);
                channel_speed_on_ = !is_default;
            }
        }
        break;
    }
    case PlayerChrome::Panel::quality:
    {
        const bool exact = pick > 0 && pick <= static_cast<int>(menu_heights_.size());
        const int height = exact ? menu_heights_[static_cast<std::size_t>(pick - 1)] : 0;
        const int itag = exact ? menu_itags_[static_cast<std::size_t>(pick - 1)] : 0;
        if (height != quality_override_ || itag != itag_override_)
        {
            quality_override_ = height;
            itag_override_ = itag;
            if (context_.settings.remember_quality && context_.settings.picked_quality != height)
            {
                context_.settings.picked_quality = height; // 0: Auto again
                context_.settings_changed = true;
            }
            reopen();
        }
        break;
    }
    case PlayerChrome::Panel::audio:
        if (pick >= 0 && pick < static_cast<int>(menu_tracks_.size()) &&
            menu_tracks_[static_cast<std::size_t>(pick)] != audio_track_)
        {
            audio_track_ = menu_tracks_[static_cast<std::size_t>(pick)];
            reopen();
        }
        break;
    case PlayerChrome::Panel::chapters:
        if (pick >= 0 && pick < static_cast<int>(chapters_.size()) && player_ != nullptr)
            player_->seek(chapters_[static_cast<std::size_t>(pick)].start_s);
        break;
    case PlayerChrome::Panel::sleep:
    {
        static const float kMinutes[] = {0.0f, 15.0f, 30.0f, 45.0f, 60.0f, 90.0f};
        sleep_at_end_ = pick == 6;
        sleep_left_s_ = pick >= 1 && pick <= 5 ? kMinutes[pick] * 60.0f : -1.0f;
        chrome_.set_sleep_on(sleep_at_end_ || sleep_left_s_ > 0.0f);
        context_.toasts.push(ui::StatusKind::info, "Sleep timer",
                             sleep_at_end_ ? std::string("Stops at the end of this video")
                             : sleep_left_s_ > 0.0f
                                 ? "Stops in " + std::to_string(static_cast<int>(kMinutes[pick])) +
                                       " minutes"
                                 : std::string("Off"),
                             2.0f);
        break;
    }
    case PlayerChrome::Panel::dim:
        if (pick >= 0 && pick <= 10)
        {
            context_.settings.video_brightness = 100 - pick * 10;
            context_.settings_changed = true;
        }
        break;
    case PlayerChrome::Panel::info:
    case PlayerChrome::Panel::comments:
    case PlayerChrome::Panel::none:
        break;
    }
}

std::vector<std::string> PlayerScreen::comment_lines() const
{
    const yt::CommentsView view = context_.service.comments();
    std::vector<std::string> lines;
    for (const yt::Comment &comment : view.items)
    {
        std::string head = comment.author.empty() ? i18n::tr("Someone") : comment.author;
        if (!comment.published.empty())
            head += "  \xE2\x80\xA2  " + comment.published;
        if (!comment.likes.empty())
            head += "  \xE2\x80\xA2  " + comment.likes + i18n::tr(" likes");
        if (!comment.replies.empty())
            head += "  \xE2\x80\xA2  " + comment.replies + i18n::tr(" replies");
        // The comment's own words are shown as written.
        const gfx::VerbatimText verbatim;
        lines.push_back(i18n::kVerbatim + head);
        std::size_t at = 0;
        const std::string &text = comment.text;
        while (at <= text.size() && context_.fonts.regular.font != nullptr)
        {
            const std::size_t end = text.find('\n', at);
            const std::string paragraph =
                text.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (!paragraph.empty())
                for (const std::string &line :
                     context_.fonts.regular.font->wrap(paragraph, 26.0f, 440.0f))
                    lines.push_back(i18n::kVerbatim + "    " + line);
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
        lines.push_back(" ");
        if (lines.size() > 3000)
            break;
    }
    if (view.state == yt::Load::loading || view.more)
        lines.push_back(view.state == yt::Load::loading ? "Loading comments..."
                                                        : "More comments load as you scroll");
    else if (lines.empty())
        lines.push_back(view.error.empty() ? std::string("No comments.") : view.error);
    return lines;
}

void PlayerScreen::refresh_stats(float dt)
{
    if (!context_.settings.dev_stats || player_ == nullptr || context_.fonts.mono.font == nullptr)
    {
        // Turned back on, the overlay must not show minutes-old figures.
        stats_.invalidate();
        return;
    }
    if (!stats_.tick(dt))
        return;
    const yt::VideoView &view = video_view();
    std::vector<std::string> lines;
    lines.push_back("client  " +
                    (view.source_client.empty() ? std::string("-") : view.source_client) +
                    "   id " + playing_id_);
    if (!view.format_line.empty())
        lines.push_back("format  " + view.format_line);
    for (std::string &line : StatsOverlay::split_lines(player_->stats()))
        lines.push_back(std::move(line));
    float width = 0.0f;
    for (const std::string &line : lines)
        width = std::max(width, context_.fonts.mono.measure(line, 19.0f));
    stats_.set(std::move(lines), width);
}

void PlayerScreen::update_extras(float dt)
{
    // A quality above 1080p that never shows a picture (a black screen: the
    // decoder cannot keep up at all) goes to 1080p instead of staying black.
    const bool above = quality_override_ > 1080 && context_.settings.dev_auto_quality;
    if (above && player_ != nullptr && texture_ == 0 && !player_->paused())
    {
        picture_wait_s_ += dt;
        if (picture_wait_s_ >= 8.0f)
        {
            picture_wait_s_ = 0.0f;
            yt::log::line("player: no picture at %dp after 8 s; 1080p", quality_override_);
            quality_override_ = 1080;
            itag_override_ = 0;
            context_.toasts.push(ui::StatusKind::info, "Switched to 1080p",
                                 "This quality showed no picture on this console", 4.0f);
            reopen();
            return;
        }
    }
    else
        picture_wait_s_ = 0.0f;

    // Smooth over sharp: a picture above 1080p the CPU cannot decode in time
    // (frames dropped every check, two checks running) goes to 1080p.
    // With the switch off, a 4K picture that keeps dropping frames gets one
    // tip instead: the screen is drawn at 1080p, so 1440p looks the same.
    if (player_ != nullptr && !player_->paused() && !ended_ && player_->source_height() > 1080 &&
        (context_.settings.dev_auto_quality ||
         (player_->source_height() > 1440 && heavy_hint_for_ != playing_id_)))
    {
        smooth_check_s_ += dt;
        if (smooth_check_s_ >= 4.0f)
        {
            const std::uint64_t dropped = player_->dropped_frames();
            const std::uint64_t fresh = dropped - std::min(dropped, smooth_dropped_);
            smooth_dropped_ = dropped;
            // The first check only sets the base (opening and seeking drop
            // a few by nature).
            const bool behind = smooth_check_s_ < 100.0f && fresh >= 12;
            smooth_strikes_ = behind ? smooth_strikes_ + 1 : 0;
            smooth_check_s_ = 0.0f;
            if (smooth_strikes_ >= 2 && !context_.settings.dev_auto_quality)
            {
                smooth_strikes_ = 0;
                heavy_hint_for_ = playing_id_;
                yt::log::line("player: %dp drops frames (%llu in 4 s); tip shown",
                              player_->source_height(), static_cast<unsigned long long>(fresh));
                context_.toasts.push(ui::StatusKind::info, "4K is at the PS5 decoder's limit here",
                                     "1440p looks the same on this screen and plays smoothly "
                                     "(Quality in the player)",
                                     8.0f);
            }
            else if (smooth_strikes_ >= 2)
            {
                smooth_strikes_ = 0;
                yt::log::line("player: %dp drops frames (%llu in 4 s); 1080p",
                              player_->source_height(), static_cast<unsigned long long>(fresh));
                quality_override_ = 1080;
                itag_override_ = 0;
                context_.toasts.push(
                    ui::StatusKind::info, "Switched to 1080p",
                    "This video was too heavy to play smoothly at a higher quality", 4.0f);
                reopen();
                return;
            }
        }
    }
    else
    {
        smooth_check_s_ = 0.0f;
        smooth_strikes_ = 0;
        smooth_dropped_ = player_ != nullptr ? player_->dropped_frames() : 0;
    }

    // The comments panel grows as pages arrive, and asks for the next page
    // when it is read near its end.
    if (chrome_.panel() == PlayerChrome::Panel::comments)
    {
        const std::uint64_t revision = context_.service.comments_revision();
        if (revision != comments_seen_)
        {
            comments_seen_ = revision;
            comments_asked_more_ = false;
            chrome_.set_panel_options(comment_lines());
        }
        const yt::CommentsView view = context_.service.comments();
        if (!comments_asked_more_ && view.more && view.state == yt::Load::ready &&
            chrome_.panel_focus() >= chrome_.panel_count() - 12)
        {
            comments_asked_more_ = true;
            context_.service.request_comments(view.video_id, true);
        }
    }
    // The sleep timer: the video pauses when it runs out.
    if (sleep_left_s_ > 0.0f)
    {
        sleep_left_s_ -= dt;
        if (sleep_left_s_ <= 0.0f)
        {
            sleep_left_s_ = -1.0f;
            chrome_.set_sleep_on(sleep_at_end_);
            if (player_ != nullptr)
                player_->set_paused(true);
            chrome_.show();
            context_.toasts.push(ui::StatusKind::info, "Sleep timer", "Playback paused", 4.0f);
        }
    }
}

void PlayerScreen::jump_chapter(int step)
{
    if (player_ == nullptr || chapters_.empty())
        return;
    const double position = player_->clock_s();
    int at = yt::chapter_at(chapters_, position);
    // Back from a few seconds into a chapter restarts it, as a previous
    // track button does; from its start it goes to the one before.
    if (step < 0 && at >= 0 && position - chapters_[static_cast<std::size_t>(at)].start_s > 3.0)
        step = 0;
    const int target = std::clamp(at + step, 0, static_cast<int>(chapters_.size()) - 1);
    if (step > 0 && target == at)
        return; // the last chapter: nothing after it
    const yt::Chapter &chapter = chapters_[static_cast<std::size_t>(target)];
    player_->seek(chapter.start_s);
    chrome_.show();
    context_.toasts.push(ui::StatusKind::info, chapter.title, "Chapter", 2.0f);
}

void PlayerScreen::update_captions()
{
    const yt::VideoView &view = video_view();
    // Settings > Subtitles > Subtitle language: on by itself until the user
    // picks captions (or Off) in the player.
    const int language = context_.settings.subtitle_language;
    if (caption_language_.empty() && !captions_chosen_ && language > 0 &&
        language < Settings::kSubtitleLanguageCount)
        caption_language_ = Settings::kSubtitleLanguages[language][0];
    // A new video: the last one's captions go (a video without any kept
    // showing them), then the chosen language comes on again when it has it.
    if (!playing_id_.empty() && captions_for_ != playing_id_ && view.state == yt::Load::ready)
    {
        captions_for_ = playing_id_;
        caption_url_.clear();
        captions_.clear();
        if (!caption_language_.empty())
        {
            const yt::CaptionTrack *best = nullptr;
            for (const yt::CaptionTrack &track : view.info.captions)
            {
                if (track.language == caption_language_ &&
                    (best == nullptr || (best->automatic && !track.automatic)))
                    best = &track;
            }
            if (best != nullptr)
            {
                caption_url_ = best->url;
                captions_.load(best->url);
            }
        }
    }
    caption_text_.clear();
    if (!caption_url_.empty() && player_ != nullptr)
        caption_text_ = captions_.text_at(player_->clock_s());
}

void PlayerScreen::draw_captions(ui::Canvas &canvas, const Context &context) const
{
    if (caption_text_.empty() || context.fonts.semibold.font == nullptr)
        return;
    // Settings > Subtitles: text size and the box behind it.
    static const float kSizes[] = {30.0f, 38.0f, 48.0f};
    const float size = kSizes[std::clamp(context.settings.subtitle_size, 0, 2)];
    const float pitch = size + 14.0f;
    const bool box = context.settings.subtitle_background;
    std::vector<std::string> lines;
    std::size_t at = 0;
    while (at <= caption_text_.size())
    {
        const std::size_t end = caption_text_.find('\n', at);
        const std::string line =
            caption_text_.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!line.empty())
        {
            // Long lines wrap at 1400 pixels.
            for (const std::string &part : context.fonts.semibold.font->wrap(line, size, 1400.0f))
                lines.push_back(part);
        }
        if (end == std::string::npos)
            break;
        at = end + 1;
    }
    if (lines.size() > 4)
        lines.erase(lines.begin(), lines.end() - 4);
    // Above the controls while they are up, near the bottom edge otherwise.
    const float bottom = 1030.0f - (rise() + 290.0f) * chrome_.visibility();
    float y = bottom - static_cast<float>(lines.size()) * pitch;
    for (const std::string &line : lines)
    {
        const float width = context.fonts.semibold.measure(line, size);
        if (box)
            canvas.list.rounded_rect(
                {gfx::kVirtualWidth * 0.5f - width * 0.5f - 16.0f, y, width + 32.0f, pitch - 2.0f},
                6.0f, gfx::Color::rgb(0x000000, 0.72f));
        else // without the box a dark copy underneath keeps it readable
            ui::text(canvas.list, context.fonts.semibold, line, gfx::kVirtualWidth * 0.5f + 2.0f,
                     y + size + 2.0f, size, gfx::Color::rgb(0x000000, 0.9f), gfx::Align::center);
        static const std::uint32_t kInks[] = {0xffffff, 0xffe14d, 0x7fe7ff};
        ui::text(canvas.list, context.fonts.semibold, line, gfx::kVirtualWidth * 0.5f, y + size,
                 size, gfx::Color::rgb(kInks[std::clamp(context.settings.subtitle_color, 0, 2)]),
                 gfx::Align::center);
        y += pitch;
    }
}

void PlayerScreen::draw_hud(ui::Canvas &canvas, const Context &context) const
{
    (void)context;
    (void)canvas;
}

void PlayerScreen::draw(const Context &context, Frame &frame) const
{
    ui::Canvas canvas{frame.scene, context.fonts, frame.glass_texture, clock_};
    const yt::VideoView &view = video_view();

    // The picture, letterboxed into the virtual canvas.
    if (texture_ != 0 && texture_width_ > 0 && texture_height_ > 0)
    {
        // Settings > Player > Video zoom: fit, fill (bars cropped), stretch.
        const float sx = gfx::kVirtualWidth / static_cast<float>(texture_width_);
        const float sy = gfx::kVirtualHeight / static_cast<float>(texture_height_);
        const int zoom = context.settings.video_zoom;
        const float scale = zoom == 1 ? std::max(sx, sy) : std::min(sx, sy);
        const float width =
            zoom == 2 ? gfx::kVirtualWidth : static_cast<float>(texture_width_) * scale;
        const float height =
            zoom == 2 ? gfx::kVirtualHeight : static_cast<float>(texture_height_) * scale;
        const gfx::Rect target{(gfx::kVirtualWidth - width) * 0.5f,
                               (gfx::kVirtualHeight - height) * 0.5f, width, height};
        canvas.list.image(texture_, target, gfx::kFullUv, gfx::Color::rgb(0xffffff), 0.0f);
        // Settings > Player > Screen dimming: 100% leaves the picture, 0% is black.
        const int brightness = std::clamp(context.settings.video_brightness, 0, 100);
        if (brightness < 100)
            canvas.list.rounded_rect(
                {0.0f, 0.0f, gfx::kVirtualWidth, gfx::kVirtualHeight}, 0.0f,
                gfx::Color::rgb(0x000000, 1.0f - static_cast<float>(brightness) / 100.0f));
    }
    else
    {
        canvas.list.rounded_rect({0.0f, 0.0f, gfx::kVirtualWidth, gfx::kVirtualHeight}, 0.0f,
                                 gfx::Color::rgb(0x000000));
    }
    if (context.settings.audio_only && player_ != nullptr)
    {
        // Audio only: the video's cover, dimmed, over the tiny stream.
        canvas.list.rounded_rect({0.0f, 0.0f, gfx::kVirtualWidth, gfx::kVirtualHeight}, 0.0f,
                                 gfx::Color::rgb(0x000000));
        const std::string &id = playing_id_.empty() ? requested_id_ : playing_id_;
        const std::uint32_t cover =
            id.empty() ? 0u
                       : context.thumbs.texture("https://i.ytimg.com/vi/" + id + "/hqdefault.jpg");
        const float w = 960.0f;
        const float h = 540.0f;
        const gfx::Rect box{(gfx::kVirtualWidth - w) * 0.5f, 200.0f, w, h};
        if (cover != 0)
            canvas.list.image(cover, box, gfx::kFullUv, gfx::Color::rgb(0xffffff, 0.85f), 18.0f);
        else
            canvas.list.rounded_rect(box, 18.0f, gfx::Color::rgb(0x202020));
        ui::text(canvas.list, context.fonts.semibold, "Audio only", gfx::kVirtualWidth * 0.5f,
                 790.0f, 30.0f, gfx::Color::rgb(0xffffff), gfx::Align::center);
        ui::text(canvas.list, context.fonts.regular, "Turn it off in the player's buttons",
                 gfx::kVirtualWidth * 0.5f, 830.0f, 22.0f, gfx::Color::rgb(0x999999),
                 gfx::Align::center);
    }

    if (view.state == yt::Load::failed && player_ == nullptr)
    {
        const bool no_stream = view.error.starts_with("no_stream");
        const bool needs_login = view.error == "login_required";
        const bool timed_out = view.error == "timeout";
        const char *headline = needs_login ? "Sign-in required"
                               : no_stream ? kNoStream
                               : timed_out ? "Playback timed out"
                                           : "Playback failed";
        ui::text(canvas.list, context.fonts.semibold, headline, gfx::kVirtualWidth * 0.5f, 470.0f,
                 36.0f,
                 (needs_login || no_stream) ? gfx::Color::rgb(0xf5a524) : gfx::Color::rgb(0xe5484d),
                 gfx::Align::center);
        if (!no_stream && !timed_out && !view.error.empty())
            ui::paragraph(canvas.list, context.fonts.regular, view.error, 460.0f, 510.0f, 22.0f,
                          1000.0f, 30.0f, gfx::Color::rgb(0xaaaaaa), 3, gfx::Align::center);
        if (no_stream)
        {
            ui::text(canvas.list, context.fonts.regular, "Enable another codec in Settings.",
                     gfx::kVirtualWidth * 0.5f, 520.0f, 24.0f, gfx::Color::rgb(0xaaaaaa),
                     gfx::Align::center);
            // The failure text carries the format census after the "no_stream"
            // marker; show it so the television names the cause as well.
            std::string detail = view.error.substr(std::string("no_stream").size());
            while (!detail.empty() && (detail.front() == ' ' || detail.front() == '('))
                detail.erase(detail.begin());
            while (!detail.empty() && (detail.back() == ' ' || detail.back() == ')'))
                detail.pop_back();
            if (!detail.empty())
                ui::paragraph(canvas.list, context.fonts.regular, detail, 460.0f, 556.0f, 20.0f,
                              1000.0f, 26.0f, gfx::Color::rgb(0x999999), 2, gfx::Align::center);
        }
        if (timed_out)
            ui::text(canvas.list, context.fonts.regular,
                     "The stream did not answer in time. Details: /download0/hui/dev/yt.log",
                     gfx::kVirtualWidth * 0.5f, 520.0f, 24.0f, gfx::Color::rgb(0xaaaaaa),
                     gfx::Align::center);
        if (needs_login)
            ui::text(canvas.list, context.fonts.regular,
                     "YouTube requires a signed-in account for playback on this network.",
                     gfx::kVirtualWidth * 0.5f, 520.0f, 24.0f, gfx::Color::rgb(0xaaaaaa),
                     gfx::Align::center);
        // Name the stage that failed and, once the request has waited, show the
        // log tail so the failure is readable on the television.
        if (!view.stage.empty())
            ui::text(canvas.list, context.fonts.regular, view.stage, gfx::kVirtualWidth * 0.5f,
                     556.0f, 22.0f, gfx::Color::rgb(0x777777), gfx::Align::center);
        draw_log_lines(canvas, context, 10);
        const char *hint = needs_login ? "X: sign in      Circle: back" : "Circle: back";
        ui::text(canvas.list, context.fonts.regular, hint, gfx::kVirtualWidth * 0.5f, 600.0f, 24.0f,
                 gfx::Color::rgb(0x777777), gfx::Align::center);
        return;
    }

    if (view.state == yt::Load::loading || (!consumed_player_ && player_ == nullptr))
    {
        // YouTube's spinner: a red arc that turns while it grows and
        // shrinks (Material's indeterminate progress circle).
        constexpr float kPi = 3.14159265f;
        constexpr float kCycle = 1.4f;
        const float cycles = clock_ / kCycle;
        const float phase = cycles - std::floor(cycles);
        const auto ease = [](float x) { return x * x * (3.0f - 2.0f * x); };
        const float grown = 1.35f * kPi;
        float start = clock_ * 4.0f + std::floor(cycles) * grown;
        float sweep = 0.0f;
        if (phase < 0.5f)
            sweep = 0.15f * kPi + grown * ease(phase / 0.5f);
        else
        {
            const float shrink = ease((phase - 0.5f) / 0.5f);
            sweep = 0.15f * kPi + grown * (1.0f - shrink);
            start += grown * shrink;
        }
        canvas.list.arc(gfx::kVirtualWidth * 0.5f, gfx::kVirtualHeight * 0.5f, 52.0f, 7.0f, start,
                        sweep, gfx::Color::rgb(0xe52d27));
        // Only a long wait says more: what the app is waiting on.
        if (waiting_s_ >= 8.0f)
        {
            if (!view.stage.empty())
                ui::text(canvas.list, context.fonts.regular, view.stage, gfx::kVirtualWidth * 0.5f,
                         640.0f, 24.0f, gfx::Color::rgb(0x9e9e9e), gfx::Align::center);
            draw_log_lines(canvas, context, 10);
        }
        return;
    }

    draw_captions(canvas, context);

    // Settings > Developer > Stats for nerds.
    if (context.settings.dev_stats && player_ != nullptr && context.fonts.mono.font != nullptr)
    {
        // The clock is the only line that changes every frame: it is built
        // and measured here, on the first line, and the rest come from the
        // copy refresh_stats() keeps (issue #3).
        char clock[96];
        std::snprintf(clock, sizeof(clock), "clock   %.2f / %.2f s   speed %.2fx   sync %+d ms",
                      player_->clock_s(), player_->duration_s(), player_->speed(),
                      context.settings.dev_av_offset_ms);
        const std::vector<std::string> &kept = stats_.lines();
        const float width = std::max(stats_.width(), context.fonts.mono.measure(clock, 19.0f));
        const std::size_t count = kept.size() + 1;
        canvas.list.rounded_rect({30.0f, 30.0f, width + 40.0f, count * 27.0f + 24.0f}, 10.0f,
                                 gfx::Color::rgb(0x000000, 0.72f));
        float y = 66.0f;
        ui::text(canvas.list, context.fonts.mono, clock, 50.0f, y, 19.0f,
                 gfx::Color::rgb(0xe8e8e8));
        y += 27.0f;
        for (const std::string &line : kept)
        {
            ui::text(canvas.list, context.fonts.mono, line, 50.0f, y, 19.0f,
                     gfx::Color::rgb(0xe8e8e8));
            y += 27.0f;
        }
    }

    // A live stream's chat: the newest messages at the right, bottom up.
    if (live_chat_.found() && !in_related_)
    {
        const std::vector<yt::ChatMessage> messages = live_chat_.messages();
        const float width = 460.0f;
        const float x = gfx::kVirtualWidth - width - 40.0f;
        const float bottom = chrome_.shown() ? 760.0f : 1010.0f;
        const float size = 20.0f;
        const float line = 26.0f;
        // Lines from the newest up, until the panel is full.
        struct Row
        {
            std::string author;
            std::vector<std::string> lines;
        };
        std::vector<Row> rows;
        float height = 0.0f;
        const float limit = bottom - 140.0f;
        for (auto it = messages.rbegin(); it != messages.rend(); ++it)
        {
            Row row{it->author, context.fonts.regular.font->wrap(it->text, size, width - 40.0f)};
            if (row.lines.size() > 3)
                row.lines.resize(3);
            const float need = line * static_cast<float>(row.lines.size() + 1) + 8.0f;
            if (height + need > limit)
                break;
            height += need;
            rows.push_back(std::move(row));
        }
        if (!rows.empty())
        {
            canvas.list.rounded_rect({x, bottom - height - 20.0f, width, height + 28.0f}, 14.0f,
                                     gfx::Color::rgb(0x000000, 0.55f));
            float y = bottom - height;
            for (auto it = rows.rbegin(); it != rows.rend(); ++it)
            {
                y += line - 4.0f;
                ui::text(canvas.list, context.fonts.semibold, it->author, x + 20.0f, y, 18.0f,
                         gfx::Color::rgb(0xaaaaaa));
                for (const std::string &text : it->lines)
                {
                    y += line;
                    ui::text(canvas.list, context.fonts.regular, text, x + 20.0f, y, size,
                             gfx::Color::rgb(0xffffff));
                }
                y += 12.0f;
            }
        }
    }

    // Shorts: the title and channel beside the tall picture, and the swipe
    // hint, while the controls are away.
    if (shorts_view() && !chrome_.shown() && !in_related_)
    {
        const float x = gfx::kVirtualWidth * 0.5f +
                        static_cast<float>(texture_width_) * gfx::kVirtualHeight /
                            static_cast<float>(texture_height_) * 0.5f +
                        48.0f;
        if (x < gfx::kVirtualWidth - 360.0f)
        {
            ui::paragraph(canvas.list, context.fonts.semibold, view.info.title, x, 760.0f, 30.0f,
                          gfx::kVirtualWidth - x - 80.0f, 38.0f, gfx::Color::rgb(0xffffff), 3);
            ui::text(canvas.list, context.fonts.regular, view.info.author, x, 900.0f, 24.0f,
                     gfx::Color::rgb(0xbbbbbb));
            ui::text(canvas.list, context.fonts.regular, "Up: previous   Down: next   X: controls",
                     x, 960.0f, 20.0f, gfx::Color::rgb(0x888888));
        }
    }
    if (clock_ - shorts_swipe_s_ < 0.35f)
    {
        // The swipe: a band sweeping the way the feed moved.
        const float t = (clock_ - shorts_swipe_s_) / 0.35f;
        const float y = shorts_swipe_down_ ? -gfx::kVirtualHeight * t : gfx::kVirtualHeight * t;
        canvas.list.rounded_rect({0.0f, y, gfx::kVirtualWidth, gfx::kVirtualHeight}, 0.0f,
                                 gfx::Color::rgb(0x000000, 0.9f));
    }

    // The controls, and the suggestions row under them when it is open.
    const float lift = chrome_.lift();
    chrome_.draw(canvas, context.fonts, rise());
    if (lift > 0.01f || peek() > 1.0f)
    {
        canvas.list.push_opacity(
            std::max(std::min(1.0f, lift * 1.5f), 0.85f * chrome_.visibility() * (1.0f - lift)));
        if (!chapters_.empty())
            chapters_row_.draw(canvas);
        if (!related_items_.empty())
            related_.draw(canvas);
        canvas.list.pop_opacity();
    }

    if (player_ != nullptr && ended_)
        ui::text(canvas.list, context.fonts.semibold, "Ended", gfx::kVirtualWidth * 0.5f, 500.0f,
                 30.0f, gfx::Color::rgb(0xf5a524), gfx::Align::center);

    if (!sponsor_here_.empty() && sponsor_pill_ && chrome_.visibility() < 0.5f)
    {
        // The skip offer while the controls are away (they carry their own
        // "Skip" button): bottom right, Triangle skips.
        const std::string text = "Triangle  Skip " + sponsor_here_;
        constexpr float kSize = 26.0f;
        const float width = (context.fonts.semibold.font != nullptr
                                 ? context.fonts.semibold.font->measure(text, kSize)
                                 : 14.0f * static_cast<float>(text.size())) +
                            48.0f;
        const gfx::Rect pill{1824.0f - width, 940.0f, width, 58.0f};
        canvas.list.rounded_rect(pill, 29.0f, gfx::Color::rgb(0x000000, 0.75f));
        ui::text(canvas.list, context.fonts.semibold, text, pill.x + 24.0f, pill.y + 40.0f, kSize,
                 gfx::Color::rgb(0xf1f1f1));
    }
}

std::span<const TourStep> PlayerScreen::tour() const
{
    return kTour;
}

std::unique_ptr<Screen> make_player_screen(Context &context)
{
    return std::make_unique<PlayerScreen>(context);
}

} // namespace hui::app
