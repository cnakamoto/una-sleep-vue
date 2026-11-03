#include "HostClock.hpp"

#include <cstdlib>

#include <gtest/gtest.h>

namespace {
// Milliseconds, so sub-second advances accumulate like the watch clock.
int64_t gWallMs = 0;
}

void HostClock::set(std::time_t t) { gWallMs = static_cast<int64_t>(t) * 1000; }
void HostClock::advanceMs(uint32_t ms) { gWallMs += ms; }
std::time_t HostClock::now() { return static_cast<std::time_t>(gWallMs / 1000); }

// Overrides the C library's time() for every object in this executable
// (a definition in the program wins over the shared library's export).
extern "C" std::time_t time(std::time_t* out)
{
    std::time_t t = HostClock::now();
    if (out != nullptr) {
        *out = t;
    }
    return t;
}

int main(int argc, char** argv)
{
    // US Eastern with DST rules, independent of the host's zone database.
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
