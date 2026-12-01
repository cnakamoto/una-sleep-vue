// Session lifecycle (ADR-0007): placeholder header, close -> archive/
// last/index/FIT, the worn-time discard rule, the night index ring, and
// the recording window's start, end, overrun and manual overrides.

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

// A plausible night: steady HR, one motion event every 30 epochs so no
// stretch is still long enough to be taken for an unworn watch.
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
    EXPECT_FALSE(v.slp1);
    EXPECT_EQ(v.hdr.dateKey, kBedDate);
    EXPECT_EQ(v.hdr.sessionStart, static_cast<uint32_t>(kBed));
    EXPECT_EQ(v.hdr.sessionEnd, 0u);
    EXPECT_EQ(v.hdr.sleepStart, 0u);
    EXPECT_EQ(v.hdr.epochCount, 0);
    EXPECT_EQ(v.hdr.headerSize, sizeof(SessionHeader));
    EXPECT_EQ(v.hdr.flags, 0);
    EXPECT_TRUE(v.epochs.empty());
}

TEST(Session, ManualStartIsFlaggedInThePlaceholder)
{
    ServiceHarness h;
    h.peer.startTracking(/*manual=*/true);
    EXPECT_EQ(NightView(h.read(kCurrentFile)).hdr.flags, Flags::kManual);
}

TEST(Session, NightIsDatedByTheWindowStartEvenAfterMidnight)
{
    ServiceHarness h(kBed + 90 * 60);  // 00:30 the next day, window from 21:00
    h.peer.startTracking();
    EXPECT_EQ(NightView(h.read(kCurrentFile)).hdr.dateKey, kBedDate);
    EXPECT_EQ(h.peer.closeAt(), kBed + 10 * 3600);  // 09:00
}

TEST(Session, ManualStartOutsideTheWindowEndsWithTheNextWindow)
{
    ServiceHarness h(kBed - 8 * 3600);  // 15:00
    h.peer.startTracking(true);
    EXPECT_EQ(NightView(h.read(kCurrentFile)).hdr.dateKey, kBedDate);
    EXPECT_EQ(h.peer.closeAt(), kBed + 10 * 3600);  // tomorrow 09:00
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

    // Asleep throughout: the period is the whole session.
    NightView v(h.read(kLastFile));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, epochsFor(200));
    EXPECT_EQ(v.epochs.size(), static_cast<size_t>(epochsFor(200)));
    EXPECT_EQ(v.hdr.sessionEnd, v.hdr.sessionStart + 200 * 60);
    EXPECT_EQ(v.hdr.sleepStart, v.hdr.sessionStart);
    EXPECT_EQ(v.hdr.sleepEnd, v.hdr.sessionEnd);
    EXPECT_EQ(v.hdr.totalMin, 200);
    EXPECT_EQ(v.hdr.wornMin, 200);
    EXPECT_EQ(v.hdr.awakeMin + v.hdr.lightMin + v.hdr.deepMin, 200);
    EXPECT_EQ(v.hdr.remMin, 0);
    EXPECT_EQ(v.hdr.hrMin, 60);
    EXPECT_EQ(v.hdr.hrAvg, 60);
    EXPECT_EQ(v.hdr.hrMax, 60);
    EXPECT_EQ(v.hdr.hrCoverage, 100);
    EXPECT_EQ(v.hdr.flags, 0);
    EXPECT_EQ(v.hdr.trailerOffset, 0u);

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

    // The probe trail marks every epoch boundary, last one "B,<t>,399".
    std::string prb = h.read("prb_20260915.csv");
    EXPECT_EQ(static_cast<int>(std::count(prb.begin(), prb.end(), 'B')), epochsFor(200));
    EXPECT_NE(prb.find(",399\n"), std::string::npos);
}

