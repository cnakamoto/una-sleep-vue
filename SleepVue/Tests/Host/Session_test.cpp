// Session lifecycle: placeholder header, close -> archive/last/index/FIT,
// the discard rules, the night index ring, and the automatic start,
// wake and abort rules.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>

#include "ServiceTestPeer.hpp"
#include "SDK/Fit/FitProfile.hpp"
#include "fit/FitReader.hpp"

using namespace Sleep;
using namespace Sleep::Config;

namespace {

constexpr std::time_t kBed = ServiceHarness::kDefaultWall;  // 2026-09-15 23:00 EDT
constexpr uint32_t kBedDate = 20260915;

// A plausible night: steady HR, one motion event every 30 epochs so the
// motionless-capture rule never fires.
void runNight(ServiceHarness& h, int epochs, uint8_t bpm = 60)
{
    for (int i = 0; i < epochs; ++i) {
        h.epoch(i % 30 == 0 ? 1 : 0, std::vector<uint8_t>(5, bpm));
    }
}

// Same, without HR (fast: used where only the shape of the night matters).
void runBareNight(ServiceHarness& h, int epochs)
{
    for (int i = 0; i < epochs; ++i) {
        h.epoch(i % 30 == 0 ? 1 : 0);
    }
}

std::vector<IndexSlot> readIndex(const ServiceHarness& h)
{
    std::string b = h.read(kIndexFile);
    std::vector<IndexSlot> slots;
    if (b.size() < sizeof(IndexHeader)) {
        return slots;
    }
    IndexHeader ih{};
    std::memcpy(&ih, b.data(), sizeof(ih));
    EXPECT_EQ(std::memcmp(ih.magic, "SIDX", 4), 0);
    EXPECT_EQ(ih.version, 1u);
    slots.resize(ih.count);
    std::memcpy(slots.data(), b.data() + sizeof(ih), ih.count * sizeof(IndexSlot));
    return slots;
}

int epochsFor(int minutes) { return minutes * 60 / static_cast<int>(kEpochSec); }

} // namespace

TEST(Session, StartWritesAPlaceholderHeader)
{
    ServiceHarness h;
    h.peer.startTracking();

    NightView v(h.read(kCurrentFile));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.dateKey, kBedDate);
    EXPECT_EQ(v.hdr.bedEpoch, static_cast<uint32_t>(kBed));
    EXPECT_EQ(v.hdr.epochCount, 0);
    EXPECT_EQ(v.hdr.wakeEpoch, 0u);
    EXPECT_TRUE(v.epochs.empty());
}

TEST(Session, DateKeyIsTheLocalDateOfOnsetEvenAfterMidnight)
{
    ServiceHarness h(kBed + 90 * 60);  // 00:30 the next day
    h.peer.startTracking();
    EXPECT_EQ(NightView(h.read(kCurrentFile)).hdr.dateKey, 20260916u);
}

TEST(Session, ClosedNightIsArchivedIndexedAndExported)
{
    ServiceHarness h;
    h.peer.startTracking();
    runNight(h, epochsFor(200), 60);
    h.peer.stopTracking();

    EXPECT_FALSE(h.peer.tracking());
    EXPECT_FALSE(h.exists(kCurrentFile));
    ASSERT_TRUE(h.exists(dateFile(kBedDate)));
    EXPECT_EQ(h.read(dateFile(kBedDate)), h.read(kLastFile));

    NightView v(h.read(kLastFile));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, epochsFor(200));
    EXPECT_EQ(v.epochs.size(), static_cast<size_t>(epochsFor(200)));
    EXPECT_EQ(v.hdr.totalMin, 200);
    EXPECT_EQ(v.hdr.wakeEpoch, v.hdr.bedEpoch + 200 * 60);
    EXPECT_EQ(v.hdr.awakeMin + v.hdr.lightMin + v.hdr.deepMin, 200);
    EXPECT_EQ(v.hdr.hrMin, 60);
    EXPECT_EQ(v.hdr.hrAvg, 60);
    EXPECT_EQ(v.hdr.hrMax, 60);
    EXPECT_EQ(v.hdr.hrCoverage, 100);
    EXPECT_EQ(v.hdr.flags, 0);

    auto idx = readIndex(h);
    ASSERT_EQ(idx.size(), 1u);
    EXPECT_EQ(idx[0].dateKey, kBedDate);
    EXPECT_EQ(idx[0].bedMin, 23 * 60);
    EXPECT_EQ(idx[0].wakeMin, 2 * 60 + 20);  // 23:00 + 200 min
    EXPECT_EQ(idx[0].totalMin, 200);
    EXPECT_EQ(idx[0].hrAvg, 60);

    const char* fitPath = "Activity/202609/activity_20260915T230000.fit";
    ASSERT_TRUE(h.exists(fitPath));
    std::string raw = h.read(fitPath);
    std::vector<uint8_t> bytes(raw.begin(), raw.end());
    testfit::FitReader fit(bytes);
    ASSERT_TRUE(fit.ok());
    EXPECT_TRUE(fit.crcValid());
    auto recs = fit.withGlobal(SDK::Fit::mesgNum(SDK::Fit::MesgNum::Record));
    EXPECT_EQ(recs.size(), static_cast<size_t>(epochsFor(200)));
}

