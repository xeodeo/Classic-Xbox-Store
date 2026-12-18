#include "store/Eta.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

static void estimates_from_the_speed()
{
    const auto t = Eta::remaining(3 * 1024 * 1024, 1024 * 1024);
    CHECK(t && t->value == 3);
    // A part of a second still to go counts as a whole one.
    CHECK(Eta::remaining(1, 1024)->value == 1);
    CHECK(Eta::remaining(0, 1024)->value == 0);
}

static void has_no_estimate_without_speed_or_size()
{
    CHECK(!Eta::remaining(1000, 0));
    // A stalled download decays towards 0 B/s: no estimate below 1 KB/s.
    CHECK(!Eta::remaining(1000, 1023));
    CHECK(Eta::remaining(1024, 1024)->value == 1);
    CHECK(!Eta::remaining(-1, 1024));
}

static void formats_as_a_clock()
{
    CHECK(Eta::clock(Eta::Seconds{0}) == "0:00");
    CHECK(Eta::clock(Eta::Seconds{45}) == "0:45");
    CHECK(Eta::clock(Eta::Seconds{750}) == "12:30");
    CHECK(Eta::clock(Eta::Seconds{3900}) == "1:05:00");
    CHECK(Eta::clock(Eta::Seconds{100 * 3600}) == "100:00:00");
}

int main()
{
    estimates_from_the_speed();
    has_no_estimate_without_speed_or_size();
    formats_as_a_clock();
    if (failures) fprintf(stderr, "%d failures\n", failures);
    else printf("test_eta: ok\n");
    return failures ? 1 : 0;
}