TEST(Session, PeriodLeavesOutTheEveningAndTheMorning)
{
    ServiceHarness h;
    h.peer.startTracking();
    for (int i = 0; i < epochsFor(60); ++i) {
        h.epoch(4, {75});                    // up and about
    }
    runNight(h, epochsFor(240), 60);         // asleep
    for (int i = 0; i < epochsFor(30); ++i) {
        h.epoch(4, {80});                    // up again
    }
    h.peer.stopTracking();

    NightView v(h.read(kLastFile));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.epochCount, epochsFor(330));
    EXPECT_EQ(v.hdr.wornMin, 330);
    EXPECT_EQ(v.hdr.sleepStart, kBed + 60 * 60);
    EXPECT_EQ(v.hdr.sleepEnd, kBed + 300 * 60);
    EXPECT_EQ(v.hdr.totalMin, 240);
    EXPECT_EQ(v.hdr.awakeMin, 0);
    EXPECT_EQ(v.hdr.hrMin, 60);  // the evening's 75 and morning's 80 don't count
    EXPECT_EQ(v.hdr.hrMax, 60);

    // Index and FIT carry the period, not the session.
    auto idx = readIndex(h);
    ASSERT_EQ(idx.size(), 1u);
    EXPECT_EQ(idx[0].bedMin, 0);              // 00:00
    EXPECT_EQ(idx[0].wakeMin, 4 * 60);        // 04:00
    EXPECT_EQ(idx[0].totalMin, 240);
    const char* fitPath = "Activity/202609/activity_20260916T000000.fit";
    ASSERT_TRUE(h.exists(fitPath));
    std::string raw = h.read(fitPath);
    std::vector<uint8_t> bytes(raw.begin(), raw.end());
    testfit::FitReader fit(bytes);
    ASSERT_TRUE(fit.ok());
    EXPECT_EQ(fit.withGlobal(SDK::Fit::mesgNum(SDK::Fit::MesgNum::Record)).size(),
              static_cast<size_t>(epochsFor(240)));
}

TEST(Session, WornNightWithoutSleepIsKeptWithNoPeriod)
{
    ServiceHarness h;
    h.peer.startTracking();
    for (int i = 0; i < epochsFor(200); ++i) {
        h.epoch(1, {70});  // restless all night: never 22 quiet of 24
    }
    h.peer.stopTracking();

    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.sleepStart, 0u);
    EXPECT_EQ(v.hdr.sleepEnd, 0u);
    EXPECT_EQ(v.hdr.totalMin, 0);
    EXPECT_EQ(v.hdr.hrAvg, 0);
    EXPECT_EQ(v.hdr.wornMin, 200);
    EXPECT_FALSE(h.exists("Activity/202609/activity_20260915T230000.fit"));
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

TEST(Session, SessionWornUnderThreeHoursIsDiscarded)
{
    ServiceHarness h;
    h.peer.startTracking();
    runBareNight(h, epochsFor(kMinWornMin) - 1);
    h.peer.stopTracking();

    EXPECT_FALSE(h.exists(kCurrentFile));
    EXPECT_FALSE(h.exists(dateFile(kBedDate)));
    EXPECT_FALSE(h.exists(kLastFile));
    EXPECT_FALSE(h.exists(kIndexFile));
}

TEST(Session, SessionWornThreeHoursIsKept)
{
    ServiceHarness h;
    h.peer.startTracking();
    runBareNight(h, epochsFor(kMinWornMin));
    h.peer.stopTracking();
    EXPECT_TRUE(h.exists(dateFile(kBedDate)));
}

TEST(Session, UnwornTimeDoesNotCountTowardTheThreeHours)
{
    ServiceHarness h;
    h.peer.startTracking();
    runBareNight(h, epochsFor(150));
    for (int i = 0; i < epochsFor(60); ++i) {
        h.peer.setEpochWorn(false);
        h.epoch(0);
    }
    h.peer.stopTracking();
    EXPECT_FALSE(h.exists(dateFile(kBedDate)));  // 210 min recorded, 150 worn
}

TEST(Session, MotionlessTwoHoursCountAsUnworn)
{
    // The 2026-09-05 bedside-table capture: "worn", never moved.
    ServiceHarness h;
    h.peer.startTracking();
    runNight(h, epochsFor(200), 60);
    h.epoch(1, {60});  // last movement on the wrist
    for (int i = 0; i < kMaxStillEpochs; ++i) {
        h.epoch(0, {48});
    }
    h.peer.stopTracking();

    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.wornMin, 200);
    for (int i = epochsFor(200) + 1; i < static_cast<int>(v.epochs.size()); ++i) {
        ASSERT_TRUE(v.epochs[i].unworn()) << i;
        ASSERT_EQ(v.epochs[i].hrBpm(), 0) << i;
    }
    EXPECT_EQ(v.hdr.hrMin, 60);  // the table's 48 bpm is gone
}

