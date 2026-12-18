#include "store/SegmentSchedule.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

using Segment = SegmentSchedule::Segment;
using Tick = SegmentSchedule::Tick;

static const uint32_t kStall = SegmentSchedule::kInitialStall.value;

static bool gives(SegmentSchedule& s, Tick now, long long expected)
{
    const auto next = s.next(now);
    return next && next->segment.index == expected;
}

static bool repeats(SegmentSchedule& s, Tick now, long long expected)
{
    const auto next = s.next(now);
    return next && next->segment.index == expected && next->repeat;
}

static void hands_out_segments_in_order_up_to_the_window()
{
    SegmentSchedule s(10, 3);
    const auto first = s.next(Tick{0});
    CHECK(first && first->segment.index == 0 && !first->repeat);
    CHECK(gives(s, Tick{0}, 1));
    CHECK(gives(s, Tick{0}, 2));
    CHECK(!s.next(Tick{0}));
}

static void window_moves_with_consumption()
{
    SegmentSchedule s(10, 2);
    s.next(Tick{0});
    s.next(Tick{0});
    CHECK(s.deliver(Segment{0}, Tick{100}));
    CHECK(!s.next(Tick{100}));   // delivered but not consumed: still in the window
    s.consumed(Segment{0});
    CHECK(gives(s, Tick{100}, 2));
}

static void reissues_the_overdue_head_segment()
{
    SegmentSchedule s(10, 2);
    s.next(Tick{0});
    s.next(Tick{0});
    CHECK(!s.next(Tick{kStall - 1}));
    CHECK(repeats(s, Tick{kStall}, 0));
    CHECK(!s.next(Tick{kStall}));
}

static void keeps_one_extra_copy_at_most()
{
    SegmentSchedule s(10, 1);
    s.next(Tick{0});
    CHECK(repeats(s, Tick{kStall}, 0));
    CHECK(!s.next(Tick{kStall * 3}));   // both copies still in flight
    CHECK(!s.fail(Segment{0}));        // one copy is left
    CHECK(repeats(s, Tick{kStall * 3}, 0));
}

static void reissue_takes_priority_over_new_segments()
{
    SegmentSchedule s(10, 5);
    s.next(Tick{0});
    CHECK(repeats(s, Tick{kStall}, 0));
    CHECK(gives(s, Tick{kStall}, 1));
}

static void keeps_the_first_delivery_only()
{
    SegmentSchedule s(10, 2);
    s.next(Tick{0});
    s.next(Tick{kStall});   // repeat of 0
    CHECK(s.wanted(Segment{0}));
    CHECK(s.deliver(Segment{0}, Tick{20000}));
    CHECK(!s.deliver(Segment{0}, Tick{21000}));
    CHECK(!s.wanted(Segment{0}));
}

static void fails_only_when_no_copy_is_left()
{
    SegmentSchedule s(10, 1);
    s.next(Tick{0});
    s.next(Tick{kStall});
    CHECK(!s.fail(Segment{0}));
    CHECK(s.fail(Segment{0}));
}

static void a_failed_copy_after_delivery_is_harmless()
{
    SegmentSchedule s(10, 1);
    s.next(Tick{0});
    s.next(Tick{kStall});
    s.deliver(Segment{0}, Tick{kStall + 10});
    CHECK(!s.fail(Segment{0}));
}

static void does_not_reissue_a_delivered_head()
{
    SegmentSchedule s(10, 1);
    s.next(Tick{0});
    s.deliver(Segment{0}, Tick{100});
    CHECK(!s.next(Tick{100000}));
}

static void stall_limit_follows_observed_fetch_times()
{
    SegmentSchedule s(10, 2);
    s.next(Tick{0});
    s.next(Tick{0});
    s.deliver(Segment{0}, Tick{2500});
    s.consumed(Segment{0});
    s.next(Tick{2500});   // segment 2 fills the window
    // Head is segment 1, issued at 0. One fetch took 2.5 s, so the limit is 5 s.
    CHECK(!s.next(Tick{4999}));
    CHECK(repeats(s, Tick{5000}, 1));
}

static void repeated_segments_do_not_count_as_fetch_times()
{
    SegmentSchedule s(10, 1);
    s.next(Tick{0});
    s.deliver(Segment{0}, Tick{2500});   // limit 5 s
    s.consumed(Segment{0});
    s.next(Tick{2500});
    CHECK(repeats(s, Tick{7500}, 1));
    s.deliver(Segment{1}, Tick{60000});  // a 57.5 s straggler
    s.consumed(Segment{1});
    s.next(Tick{60000});
    // Counting the straggler would raise the limit to 32.5 s.
    CHECK(!s.next(Tick{64999}));
    CHECK(repeats(s, Tick{65000}, 2));
}

static void stall_limit_has_a_floor()
{
    SegmentSchedule s(10, 2);
    s.next(Tick{0});
    s.next(Tick{0});
    s.deliver(Segment{0}, Tick{10});
    s.consumed(Segment{0});
    s.next(Tick{10});
    CHECK(!s.next(Tick{SegmentSchedule::kMinStall.value - 1}));
    CHECK(repeats(s, Tick{SegmentSchedule::kMinStall.value}, 1));
}

static void finishes_when_every_segment_is_delivered()
{
    SegmentSchedule s(2, 2);
    s.next(Tick{0});
    s.next(Tick{0});
    CHECK(!s.finished());
    s.deliver(Segment{1}, Tick{10});
    CHECK(!s.finished());
    s.deliver(Segment{0}, Tick{10});
    CHECK(s.finished());
}

static void tick_counter_wraps()
{
    const Tick start{0xFFFFFF00UL};
    SegmentSchedule s(10, 2);
    s.next(start);
    s.next(start);
    s.deliver(Segment{0}, Tick{start.value + 2500});   // across the wrap
    s.consumed(Segment{0});
    s.next(Tick{start.value + 2500});
    CHECK(!s.next(Tick{start.value + 4999}));
    CHECK(repeats(s, Tick{start.value + 5000}, 1));
}

int main()
{
    hands_out_segments_in_order_up_to_the_window();
    window_moves_with_consumption();
    reissues_the_overdue_head_segment();
    keeps_one_extra_copy_at_most();
    reissue_takes_priority_over_new_segments();
    keeps_the_first_delivery_only();
    fails_only_when_no_copy_is_left();
    a_failed_copy_after_delivery_is_harmless();
    does_not_reissue_a_delivered_head();
    stall_limit_follows_observed_fetch_times();
    repeated_segments_do_not_count_as_fetch_times();
    stall_limit_has_a_floor();
    finishes_when_every_segment_is_delivered();
    tick_counter_wraps();
    if (failures) fprintf(stderr, "test_segment_schedule: %d failures\n", failures);
    else printf("test_segment_schedule: ok\n");
    return failures ? 1 : 0;
}
