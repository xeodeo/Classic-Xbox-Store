#pragma once

#include <stdint.h>

#include <optional>
#include <vector>

// Decides which ZIP segment each connection fetches. Segments are consumed in
// order, so one slow segment holds back all others: when the next segment to
// consume is overdue, an idle connection fetches it again and the first copy
// to arrive is kept. Not thread safe: the caller holds the lock.
class SegmentSchedule
{
public:
    struct Segment
    {
        long long index;
    };
    // GetTickCount value: wraps after 49 days, so only differences are used.
    struct Tick
    {
        uint32_t value;
    };
    struct Millis
    {
        uint32_t value;
    };
    struct Work
    {
        Segment segment;
        bool repeat;   // fetched again because the first request is overdue
    };

    static constexpr Millis kInitialStall{15000};   // before any fetch time is known
    static constexpr Millis kMinStall{3000};

    // `count` segments; at most `ahead` of them between consumed and handed out.
    SegmentSchedule(long long count, int ahead);

    // The segment a free connection fetches next, or none for now.
    std::optional<Work> next(Tick now);
    // A copy arrived. True for the first copy, false for a duplicate to discard.
    bool deliver(Segment segment, Tick now);
    // A copy could not be fetched. True when no copy is left: the download fails.
    bool fail(Segment segment);
    // False once a copy arrived: further attempts are not needed.
    bool wanted(Segment segment) const;
    void consumed(Segment segment);
    bool finished() const;

private:
    struct State
    {
        std::optional<Tick> firstIssue;
        Tick lastIssue{0};
        int copies = 0;   // requests in flight
        bool repeated = false;
        bool delivered = false;
    };

    Millis stallLimit() const;

    std::vector<State> m_states;
    long long m_next = 0;       // first segment never handed out
    long long m_consumed = 0;   // first segment not yet consumed
    long long m_delivered = 0;
    int m_ahead;
    std::optional<Millis> m_fetchTime;   // smoothed duration of a fetch
};
