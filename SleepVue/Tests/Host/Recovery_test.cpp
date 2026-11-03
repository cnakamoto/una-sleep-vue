// Boot recovery (Service::recoverInterruptedSession): a slp_cur.bin left
// by a reboot, watchdog or power loss is closed out from the epoch
// records already on flash, flagged interrupted.

#include <gtest/gtest.h>

#include "ServiceTestPeer.hpp"

using namespace Sleep;
using namespace Sleep::Config;

namespace {

constexpr uint32_t kBed = 1789527600;  // 2026-09-15 23:00 EDT

// slp_cur.bin as the watch leaves it mid-night: placeholder header,
// then flushed records.
std::string interruptedFile(int epochs, uint8_t bpm = 60)
{
    SessionHeader hdr{};
    std::memcpy(hdr.magic, "SLP1", 4);
    hdr.dateKey = 20260915;
    hdr.bedEpoch = kBed;
    std::string b(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    for (int i = 0; i < epochs; ++i) {
        EpochRecord r{EpochRecord::pack(Stage::LIGHT, i % 30 == 0 ? 1 : 0, bpm, 0, 25, false)};
        b.append(reinterpret_cast<const char*>(&r), sizeof(r));
    }
    return b;
}

} // namespace

TEST(Recovery, NothingToDoWithoutACurrentFile)
{
    ServiceHarness h;
    h.peer.recover();
    EXPECT_TRUE(h.k.fileSystem.files.empty());
}

TEST(Recovery, InterruptedNightIsClosedOutAndFlagged)
{
    ServiceHarness h;
    std::string cur = interruptedFile(400);
    h.k.fileSystem.seedFile(kCurrentFile, cur);
    h.peer.recover();

    EXPECT_FALSE(h.exists(kCurrentFile));
    NightView v(h.read(dateFile(20260915)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, 400);
    EXPECT_EQ(v.hdr.totalMin, 200);
    EXPECT_EQ(v.hdr.lightMin, 200);
    EXPECT_EQ(v.hdr.wakeEpoch, kBed + 400 * kEpochSec);
    EXPECT_EQ(v.hdr.hrAvg, 60);
    EXPECT_EQ(v.hdr.flags, Flags::kInterrupted);
    // The records themselves are carried over untouched.
    EXPECT_EQ(h.read(dateFile(20260915)).substr(sizeof(SessionHeader)),
              cur.substr(sizeof(SessionHeader)));
    EXPECT_TRUE(h.exists(kLastFile));
    EXPECT_TRUE(h.exists(kIndexFile));
}

TEST(Recovery, TornTrailingRecordIsIgnored)
{
    ServiceHarness h;
    std::string cur = interruptedFile(400) + std::string("\x01\x02", 2);
    h.k.fileSystem.seedFile(kCurrentFile, cur);
    h.peer.recover();

    NightView v(h.read(dateFile(20260915)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, 400);
}

TEST(Recovery, ShortInterruptedSessionIsDiscarded)
{
    ServiceHarness h;
    h.k.fileSystem.seedFile(kCurrentFile, interruptedFile(kMinSaveMin * 60 / kEpochSec - 1));
    h.peer.recover();
    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(dateFile(20260915)));
}

TEST(Recovery, HeaderOnlyFileIsDiscarded)
{
    ServiceHarness h;
    h.k.fileSystem.seedFile(kCurrentFile, interruptedFile(0));
    h.peer.recover();
    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(kLastFile));
}

TEST(Recovery, TruncatedHeaderIsRemoved)
{
    ServiceHarness h;
    h.k.fileSystem.seedFile(kCurrentFile, std::string("SLP1\0\0\0", 7));
    h.peer.recover();
    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(kLastFile));
}

TEST(Recovery, RecoveredServiceCanTrackTheNextNight)
{
    ServiceHarness h;
    h.k.fileSystem.seedFile(kCurrentFile, interruptedFile(400));
    h.peer.recover();

    HostClock::set(kBed + 86400);
    h.peer.startTracking();
    for (int i = 0; i < 400; ++i) {
        h.epoch(i % 30 == 0 ? 1 : 0);
    }
    h.peer.stopTracking();

    // The new night starts from zero, not from the recovered epoch count.
    NightView v(h.read(dateFile(20260916)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, 400);
    EXPECT_EQ(v.hdr.flags, 0);
}