TEST(Session, HeaderHrRangeIsP5ToP95OfEpochHr)
{
    ServiceHarness h;
    h.peer.startTracking();
    // Epoch HRs sweep 50..89 and back in 3 bpm steps (under the spike
    // guard's jump limit); every 30th epoch carries a motion event.
    std::vector<uint8_t> hrs;
    for (int i = 0; i < epochsFor(200); ++i) {
        uint8_t bpm = static_cast<uint8_t>(50 + std::abs((i * 3) % 78 - 39));
        hrs.push_back(bpm);
        h.epoch(i % 30 == 0 ? 1 : 0, {bpm});
    }
    h.peer.stopTracking();

    std::sort(hrs.begin(), hrs.end());
    size_t n = hrs.size();
    unsigned sum = 0;
    for (uint8_t b : hrs) sum += b;

    NightView v(h.read(kLastFile));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.hrMin, hrs[(5 * (n - 1)) / 100]);
    EXPECT_EQ(v.hdr.hrMax, hrs[(95 * (n - 1)) / 100]);
    EXPECT_EQ(v.hdr.hrAvg, sum / n);
}

TEST(Session, ShortSessionIsDiscarded)
{
    ServiceHarness h;
    h.peer.startTracking();
    runBareNight(h, epochsFor(kMinSaveMin) - 1);
    h.peer.stopTracking();

    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(dateFile(kBedDate)));
    EXPECT_FALSE(h.exists(kLastFile));
    EXPECT_FALSE(h.exists(kIndexFile));
}

TEST(Session, SessionAtTheMinimumLengthIsKept)
{
    ServiceHarness h;
    h.peer.startTracking();
    runBareNight(h, epochsFor(kMinSaveMin));
    h.peer.stopTracking();
    EXPECT_TRUE(h.exists(dateFile(kBedDate)));
}

TEST(Session, MotionlessStretchOfTwoHoursIsDiscarded)
{
    // The 2026-09-05 bedside-table capture: long, "worn", never moved.
    ServiceHarness h;
    h.peer.startTracking();
    h.epoch(1);
    for (int i = 0; i < kMaxStillEpochs; ++i) {
        h.epoch(0);
    }
    runBareNight(h, epochsFor(120));
    h.peer.stopTracking();
    EXPECT_FALSE(h.exists(dateFile(kBedDate)));
}

TEST(Session, StillStretchJustUnderTwoHoursIsKept)
{
    ServiceHarness h;
    h.peer.startTracking();
    h.epoch(1);
    for (int i = 0; i < kMaxStillEpochs - 1; ++i) {
        h.epoch(0);
    }
    runBareNight(h, epochsFor(120));
    h.peer.stopTracking();
    EXPECT_TRUE(h.exists(dateFile(kBedDate)));
}

TEST(Session, RetrackedDateReplacesTheEarlierNight)
{
    ServiceHarness h;
    h.peer.startTracking();
    runBareNight(h, epochsFor(190));
    h.peer.stopTracking();

    HostClock::set(kBed + 30 * 60);  // same evening, later start
    h.peer.startTracking();
    runBareNight(h, epochsFor(240));
    h.peer.stopTracking();

    auto idx = readIndex(h);
    ASSERT_EQ(idx.size(), 1u);
    EXPECT_EQ(idx[0].totalMin, 240);
    EXPECT_EQ(NightView(h.read(dateFile(kBedDate))).hdr.totalMin, 240);
}

TEST(Session, IndexKeepsTheNewestFourteenNightsNewestFirst)
{
    ServiceHarness h;
    for (int d = 0; d < kMaxNights + 2; ++d) {
        HostClock::set(kBed + d * 86400);
        h.peer.startTracking();
        runBareNight(h, epochsFor(kMinSaveMin));
        h.peer.stopTracking();
    }

    auto idx = readIndex(h);
    ASSERT_EQ(idx.size(), static_cast<size_t>(kMaxNights));
    EXPECT_EQ(idx.front().dateKey, 20260930u);  // 16 nights: 09-15 .. 09-30
    EXPECT_EQ(idx.back().dateKey, 20260917u);   // 09-15 and 09-16 fell off
    for (size_t i = 1; i < idx.size(); ++i) {
        EXPECT_GT(idx[i - 1].dateKey, idx[i].dateKey);
    }
}

TEST(Session, CorruptIndexIsRebuiltFromScratch)
{
    ServiceHarness h;
    h.k.fileSystem.seedFile(kIndexFile, "garbage-not-an-index");
    h.peer.startTracking();
    runBareNight(h, epochsFor(kMinSaveMin));
    h.peer.stopTracking();

    auto idx = readIndex(h);
    ASSERT_EQ(idx.size(), 1u);
    EXPECT_EQ(idx[0].dateKey, kBedDate);
}