TEST(Session, StillStretchJustUnderTwoHoursStaysWorn)
{
    ServiceHarness h;
    h.peer.startTracking();
    h.epoch(1);
    for (int i = 0; i < kMaxStillEpochs - 1; ++i) {
        h.epoch(0);
    }
    runBareNight(h, epochsFor(60));
    h.peer.stopTracking();
    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.wornMin, v.hdr.epochCount * kEpochSec / 60);
}

TEST(Session, RetrackedDateReplacesTheEarlierNight)
{
    ServiceHarness h;
    h.peer.startTracking();
    runBareNight(h, epochsFor(190));
    h.peer.stopTracking(Flags::kManual);

    HostClock::set(kBed + 30 * 60);  // same evening, started again by hand
    h.peer.startTracking(true);
    runBareNight(h, epochsFor(240));
    h.peer.stopTracking(Flags::kManual);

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
        runBareNight(h, epochsFor(kMinWornMin));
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
    runBareNight(h, epochsFor(kMinWornMin));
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

    // One epoch through the service's own boundary logic, worn: a steady
    // HR sample unless bpm is 0 (the optical sensor reading nothing).
    void tick(uint8_t movement, uint8_t bpm = 60)
    {
        p.motion(movement);
        if (bpm > 0) {
            p.hr(bpm);
        }
        h.advanceSec(kEpochSec);
        p.closeEpochsIfDue();
    }
};

} // namespace

// Default window 21:00-09:00. kMorning: 05:00, four hours before its end.
constexpr std::time_t kMorning = kBed + 6 * 3600;
constexpr std::time_t kWindowEnd = kBed + 10 * 3600;

TEST_F(Loop, WindowOpeningStartsTheRecording)
{
    HostClock::set(kBed - 2 * 3600 - 60);  // 20:59
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    tick(0);  // 20:59:30
    EXPECT_FALSE(p.tracking());
    tick(0);  // 21:00:00
    ASSERT_TRUE(p.tracking());
    NightView v(h.read(kCurrentFile));
    EXPECT_EQ(v.hdr.dateKey, kBedDate);
    EXPECT_EQ(v.hdr.sessionStart, static_cast<uint32_t>(kBed - 2 * 3600));
    EXPECT_EQ(v.hdr.flags, 0);

    // The first epoch is 30 s like every other, so epoch i still covers
    // sessionStart + i*30 (v0.9.0 auto-start opened with a 60 s epoch).
    for (int i = 0; i < 3; ++i) {
        tick(0);
    }
    EXPECT_EQ(p.flushedEpochs() + p.bufferedEpochs(), 3);
}

TEST_F(Loop, NothingRecordsOutsideTheWindow)
{
    HostClock::set(kBed - 8 * 3600);  // 15:00
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    for (int i = 0; i < epochsFor(120); ++i) {
        tick(0);
    }
    EXPECT_FALSE(p.tracking());
}

TEST_F(Loop, BootInsideTheWindowStartsRightAway)
{
    HostClock::set(kBed + 3 * 3600);  // 02:00
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    tick(0);
    ASSERT_TRUE(p.tracking());
    EXPECT_EQ(NightView(h.read(kCurrentFile)).hdr.dateKey, kBedDate);
}

TEST_F(Loop, SettingsFileMovesTheWindow)
{
    h.k.fileSystem.seedFile(kSettingsFile,
        R"({"v":1,"windowStartMin":1320,"windowEndMin":480})");  // 22:00-08:00
    HostClock::set(kBed - 3600 - 60);  // 21:59
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    tick(0);
    EXPECT_FALSE(p.tracking());
    EXPECT_EQ(p.windowStartMin(), 22 * 60);
    EXPECT_EQ(p.windowEndMin(), 8 * 60);
    tick(0);  // 22:00
    ASSERT_TRUE(p.tracking());
    EXPECT_EQ(p.closeAt(), kBed + 9 * 3600);  // 08:00
}

TEST_F(Loop, SettingsOutsideFourToSixteenHoursAreIgnored)
{
    h.k.fileSystem.seedFile(kSettingsFile,
        R"({"v":1,"windowStartMin":1320,"windowEndMin":1380})");  // 1 h
    p.loadSettings();
    EXPECT_EQ(p.windowStartMin(), kWindowStartDefaultMin);
    EXPECT_EQ(p.windowEndMin(), kWindowEndDefaultMin);

    h.k.fileSystem.seedFile(kSettingsFile, "{not json");
    p.loadSettings();
    EXPECT_EQ(p.windowStartMin(), kWindowStartDefaultMin);
}

