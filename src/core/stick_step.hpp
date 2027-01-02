// ps5-homebrew-ui - An analog stick axis pushed and held: one step, then more.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace hui
{

// HeldStep's counterpart for a stick axis. A stick has no press edge, so the
// axis must pass `press` to count as pushed and fall back under `release`
// before the next push counts: with one threshold, a thumb resting near it
// would flicker between pushed and centred and step on every wobble. Held,
// the steps go on after a pause, the way a held direction does.
//
//   hui::StickStep volume;
//   ...
//   // Up is negative on the stick, and up means louder.
//   if (const int step = volume.step(-input.stick2_y, dt))
//       change_volume(step);
class StickStep
{
  public:
    float press = 0.5f;     // deflection (after the deadzone) that counts as pushed
    float release = 0.3f;   // and that it must fall under to let go
    float delay = 0.4f;     // seconds held before the first repeat
    float interval = 0.15f; // seconds between repeats

    // Call once a frame with the axis (-1..1). -1, 1 or 0.
    int step(float axis, float dt)
    {
        // Still pushed the same way: a flip to the other side lets go first,
        // so it starts a fresh push below instead of carrying the repeats on.
        if (direction_ != 0 && axis * static_cast<float>(direction_) < release)
        {
            direction_ = 0;
            repeats_ = 0;
        }
        if (direction_ == 0)
        {
            const int pushed = axis >= press ? 1 : axis <= -press ? -1 : 0;
            if (pushed == 0)
                return 0;
            direction_ = pushed;
            waited_ = 0.0f;
            return pushed;
        }
        waited_ += dt;
        if (waited_ < (repeats_ == 0 ? delay : interval))
            return 0;
        waited_ = 0.0f;
        ++repeats_;
        return direction_;
    }

    // The last step came from holding the stick, not from pushing it.
    bool repeating() const
    {
        return repeats_ > 0;
    }

  private:
    int direction_ = 0;
    float waited_ = 0.0f;
    int repeats_ = 0;
};

} // namespace hui
