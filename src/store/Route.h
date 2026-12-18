#pragma once

// Finds a nearby free proxy faster than the direct connection. Started from
// the Network view (not on each download): fetches the ProxyScrape list and
// tests up to 12 at once with a public archive.org file (the session never
// goes through proxies). Those that work at no less than 60 % of direct speed
// are stored, best first. Turning them on is left to the user (off by
// default).
namespace Route
{
const int kMaxResults = 13;   // direct + 12 proxies

struct Result
{
    char label[32];   // "direct" or "ip:port"
    float speed;      // MB/s (0 = did not work)
    bool done;
};

enum class State { Idle, Searching, Done };

void startSearch();
State state();
// Copies the results and returns their count. `message` states the decision.
int results(Result* out, char* message, int messageSize);
}
