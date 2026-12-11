// youtube-tv - Tests: a stream that broke is not the end of the video.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/playback_end.hpp"

#include <gtest/gtest.h>

namespace
{

using hui::app::ended_early;
using hui::app::kEndToleranceS;
using hui::app::StreamRetries;

TEST(PlaybackEnd, RealEndIsNotEarly)
{
    EXPECT_FALSE(ended_early("", 600.0, 600.0));
    // The sound's clock stops a little short of the last picture.
    EXPECT_FALSE(ended_early("", 598.2, 600.0));
}

TEST(PlaybackEnd, StopWellShortOfTheLengthIsEarly)
{
    // Issue #29: the stream died a few seconds in, with no error text (three
    // failed reads end the stream without one).
    EXPECT_TRUE(ended_early("", 4.0, 600.0));
    EXPECT_TRUE(ended_early("", 0.0, 600.0));
    EXPECT_TRUE(ended_early("", 600.0 - kEndToleranceS - 0.5, 600.0));
}

TEST(PlaybackEnd, AnErrorMakesTheEndEarly)
{
    EXPECT_TRUE(ended_early("read stalled: no data for 4 s", 120.0, 600.0));
}

TEST(PlaybackEnd, AnErrorInTheLastSecondsIsStillTheEnd)
{
    EXPECT_FALSE(ended_early("read stalled: no data for 4 s", 597.0, 600.0));
}

TEST(PlaybackEnd, UnknownLengthOnlyAnErrorIsEarly)
{
    // A live broadcast that finishes has no length to compare with.
    EXPECT_FALSE(ended_early("", 3600.0, 0.0));
    EXPECT_TRUE(ended_early("read stalled: no data for 4 s", 3600.0, 0.0));
}

TEST(StreamRetries, BudgetPerVideo)
{
    StreamRetries retries;
    for (int i = 0; i < StreamRetries::kMaxRetries; ++i)
        EXPECT_TRUE(retries.take("abc"));
    EXPECT_FALSE(retries.take("abc"));
    EXPECT_FALSE(retries.take("abc"));
    // Another video starts over.
    EXPECT_TRUE(retries.take("xyz"));
    EXPECT_EQ(retries.used(), 1);
}

TEST(StreamRetries, ResetGivesTheFullBudgetBack)
{
    StreamRetries retries;
    for (int i = 0; i < StreamRetries::kMaxRetries; ++i)
        EXPECT_TRUE(retries.take("abc"));
    retries.reset();
    EXPECT_TRUE(retries.take("abc"));
}

} // namespace