TEST_F(Loop, AwakeAtTheWindowEndClosesAtTheEnd)
{
    HostClock::set(kMorning);
    p.startTracking();
    for (int i = 0; i < epochsFor(220); ++i) {
        tick(i % 30 == 0 ? 1 : 0);
    }
    for (int i = 0; i < epochsFor(20) - 1; ++i) {
        tick(2);  // up from 08:40
        ASSERT_TRUE(p.tracking()) << i;
    }
    tick(2);  // 09:00
    EXPECT_FALSE(p.tracking());
    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.sessionEnd, static_cast<uint32_t>(kWindowEnd));
    EXPECT_EQ(v.hdr.flags, 0);
}

TEST_F(Loop, StillAsleepAtTheWindowEndRecordsOnUntilWake)
{
    HostClock::set(kMorning);
    p.startTracking();
    for (int i = 0; i < epochsFor(270); ++i) {
        tick(i % 30 == 0 ? 1 : 0);  // asleep until 09:30
        ASSERT_TRUE(p.tracking()) << i;
    }
    for (int i = 0; i < kWakeMinActiveEpochs - 1; ++i) {
        tick(1);
        ASSERT_TRUE(p.tracking());
    }
    tick(1);  // 16th active epoch in the trailing 20
    EXPECT_FALSE(p.tracking());
    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.flags, Flags::kAutoWake);
    EXPECT_GT(v.hdr.sessionEnd, static_cast<uint32_t>(kWindowEnd));
    EXPECT_EQ(v.hdr.sleepEnd, kWindowEnd + 30 * 60);  // the first active epoch
}

// 2026-11-25: on the charger from 08:29, the watch never reported
// TOUCH_DETECT off the wrist (no T rows in prb_20261125.csv), so "worn,
// no motion" read as asleep and the night ran on past 09:00 until the USB
// mount stopped the app. Ten minutes without an accepted HR sample means
// off the wrist for the wake rule.
TEST_F(Loop, WatchOnTheChargerAtTheWindowEndCloses)
{
    HostClock::set(kMorning);
    p.startTracking();
    for (int i = 0; i < epochsFor(210); ++i) {
        tick(i % 30 == 0 ? 1 : 0);  // asleep until 08:30
    }
    for (int i = 0; i < epochsFor(30) - 1; ++i) {
        tick(0, 0);  // on the charger: still, touch silent, no HR
        ASSERT_TRUE(p.tracking()) << i;
    }
    tick(0, 0);  // 09:00
    EXPECT_FALSE(p.tracking());
    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.sessionEnd, static_cast<uint32_t>(kWindowEnd));
    EXPECT_EQ(v.hdr.flags, 0);
}

TEST_F(Loop, ChargerDuringTheOverrunEndsIt)
{
    HostClock::set(kMorning);
    p.startTracking();
    for (int i = 0; i < epochsFor(250); ++i) {
        tick(i % 30 == 0 ? 1 : 0);  // asleep until 09:10
        ASSERT_TRUE(p.tracking()) << i;
    }
    for (int i = 0; i < kOffWristNoHrEpochs - 1; ++i) {
        tick(0, 0);
        ASSERT_TRUE(p.tracking()) << i;
    }
    tick(0, 0);  // the tenth minute without HR
    EXPECT_FALSE(p.tracking());
    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.flags, Flags::kAutoWake);
}

// The worst morning dropout on any recorded night is 5 epochs
// (2026-11-14); a short gap must not end a night still asleep.
TEST_F(Loop, ShortHrDropoutKeepsTheOverrun)
{
    HostClock::set(kMorning);
    p.startTracking();
    for (int i = 0; i < epochsFor(235); ++i) {
        tick(i % 30 == 0 ? 1 : 0);
    }
    for (int i = 0; i < kOffWristNoHrEpochs - 1; ++i) {
        tick(0, 0);  // 08:55 to 09:04:30, no HR
    }
    for (int i = 0; i < epochsFor(20); ++i) {
        tick(0);
        ASSERT_TRUE(p.tracking()) << i;
    }
}

