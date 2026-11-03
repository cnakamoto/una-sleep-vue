// Boot recovery (Service::recoverInterruptedSession): a slp_cur.bin left
// by a reboot, USB connection, watchdog or power loss is resumed when its
// window is still open (the downtime padded with unworn epochs), and
// otherwise closed out from the epoch records already on flash, flagged
// interrupted.

#include <gtest/gtest.h>

#include "ServiceTestPeer.hpp"

using namespace Sleep;
using namespace Sleep::Config;

namespace {

constexpr uint32_t kBed = 1789527600;      // 2026-09-15 23:00 EDT
constexpr std::time_t kNoon = kBed + 13 * 3600;  // next day 12:00, window over

std::string records(int epochs, uint8_t bpm)
{
    std::string b;
    for (int i = 0; i < epochs; ++i) {
        EpochRecord r{EpochRecord::pack(Stage::LIGHT, i % 30 == 0 ? 1 : 0, bpm, 0, 25, false)};
        b.append(reinterpret_cast<const char*>(&r), sizeof(r));
    }
    return b;
}

// slp_cur.bin as the watch leaves it mid-night: placeholder header,
// then flushed records.
std::string interruptedFile(int epochs, uint8_t bpm = 60, uint8_t flags = 0)
{
    SessionHeader hdr{};
    std::memcpy(hdr.magic, "SLP2", 4);
    hdr.dateKey = 20260915;
    hdr.sessionStart = kBed;
    hdr.flags = flags;
    hdr.headerSize = sizeof(SessionHeader);
    return std::string(reinterpret_cast<const char*>(&hdr), sizeof(hdr)) + records(epochs, bpm);
}

// The same from pre-0.10.0 firmware.
std::string interruptedSlp1(int epochs)
{
    SessionHeaderV1 hdr{};
    std::memcpy(hdr.magic, "SLP1", 4);
    hdr.dateKey = 20260915;
    hdr.bedEpoch = kBed;
    return std::string(reinterpret_cast<const char*>(&hdr), sizeof(hdr)) + records(epochs, 60);
}

} // namespace

TEST(Recovery, NothingToDoWithoutACurrentFile)
{
    ServiceHarness h;
    EXPECT_FALSE(h.peer.recover());
    EXPECT_TRUE(h.k.fileSystem.files.empty());
}

TEST(Recovery, InterruptedNightIsClosedOutAndFlagged)
{
    ServiceHarness h(kNoon);
    std::string cur = interruptedFile(400);
    h.k.fileSystem.seedFile(kCurrentFile, cur);
    EXPECT_FALSE(h.peer.recover());

    EXPECT_FALSE(h.exists(kCurrentFile));
    NightView v(h.read(dateFile(20260915)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, 400);
    EXPECT_EQ(v.hdr.totalMin, 200);
    EXPECT_EQ(v.hdr.lightMin, 200);
    EXPECT_EQ(v.hdr.sessionEnd, kBed + 400 * kEpochSec);
    EXPECT_EQ(v.hdr.hrAvg, 60);
    EXPECT_EQ(v.hdr.flags, Flags::kInterrupted);
    // Restaging a LIGHT night without a DEEP-grade dip changes nothing:
    // the records are carried over untouched.
    EXPECT_EQ(h.read(dateFile(20260915)).substr(sizeof(SessionHeader)),
              cur.substr(sizeof(SessionHeader)));
    EXPECT_TRUE(h.exists(kLastFile));
    EXPECT_TRUE(h.exists(kIndexFile));
}

TEST(Recovery, BootInsideTheWindowResumesTheNight)
{
    // 200 min written from 23:00 (to 02:20); back up at 03:00.
    ServiceHarness h(kBed + 4 * 3600);
    h.k.fileSystem.seedFile(kCurrentFile, interruptedFile(400, 60, Flags::kManual));
    ASSERT_TRUE(h.peer.recover());
    EXPECT_TRUE(h.peer.tracking());
    EXPECT_EQ(h.peer.flushedEpochs(), 400 + 80);  // the 40 min down, as unworn
    EXPECT_EQ(h.peer.closeAt(), kBed + 10 * 3600);

    for (int i = 0; i < 200; ++i) {
        h.epoch(i % 30 == 0 ? 1 : 0, {60});
    }
    h.peer.stopTracking();

    NightView v(h.read(dateFile(20260915)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, 680);
    EXPECT_EQ(v.hdr.sessionStart, kBed);
    EXPECT_EQ(v.hdr.wornMin, 300);
    EXPECT_TRUE(v.epochs[400].unworn());
    EXPECT_TRUE(v.epochs[479].unworn());
    EXPECT_FALSE(v.epochs[480].unworn());
    EXPECT_EQ(v.hdr.flags, Flags::kManual | Flags::kInterrupted);
}

TEST(Recovery, PreTenNightIsClosedOutAsSlp2)
{
    ServiceHarness h(kBed + 4 * 3600);  // inside the window, but SLP1 never resumes
    h.k.fileSystem.seedFile(kCurrentFile, interruptedSlp1(400));
    EXPECT_FALSE(h.peer.recover());

    NightView v(h.read(dateFile(20260915)));
    ASSERT_TRUE(v.ok);
    EXPECT_FALSE(v.slp1);
    EXPECT_EQ(v.hdr.sessionStart, kBed);
    EXPECT_EQ(v.hdr.epochCount, 400);
    EXPECT_EQ(v.hdr.totalMin, 200);
    EXPECT_EQ(v.hdr.flags, Flags::kInterrupted);
}

TEST(Recovery, TornTrailingRecordIsIgnored)
{
    ServiceHarness h(kNoon);
    std::string cur = interruptedFile(400) + std::string("\x01\x02", 2);
    h.k.fileSystem.seedFile(kCurrentFile, cur);
    h.peer.recover();

    NightView v(h.read(dateFile(20260915)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, 400);
}

TEST(Recovery, ShortInterruptedSessionIsDiscarded)
{
    ServiceHarness h(kNoon);
    h.k.fileSystem.seedFile(kCurrentFile, interruptedFile(kMinWornMin * 60 / kEpochSec - 1));
    h.peer.recover();
    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(dateFile(20260915)));
}

TEST(Recovery, HeaderOnlyFileIsDiscarded)
{
    ServiceHarness h(kNoon);
    h.k.fileSystem.seedFile(kCurrentFile, interruptedFile(0));
    h.peer.recover();
    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(kLastFile));
}

TEST(Recovery, TruncatedHeaderIsRemoved)
{
    ServiceHarness h;
    h.k.fileSystem.seedFile(kCurrentFile, std::string("SLP2\0\0\0", 7));
    EXPECT_FALSE(h.peer.recover());
    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(kLastFile));
}

TEST(Recovery, RecoveredServiceCanTrackTheNextNight)
{
    ServiceHarness h(kNoon);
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
