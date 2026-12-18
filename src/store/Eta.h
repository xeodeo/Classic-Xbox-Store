#pragma once

#include <stdint.h>

#include <optional>
#include <string>

// Time left for a number of bytes at a measured speed.
namespace Eta
{
struct Seconds
{
    uint32_t value;
};

// None while the size is not known or the speed is below 1 KB/s.
std::optional<Seconds> remaining(long long bytes, float bytesPerSecond);
// "0:45", "12:30", "1:05:00".
std::string clock(Seconds seconds);
}