// ---- rules evaluated on the poll loop (closeEpochsIfDue) -----------------

namespace {

struct Loop : ::testing::Test {
    ServiceHarness h;
    ServiceTestPeer& p = h.peer;

    // One epoch through the service's own boundary logic.
    void tick(uint8_t movement)
    {
        p.motion(movement);
        h.advanceSec(kEpochSec);
        p.closeEpochsIfDue();
    }
};

} // namespace

TEST_F(Loop, SustainedMotionAfterRealSleepAutoWakes)
{
    p.startTracking();
    for (int i = 0; i < epochsFor(200); ++i) {
        tick(i % 30 == 0 ? 1 : 0);
        ASSERT_TRUE(p.tracking()) << "woke early at epoch " << i;
    }
    for (int i = 0; i < kWakeMinActiveEpochs - 1; ++i) {
        tick(1);
        ASSERT_TRUE(p.tracking());
    }
    tick(1);  // 16th active epoch in the trailing 20
    EXPECT_FALSE(p.tracking());
    EXPECT_EQ(NightView(h.read(dateFile(kBedDate))).hdr.flags, Flags::kAutoWake);
}

TEST_F(Loop, NoAutoWakeWithoutRealStillnessFirst)
{
    p.startTracking();
    // Restless from the start: never a quiet epoch, so never "slept".
    for (int i = 0; i < epochsFor(120); ++i) {
        tick(1);
    }
    EXPECT_TRUE(p.tracking());
}

TEST_F(Loop, NoAutoWakeDuringTheSettleInGrace)
{
    p.startTracking();
    for (int i = 0; i < kWakeMinQuietEpochs; ++i) {
        tick(0);  // 30 min of stillness
    }
    for (int i = 0; i < kWakeWindowEpochs; ++i) {
        tick(1);  // up again at 40 min: inside the 60 min grace
    }
    EXPECT_TRUE(p.tracking());
}

TEST_F(Loop, UnwornForThirtyMinutesAborts)
{
    p.startTracking();
    for (int i = 0; i < epochsFor(200); ++i) {
        tick(i % 30 == 0 ? 1 : 0);
    }
    p.setUnwornSinceMs(h.k.system.nowMs);
    for (int i = 0; i < epochsFor(kUnwornAbortSec / 60) - 1; ++i) {
        tick(0);
        ASSERT_TRUE(p.tracking());
    }
    tick(0);
    EXPECT_FALSE(p.tracking());
    EXPECT_EQ(NightView(h.read(dateFile(kBedDate))).hdr.flags, Flags::kAbortedUnworn);
}

TEST_F(Loop, CriticalBatteryAborts)
{
    p.startTracking();
    for (int i = 0; i < epochsFor(200); ++i) {
        tick(i % 30 == 0 ? 1 : 0);
    }
    p.setBatteryPct(kBatteryAbortPct + 1);
    tick(0);
    ASSERT_TRUE(p.tracking());
    p.setBatteryPct(kBatteryAbortPct);
    tick(0);
    EXPECT_FALSE(p.tracking());
    EXPECT_EQ(NightView(h.read(dateFile(kBedDate))).hdr.flags, Flags::kAbortedBattery);
}

TEST_F(Loop, QuietWornEveningAutoStartsWithBackdatedBed)
{
    p.setWorn(true);
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    for (int i = 0; i < 10; ++i) {
        tick(5);  // moving about
    }
    for (int i = 0; i < kOnsetMinQuietEpochs - 1; ++i) {
        tick(0);
        ASSERT_FALSE(p.tracking());
    }
    tick(0);  // 22 quiet of the trailing 24
    ASSERT_TRUE(p.tracking());

    // Bed backdated to just after the last significant motion.
    std::time_t now = HostClock::now();
    EXPECT_EQ(p.bedEpoch(), now - kOnsetMinQuietEpochs * static_cast<std::time_t>(kEpochSec));
    // Backfilled as LIGHT (part already flushed: the buffer holds 20).
    EXPECT_EQ(p.flushedEpochs() + p.bufferedEpochs(), kOnsetMinQuietEpochs);
    p.flush();
    NightView v(h.read(kCurrentFile));
    ASSERT_EQ(v.epochs.size(), static_cast<size_t>(kOnsetMinQuietEpochs));
    for (const auto& e : v.epochs) {
        EXPECT_EQ(e.stage(), Stage::LIGHT);
        EXPECT_EQ(e.hrBpm(), 0);
    }
}

TEST_F(Loop, NoAutoStartOutsideTheArmingWindow)
{
    HostClock::set(kBed - 8 * 3600);  // 15:00
    p.setWorn(true);
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    for (int i = 0; i < kOnsetRingEpochs; ++i) {
        tick(0);
    }
    EXPECT_FALSE(p.tracking());
}

TEST_F(Loop, NoAutoStartWhenNotWorn)
{
    p.setWorn(false);
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    for (int i = 0; i < kOnsetRingEpochs; ++i) {
        tick(0);
    }
    EXPECT_FALSE(p.tracking());
}
