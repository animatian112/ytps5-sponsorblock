// ps5-homebrew-ui - Hardware picture ordering tests.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/picture_order.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace
{

constexpr std::int64_t kNoTime = hui::ShownTimes::kNoTime;

TEST(ShownTimes, DepthOneTakesTheOldestTimeWhateverTheTag)
{
    hui::ShownTimes times;
    times.unit_shows(100);
    times.unit_shows(200);
    // At depth 1 the tag is not trusted: the oldest waiting time is the picture's.
    const hui::ShownTimes::Taken first = times.take(200, false);
    EXPECT_EQ(first.time, 100);
    EXPECT_FALSE(first.reordered);
    EXPECT_EQ(times.take(kNoTime, false).time, 200);
    EXPECT_EQ(times.waiting(), 0u);
}

TEST(ShownTimes, DepthTwoPictureOutAheadKeepsItsOwnTime)
{
    hui::ShownTimes times;
    times.unit_shows(100);
    times.unit_shows(200);
    times.unit_shows(300);
    // Issue #24: the picture fed second comes out first. It keeps its own
    // time, and the one fed first still gets its own when it comes out.
    const hui::ShownTimes::Taken ahead = times.take(200, true);
    EXPECT_EQ(ahead.time, 200);
    EXPECT_TRUE(ahead.reordered);
    const hui::ShownTimes::Taken late = times.take(100, true);
    EXPECT_EQ(late.time, 100);
    EXPECT_FALSE(late.reordered);
    EXPECT_EQ(times.take(300, true).time, 300);
    EXPECT_EQ(times.waiting(), 0u);
}

TEST(ShownTimes, DepthTwoInOrderPicturesAreNotCountedAsReordered)
{
    hui::ShownTimes times;
    for (std::int64_t time = 1; time <= 5; ++time)
        times.unit_shows(time);
    for (std::int64_t time = 1; time <= 5; ++time)
    {
        const hui::ShownTimes::Taken taken = times.take(time, true);
        EXPECT_EQ(taken.time, time);
        EXPECT_FALSE(taken.reordered);
    }
}

TEST(ShownTimes, UnknownOrMissingTagFallsBackToTheOldest)
{
    hui::ShownTimes times;
    times.unit_shows(100);
    times.unit_shows(200);
    // A tag that is not waiting (or none at all): the oldest, as at depth 1.
    EXPECT_EQ(times.take(999, true).time, 100);
    EXPECT_EQ(times.take(kNoTime, true).time, 200);
    // Nothing waiting: only the tag is left, and no tag means no time.
    EXPECT_EQ(times.take(400, true).time, 400);
    EXPECT_EQ(times.take(kNoTime, true).time, kNoTime);
}

TEST(ShownTimes, FailedUnitGivesUpItsTime)
{
    hui::ShownTimes times;
    times.unit_shows(100);
    times.unit_shows(200);
    // Only the unit just fed leaves: an older time is left alone.
    times.unit_failed(100);
    EXPECT_EQ(times.waiting(), 2u);
    times.unit_failed(200);
    EXPECT_EQ(times.waiting(), 1u);
    EXPECT_EQ(times.take(kNoTime, false).time, 100);
}

TEST(ShownTimes, TooManyWaitingDropsTheOldest)
{
    hui::ShownTimes times;
    for (std::int64_t time = 0; time < static_cast<std::int64_t>(hui::ShownTimes::kMaxWaiting) + 3;
         ++time)
        times.unit_shows(time);
    EXPECT_EQ(times.waiting(), hui::ShownTimes::kMaxWaiting);
    EXPECT_EQ(times.take(kNoTime, false).time, 3);
    times.clear();
    EXPECT_EQ(times.waiting(), 0u);
}

struct Entry
{
    int buffer = -1;
    double pts = 0.0;
};

std::vector<double> times_of(const hui::PictureQueue<Entry, 4> &queue)
{
    std::vector<double> out;
    for (std::size_t index = 0; index < queue.size(); ++index)
        out.push_back(queue.at(index).pts);
    return out;
}

TEST(PictureQueue, PushIsFirstInFirstOut)
{
    hui::PictureQueue<Entry, 4> queue;
    EXPECT_TRUE(queue.empty());
    EXPECT_TRUE(queue.push(Entry{1, 0.1}));
    EXPECT_TRUE(queue.push(Entry{2, 0.2}));
    EXPECT_EQ(queue.front().buffer, 1);
    queue.pop();
    EXPECT_EQ(queue.front().buffer, 2);
    EXPECT_EQ(queue.size(), 1u);
    queue.clear();
    EXPECT_TRUE(queue.empty());
}

TEST(PictureQueue, FullQueueRefusesMore)
{
    hui::PictureQueue<Entry, 4> queue;
    for (int index = 0; index < 4; ++index)
        EXPECT_TRUE(queue.push(Entry{index, index * 0.1}));
    EXPECT_FALSE(queue.push(Entry{9, 0.9}));
    EXPECT_FALSE(queue.insert_in_order(Entry{9, 0.05}));
    EXPECT_EQ(queue.size(), 4u);
}

TEST(PictureQueue, LatePictureGoesBeforeLaterOnes)
{
    hui::PictureQueue<Entry, 4> queue;
    queue.push(Entry{1, 1.0});
    queue.push(Entry{3, 3.0});
    EXPECT_TRUE(queue.insert_in_order(Entry{2, 2.0}));
    EXPECT_EQ(times_of(queue), (std::vector<double>{1.0, 2.0, 3.0}));
    // Earlier than everything queued: it becomes the front.
    EXPECT_TRUE(queue.insert_in_order(Entry{0, 0.5}));
    EXPECT_EQ(times_of(queue), (std::vector<double>{0.5, 1.0, 2.0, 3.0}));
    EXPECT_EQ(queue.front().buffer, 0);
}

TEST(PictureQueue, InOrderWorksAcrossTheWrap)
{
    hui::PictureQueue<Entry, 4> queue;
    queue.push(Entry{0, 0.0});
    queue.push(Entry{1, 1.0});
    queue.pop();
    queue.pop();
    // The head is now in the middle of the slots: the order must wrap.
    queue.push(Entry{2, 2.0});
    queue.push(Entry{4, 4.0});
    queue.push(Entry{5, 5.0});
    EXPECT_TRUE(queue.insert_in_order(Entry{3, 3.0}));
    EXPECT_EQ(times_of(queue), (std::vector<double>{2.0, 3.0, 4.0, 5.0}));
}

TEST(PictureQueue, EqualTimesKeepArrivalOrder)
{
    hui::PictureQueue<Entry, 4> queue;
    queue.push(Entry{1, 1.0});
    queue.insert_in_order(Entry{2, 1.0});
    EXPECT_EQ(queue.front().buffer, 1);
    EXPECT_EQ(queue.at(1).buffer, 2);
}

} // namespace
