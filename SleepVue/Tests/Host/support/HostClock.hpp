#pragma once

#include <cstdint>
#include <ctime>

// Controllable wall clock for the service under test. HostClock.cpp
// defines time() for this executable, so the service's time(nullptr)
// calls read this instead of the host's real clock. The local zone is
// pinned to US Eastern (the watch's zone for every recorded night) by
// the test main().
namespace HostClock {
void set(std::time_t t);
void advanceMs(uint32_t ms);
std::time_t now();
}