TEST_F(Loop, OverrunStopsTwoHoursPastTheWindow)
{
    HostClock::set(kMorning);
    p.startTracking();
    for (int i = 0; i < epochsFor(240 + kOverrunMaxMin) - 1; ++i) {
        tick(i % 30 == 0 ? 1 : 0);
        ASSERT_TRUE(p.tracking()) << i;
    }
    tick(0);  // 11:00
    EXPECT_FALSE(p.tracking());
    NightView v(h.read(dateFile(kBedDate)));
    ASSERT_TRUE(v.ok);
    EXPECT_EQ(v.hdr.flags, Flags::kOverrunCap);
    EXPECT_EQ(v.hdr.sessionEnd, kWindowEnd + kOverrunMaxMin * 60);
}

TEST_F(Loop, ManualStopIsNotUndoneByTheWindow)
{
    p.startTracking();  // 23:00, inside the window
    for (int i = 0; i < epochsFor(200); ++i) {
        tick(i % 30 == 0 ? 1 : 0);
    }
    p.stopTracking(Flags::kManual);
    ASSERT_FALSE(p.tracking());
    EXPECT_EQ(NightView(h.read(dateFile(kBedDate))).hdr.flags, Flags::kManual);
    for (int i = 0; i < epochsFor(60); ++i) {
        tick(0);
    }
    EXPECT_FALSE(p.tracking());
}

namespace {

std::string archivedNight(std::time_t start, std::time_t end)
{
    SessionHeader hdr{};
    std::memcpy(hdr.magic, "SLP2", 4);
    hdr.dateKey = kBedDate;
    hdr.sessionStart = static_cast<uint32_t>(start);
    hdr.sessionEnd = static_cast<uint32_t>(end);
    hdr.headerSize = sizeof(SessionHeader);
    return std::string(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
}

} // namespace

TEST_F(Loop, RecordedNightIsNotRestartedAfterAReboot)
{
    // Booted at 01:00 with tonight's night already archived (stopped by
    // hand at 00:30): the window stays done.
    h.k.fileSystem.seedFile(dateFile(kBedDate), archivedNight(kBed - 7200, kBed + 5400));
    HostClock::set(kBed + 2 * 3600);
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    tick(0);
    EXPECT_FALSE(p.tracking());
}

TEST_F(Loop, DaytimeNapDoesNotBlockTheNight)
{
    // A nap filed under today's date, ended before the window opened.
    h.k.fileSystem.seedFile(dateFile(kBedDate), archivedNight(kBed - 10 * 3600, kBed - 6 * 3600));
    p.setNextEpochCloseMs(h.k.system.nowMs + kEpochSec * 1000);
    tick(0);
    EXPECT_TRUE(p.tracking());
}

TEST_F(Loop, UnwornEpochsAreMarkedAndNeverAbort)
{
    p.startTracking();
    for (int i = 0; i < epochsFor(200); ++i) {
        tick(i % 30 == 0 ? 1 : 0);
    }
    p.setWorn(false);
    p.setEpochWorn(false);
    for (int i = 0; i < epochsFor(90); ++i) {
        tick(0);
        ASSERT_TRUE(p.tracking()) << i;
    }
    p.flush();
    NightView v(h.read(kCurrentFile));
    ASSERT_EQ(v.epochs.size(), static_cast<size_t>(epochsFor(290)));
    for (int i = epochsFor(200); i < epochsFor(290); ++i) {
        ASSERT_TRUE(v.epochs[i].unworn()) << i;
    }
    EXPECT_FALSE(v.epochs[epochsFor(200) - 1].unworn());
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

// 2026-11-12/13 (prb_20261112/13.csv): after a low-battery abort the watch
// was charged, yet both following sessions closed with kAbortedBattery in
// the same second they opened, before any battery sample (no C line).
// The battery level is only read while tracking, so the abort check saw
// the previous session's critical reading. A new session must judge the
// battery on its own fresh sample.
TEST_F(Loop, StaleBatteryReadingDoesNotAbortTheNextSession)
{
    p.startTracking();
    tick(0);
    p.setBatteryPct(kBatteryAbortPct);
    tick(0);
    ASSERT_FALSE(p.tracking());

    // Charged during the day; no sample arrives until the sensor reports.
    h.advanceSec(12 * 3600);
    p.startTracking(true);
    for (int i = 0; i < 10; ++i) {
        tick(0);
        ASSERT_TRUE(p.tracking()) << i;
    }

    // A fresh critical reading still aborts.
    p.setBatteryPct(kBatteryAbortPct);
    tick(0);
    EXPECT_FALSE(p.tracking());
}
