#pragma once

// Test access to Service's private epoch/staging/storage paths, plus a
// harness that owns the kernel doubles and drives both clocks together.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "KernelTestDoubles.hpp"
#include "Service.hpp"
#include "SleepTypes.hpp"

#include "HostClock.hpp"

class ServiceTestPeer {
public:
    explicit ServiceTestPeer(Service& s) : s(s) {}

    // Inputs
    void startTracking(bool manual = false) { s.startTracking(manual); }
    void stopTracking(uint8_t flags = 0) { s.mCloseFlags |= flags; s.stopTracking(); }
    void hr(uint8_t bpm, uint8_t trust = 3) { s.addHrSample(bpm, trust); }
    bool acceptHr(uint8_t bpm, uint8_t trust) { return s.acceptHrSample(bpm, trust); }
    void motion(uint8_t events) { s.mEpochMovement = static_cast<uint8_t>(s.mEpochMovement + events); }
    void closeEpoch() { s.closeCurrentEpoch(); }
    void closeEpochsIfDue() { s.closeEpochsIfDue(); }
    void flush() { s.flushEpochs(); }
    bool recover() { return s.recoverInterruptedSession(); }
    void loadSettings() { s.loadSettings(); }
    // TOUCH_DETECT as the sensor reports it: off also ends the epoch's
    // worn state only if it never comes back before the boundary.
    void setWorn(bool worn) { s.mWornNow = worn; if (worn) s.mEpochWorn = true; }
    void setEpochWorn(bool worn) { s.mEpochWorn = worn; }
    void setNextEpochCloseMs(uint32_t ms) { s.mNextEpochCloseMs = ms; }
    void setBatteryPct(uint8_t pct) { s.mBatteryPct = pct; }

    // State
    bool tracking() const { return s.mState == CustomMessage::TrackingState::TRACKING; }
    uint8_t baselineBpm() const { return s.mBaselineBpm; }
    uint8_t liveHr() const { return s.mLiveHr; }
    uint16_t flushedEpochs() const { return s.mFlushedEpochs; }
    uint16_t bufferedEpochs() const { return s.mEpochBufCount; }
    std::time_t bedEpoch() const { return s.mBedEpoch; }
    std::time_t closeAt() const { return s.mSessionCloseAt; }
    uint16_t windowStartMin() const { return s.mWindowStartMin; }
    uint16_t windowEndMin() const { return s.mWindowEndMin; }
    uint16_t moveWindowSum() const { return s.mMoveWindowSum; }

private:
    Service& s;
};

// The SDK's sensor connections read the kernel from the process-wide
// KernelProviderService, which binds once — so every test shares one
// kernel, and each harness resets its doubles.
inline SDK::TestSupport::KernelFixture& sharedKernel()
{
    static SDK::TestSupport::KernelFixture k;
    static bool bound = (SDK::KernelProviderService::CreateInstance(&k.kernel), true);
    (void)bound;
    return k;
}

inline SDK::TestSupport::KernelFixture& freshKernel()
{
    auto& k = sharedKernel();
    k.fileSystem = SDK::TestSupport::InMemoryFileSystem{};
    // Non-zero: the service uses 0 as "unset" for some ms stamps.
    k.system.nowMs = 1000000;
    return k;
}

// One service on reset kernel doubles, wall clock and ms clock in step.
struct ServiceHarness {
    // 2026-09-15 23:00:00 EDT — inside the default 21:00-09:00 window.
    static constexpr std::time_t kDefaultWall = 1789527600;

    SDK::TestSupport::KernelFixture& k;
    Service service;
    ServiceTestPeer peer;

    explicit ServiceHarness(std::time_t wall = kDefaultWall)
        : k(freshKernel()), service(k.kernel), peer(service)
    {
        HostClock::set(wall);
    }

    void advanceSec(uint32_t sec) { advanceMs(sec * 1000); }
    void advanceMs(uint32_t ms)
    {
        k.system.nowMs += ms;
        HostClock::advanceMs(ms);
    }

    // One full epoch: optional samples spread over it, then the boundary.
    void epoch(uint8_t movement, const std::vector<uint8_t>& bpms = {}, uint8_t trust = 3)
    {
        peer.motion(movement);
        for (uint8_t b : bpms) {
            peer.hr(b, trust);
            advanceSec(1);
        }
        advanceSec(static_cast<uint32_t>(Sleep::Config::kEpochSec - bpms.size()));
        peer.closeEpoch();
    }

    // n identical still epochs carrying one steady HR value.
    void steadyEpochs(int n, uint8_t bpm, uint8_t movement = 0)
    {
        for (int i = 0; i < n; ++i) {
            epoch(movement, std::vector<uint8_t>(25, bpm));
        }
    }

    bool exists(const std::string& path) const { return k.fileSystem.exist(path.c_str()); }
    std::string read(const std::string& path) const { return k.fileSystem.readFile(path); }
};

// Night-file views over raw bytes. hdr is the SLP2 header; an SLP1 file
// (recorded nights) fills v1 instead and sets slp1.
struct NightView {
    Sleep::SessionHeader hdr{};
    Sleep::SessionHeaderV1 v1{};
    bool slp1 = false;
    std::vector<Sleep::EpochRecord> epochs;
    bool ok = false;

    explicit NightView(const std::string& bytes);
    size_t headerSize() const { return slp1 ? sizeof(v1) : sizeof(hdr); }
};

inline NightView::NightView(const std::string& bytes)
{
    size_t hs = 0;
    if (bytes.size() >= sizeof(v1) && std::memcmp(bytes.data(), "SLP1", 4) == 0) {
        std::memcpy(&v1, bytes.data(), sizeof(v1));
        slp1 = true;
        hs = sizeof(v1);
    } else if (bytes.size() >= sizeof(hdr) && std::memcmp(bytes.data(), "SLP2", 4) == 0) {
        std::memcpy(&hdr, bytes.data(), sizeof(hdr));
        hs = sizeof(hdr);
    } else {
        return;
    }
    size_t n = (bytes.size() - hs) / sizeof(Sleep::EpochRecord);
    epochs.resize(n);
    std::memcpy(epochs.data(), bytes.data() + hs, n * sizeof(Sleep::EpochRecord));
    ok = true;
}

inline std::string dateFile(uint32_t dateKey)
{
    char name[24];
    std::snprintf(name, sizeof(name), "slp_%08u.bin", dateKey);
    return name;
}
