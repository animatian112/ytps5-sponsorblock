// ps5-homebrew-ui - Tests: a stick axis that steps when pushed and repeats held.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/stick_step.hpp"

#include <gtest/gtest.h>

namespace
{

using hui::StickStep;

constexpr float kFrame = 1.0f / 60.0f;

// Steps taken while the axis stays at `axis` for `seconds`.
int steps_at(StickStep &steps, float axis, float seconds)
{
    int total = 0;
    const int frames = static_cast<int>(seconds / kFrame + 0.5f);
    for (int i = 0; i < frames; ++i)
        total += steps.step(axis, kFrame);
    return total;
}

TEST(StickStep, APushIsOneStepInItsDirection)
{
    StickStep steps;
    EXPECT_EQ(steps.step(0.9f, kFrame), 1);
    EXPECT_FALSE(steps.repeating());
    EXPECT_EQ(steps.step(0.0f, kFrame), 0);
    EXPECT_EQ(steps.step(-0.9f, kFrame), -1);
}

TEST(StickStep, ALightTouchDoesNothing)
{
    StickStep steps;
    EXPECT_EQ(steps_at(steps, 0.45f, 2.0f), 0);
    EXPECT_EQ(steps_at(steps, -0.45f, 2.0f), 0);
}

TEST(StickStep, AThumbWobblingAtTheThresholdStepsOnce)
{
    // Pushed past 0.5, then drifting between 0.35 and 0.55: still one push.
    StickStep steps;
    int total = steps.step(0.6f, kFrame);
    for (int i = 0; i < 12; ++i)
        total += steps.step(i % 2 == 0 ? 0.35f : 0.55f, kFrame);
    EXPECT_EQ(total, 1);
    // Let go properly, and the next push counts.
    EXPECT_EQ(steps.step(0.1f, kFrame), 0);
    EXPECT_EQ(steps.step(0.6f, kFrame), 1);
}

TEST(StickStep, HoldingRepeatsAfterAPause)
{
    StickStep steps;
    ASSERT_EQ(steps.step(-1.0f, kFrame), -1);
    EXPECT_EQ(steps_at(steps, -1.0f, 0.35f), 0);
    EXPECT_FALSE(steps.repeating());
    // About six a second once it repeats.
    const int held = steps_at(steps, -1.0f, 1.05f);
    EXPECT_LE(held, -5);
    EXPECT_GE(held, -8);
    EXPECT_TRUE(steps.repeating());
}

TEST(StickStep, FlippingSidesStartsAFreshPush)
{
    StickStep steps;
    ASSERT_EQ(steps.step(1.0f, kFrame), 1);
    steps_at(steps, 1.0f, 1.0f);
    ASSERT_TRUE(steps.repeating());
    // Straight across in one frame: one step the other way, no repeats yet.
    EXPECT_EQ(steps.step(-1.0f, kFrame), -1);
    EXPECT_FALSE(steps.repeating());
    EXPECT_EQ(steps_at(steps, -1.0f, 0.35f), 0);
}

} // namespace
