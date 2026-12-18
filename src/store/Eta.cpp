#include "store/Eta.h"

#include <stdio.h>

namespace Eta
{
std::optional<Seconds> remaining(long long bytes, float bytesPerSecond)
{
    // A stalled download's speed decays towards 0 and would give an absurd estimate.
    if (bytes < 0 || bytesPerSecond < 1024) return std::nullopt;
    const long long speed = static_cast<long long>(bytesPerSecond);
    const long long seconds = (bytes + speed - 1) / speed;
    return Seconds{seconds > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(seconds)};
}

std::string clock(Seconds seconds)
{
    const uint32_t h = seconds.value / 3600, m = seconds.value / 60 % 60, s = seconds.value % 60;
    char text[24];
    if (h) snprintf(text, sizeof(text), "%u:%02u:%02u", h, m, s);
    else snprintf(text, sizeof(text), "%u:%02u", m, s);
    return text;
}
}
