// ps5-homebrew-ui - Keeping decoded pictures in the order they are shown.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>

namespace hui
{

// The times of the units that show a picture and have not had it yet, for the
// hardware decoder. Each picture the decoder gives back takes one of them.
//
// At depth 1 a picture comes out in the call that decoded it, so the oldest
// waiting time is its own. At depth 2 the decoder keeps pictures for one call
// or more and may give them back in another order than it was fed (issue #24:
// frames visibly out of order even at 144p). Handing those pictures the oldest
// time anyway paints them in the order they came out, not the order they
// belong in. The decoder also says whose picture it is (the time offered with
// the frame slot it landed in), so at depth 2 that time is taken when it is
// one of those waiting.
class ShownTimes
{
  public:
    // FFmpeg's AV_NOPTS_VALUE: a unit or picture with no time of its own.
    static constexpr std::int64_t kNoTime = std::numeric_limits<std::int64_t>::min();
    // More than this waiting means the queue is out of step with the decoder:
    // the oldest goes.
    static constexpr std::size_t kMaxWaiting = 16;

    struct Taken
    {
        std::int64_t time = kNoTime;
        // Not the oldest waiting time: the picture came out ahead of another.
        bool reordered = false;
    };

    // A unit that shows a picture is about to be decoded.
    void unit_shows(std::int64_t time)
    {
        waiting_.push_back(time);
        if (waiting_.size() > kMaxWaiting)
            waiting_.pop_front();
    }
    // That unit failed and gives no picture: its time leaves too, or every
    // picture after it would carry the time of the one before.
    void unit_failed(std::int64_t time)
    {
        if (!waiting_.empty() && waiting_.back() == time)
            waiting_.pop_back();
    }
    // The time for a picture the decoder gave back. `tag` is the time the
    // decoder reports for it; `trust_tag` takes it when it is waiting (depth
    // 2), otherwise the oldest waiting time is the picture's. With nothing
    // waiting the tag is all there is (kNoTime: the picture cannot be placed).
    Taken take(std::int64_t tag, bool trust_tag)
    {
        Taken taken;
        if (trust_tag && tag != kNoTime)
        {
            for (auto it = waiting_.begin(); it != waiting_.end(); ++it)
            {
                if (*it != tag)
                    continue;
                taken.time = tag;
                taken.reordered = it != waiting_.begin();
                waiting_.erase(it);
                return taken;
            }
        }
        if (!waiting_.empty())
        {
            taken.time = waiting_.front();
            waiting_.pop_front();
            return taken;
        }
        taken.time = tag;
        return taken;
    }
    void clear()
    {
        waiting_.clear();
    }
    std::size_t waiting() const
    {
        return waiting_.size();
    }

  private:
    std::deque<std::int64_t> waiting_;
};

// Fixed-capacity FIFO of decoded pictures (anything with a `double pts`);
// never allocates, so the frame path stays safe in a -fno-exceptions build.
// insert_in_order() places a picture that came out late before the ones
// queued after its time, instead of behind them.
template <typename Picture, std::size_t Capacity> struct PictureQueue
{
    std::array<Picture, Capacity> slots{};
    std::size_t head = 0;
    std::size_t count = 0;

    bool empty() const
    {
        return count == 0;
    }
    std::size_t size() const
    {
        return count;
    }
    void clear()
    {
        head = 0;
        count = 0;
    }
    Picture &front()
    {
        return slots[head];
    }
    // The picture `index` places behind the front (0 is the front).
    const Picture &at(std::size_t index) const
    {
        return slots[(head + index) % Capacity];
    }
    void pop()
    {
        head = (head + 1) % Capacity;
        --count;
    }
    bool push(const Picture &picture)
    {
        if (count >= Capacity)
            return false;
        slots[(head + count) % Capacity] = picture;
        ++count;
        return true;
    }
    // Pushed, then moved forward past every queued picture with a later time.
    // Equal times keep their arrival order.
    bool insert_in_order(const Picture &picture)
    {
        if (!push(picture))
            return false;
        for (std::size_t index = count - 1; index > 0; --index)
        {
            Picture &later = slots[(head + index - 1) % Capacity];
            Picture &placed = slots[(head + index) % Capacity];
            if (!(later.pts > placed.pts))
                break;
            const Picture swap = later;
            later = placed;
            placed = swap;
        }
        return true;
    }
};

} // namespace hui
