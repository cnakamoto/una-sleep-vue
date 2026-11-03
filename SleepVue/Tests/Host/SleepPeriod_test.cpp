// Close-time sleep-period pass (SleepPeriod.hpp, ADR-0007): detection
// over a whole recording window, restaging anchored at sleep onset, the
// period totals, and the still-watch heuristic.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "SleepPeriod.hpp"
#include "ServiceTestPeer.hpp"

using namespace Sleep;
using namespace Sleep::Config;
namespace P = Sleep::Period;

namespace {

int epochsFor(int minutes) { return minutes * 60 / static_cast<int>(kEpochSec); }

struct Night {
    std::vector<EpochRecord> r;

    Night& add(int epochs, uint8_t movement, uint8_t hr = 60)
    {
        for (int i = 0; i < epochs; ++i) {
            r.push_back({EpochRecord::pack(Stage::LIGHT, movement, hr, 0, 25, false)});
        }
        return *this;
    }
    // Asleep: one motion event every 30 epochs, mid-way through each.
    Night& sleep(int epochs, uint8_t hr = 60)
    {
        for (int i = 0; i < epochs; ++i) {
            r.push_back({EpochRecord::pack(Stage::LIGHT, i % 30 == 15 ? 1 : 0, hr, 0, 25, false)});
        }
        return *this;
    }
    Night& unworn(int epochs)
    {
        for (int i = 0; i < epochs; ++i) {
            r.push_back({EpochRecord::packUnworn()});
        }
        return *this;
    }
    P::Span detect() const { return P::detect(r.data(), static_cast<uint16_t>(r.size())); }
};

} // namespace

TEST(SleepPeriod, NothingRecordedMeansNoPeriod)
{
    EXPECT_TRUE(P::detect(nullptr, 0).empty());
}

TEST(SleepPeriod, AsleepThroughoutIsTheWholeSession)
{
    Night n;
    n.sleep(epochsFor(300));
    P::Span p = n.detect();
    EXPECT_EQ(p.start, 0);
    EXPECT_EQ(p.end, epochsFor(300));
}

TEST(SleepPeriod, EveningAndMorningAreLeftOut)
{
    Night n;
    n.add(epochsFor(90), 4).sleep(epochsFor(420)).add(epochsFor(40), 3);
    P::Span p = n.detect();
    EXPECT_EQ(p.start, epochsFor(90));        // just after the last movement >= 2
    EXPECT_EQ(p.end, epochsFor(90 + 420));    // the first active epoch of the wake window
}

TEST(SleepPeriod, OnsetBackdatesAtMostThirtyMinutes)
{
    // Restless-but-light (movement 1) for an hour before sleep: the onset
    // rule needs quiet, and the backdate stops after 60 epochs.
    Night n;
    n.add(epochsFor(30), 4).add(epochsFor(60), 1).add(epochsFor(200), 0);
    P::Span p = n.detect();
    // Onset fires on the 22nd quiet epoch; backdated 60 epochs from there.
    EXPECT_EQ(p.start, epochsFor(90) + 22 - kBackfillMaxEpochs);
}

TEST(SleepPeriod, ShortDozeBeforeBedDoesNotOpenThePeriod)
{
    Night n;
    n.add(epochsFor(30), 4).sleep(epochsFor(40)).add(epochsFor(60), 4)
     .sleep(epochsFor(400)).add(epochsFor(30), 4);
    P::Span p = n.detect();
    EXPECT_EQ(p.start, epochsFor(130));
}

TEST(SleepPeriod, NightWakingStaysInsideOnePeriod)
{
    Night n;
    n.add(epochsFor(30), 4).sleep(epochsFor(200)).add(epochsFor(40), 4)
     .sleep(epochsFor(200)).add(epochsFor(30), 4);
    P::Span p = n.detect();
    EXPECT_EQ(p.start, epochsFor(30));
    EXPECT_EQ(p.end, epochsFor(470));
}

TEST(SleepPeriod, ShortDozeAfterTheAlarmDoesNotExtendIt)
{
    Night n;
    n.sleep(epochsFor(400)).add(epochsFor(30), 4).sleep(epochsFor(40)).add(epochsFor(30), 4);
    P::Span p = n.detect();
    // Wake is the first active epoch of the trailing wake window — here
    // the last sleep twitch (epoch 795), inside it.
    EXPECT_EQ(p.end, epochsFor(400) - 5);
}

TEST(SleepPeriod, TakingTheWatchOffEndsIt)
{
    Night n;
    n.sleep(epochsFor(400)).unworn(epochsFor(120));
    P::Span p = n.detect();
    EXPECT_EQ(p.end, epochsFor(400) - 5);  // see ShortDozeAfterTheAlarm...
}

TEST(SleepPeriod, RestlessNightHasNoPeriod)
{
    Night n;
    n.add(epochsFor(400), 1);
    EXPECT_TRUE(n.detect().empty());
}

TEST(SleepPeriod, StillStretchesOfTwoHoursBecomeUnworn)
{
    Night n;
    n.add(1, 1).add(kMaxStillEpochs - 1, 0).add(1, 1).add(kMaxStillEpochs, 0).add(1, 1);
    P::markStillAsUnworn(n.r.data(), static_cast<uint16_t>(n.r.size()));
    EXPECT_FALSE(n.r[1].unworn());
    EXPECT_FALSE(n.r[kMaxStillEpochs - 1].unworn());
    EXPECT_FALSE(n.r[kMaxStillEpochs].unworn());
    EXPECT_TRUE(n.r[kMaxStillEpochs + 1].unworn());
    EXPECT_TRUE(n.r[2 * kMaxStillEpochs].unworn());
    EXPECT_FALSE(n.r.back().unworn());
    EXPECT_EQ(n.r[kMaxStillEpochs + 1].hrBpm(), 0);
}

TEST(SleepPeriod, TotalsCountOnlyWornPeriodEpochs)
{
    Night n;
    n.add(epochsFor(60), 4, 90).sleep(epochsFor(100), 60).unworn(epochsFor(20))
     .sleep(epochsFor(100), 64).add(epochsFor(30), 4, 95);
    P::Span p{static_cast<uint16_t>(epochsFor(60)), static_cast<uint16_t>(epochsFor(280))};
    P::Stats s = P::summarize(n.r.data(), static_cast<uint16_t>(n.r.size()), p);
    EXPECT_EQ(s.wornMin, 60 + 200 + 30);
    EXPECT_EQ(s.totalMin, 200);
    EXPECT_EQ(s.lightMin, 200);
    EXPECT_EQ(s.hrMin, 60);
    EXPECT_EQ(s.hrMax, 64);
    EXPECT_EQ(s.hrAvg, 62);
    EXPECT_EQ(s.hrCoverage, 100);

    P::Stats none = P::summarize(n.r.data(), static_cast<uint16_t>(n.r.size()), P::Span{});
    EXPECT_EQ(none.totalMin, 0);
    EXPECT_EQ(none.hrAvg, 0);
    EXPECT_EQ(none.wornMin, s.wornMin);
}

// ---- restaging against the live staging ------------------------------

namespace {

// A night through the live service: settling at 70 then 64 bpm (the
// full 90-min baseline window says 64; one frozen after its first 30
// still epochs would say 70), a DEEP-grade dip, a 61 bpm stretch that is
// DEEP only against the wrong 70 baseline, some restlessness. Returns its
// records as flushed.
std::vector<EpochRecord> liveNight(ServiceHarness& h, int eveningEpochs)
{
    for (int i = 0; i < eveningEpochs; ++i) {
        h.epoch(5, std::vector<uint8_t>(5, 88));  // up and about, higher HR
    }
    for (int i = 0; i < epochsFor(40); ++i) {
        h.epoch(i % 30 == 29 ? 1 : 0, std::vector<uint8_t>(5, 70));
    }
    for (int i = 0; i < epochsFor(60); ++i) {
        h.epoch(i % 30 == 29 ? 1 : 0, std::vector<uint8_t>(5, 64));
    }
    for (int i = 0; i < epochsFor(90); ++i) {
        h.epoch(0, std::vector<uint8_t>(5, 54));  // deep dip
    }
    for (int i = 0; i < epochsFor(60); ++i) {
        h.epoch(0, std::vector<uint8_t>(5, 61));  // LIGHT at baseline 64
    }
    for (int i = 0; i < epochsFor(60); ++i) {
        h.epoch(i % 4 == 0 ? 3 : 0, std::vector<uint8_t>(5, 66));
    }
    h.peer.flush();
    return NightView(h.read(kCurrentFile)).epochs;
}

} // namespace

TEST(SleepPeriod, RestagingTheWholeSessionReproducesTheLiveStages)
{
    ServiceHarness h;
    h.peer.startTracking();
    std::vector<EpochRecord> live = liveNight(h, 0);
    int deep = 0;
    for (const auto& e : live) deep += e.stage() == Stage::DEEP ? 1 : 0;
    ASSERT_GT(deep, 0) << "the fixture must exercise the DEEP rule";

    std::vector<EpochRecord> re = live;
    P::restage(re.data(), static_cast<uint16_t>(re.size()),
               P::Span{0, static_cast<uint16_t>(re.size())});
    for (size_t i = 0; i < live.size(); ++i) {
        ASSERT_EQ(re[i].bits, live[i].bits) << "epoch " << i;
    }
}

TEST(SleepPeriod, RestagingAnchorsTheBaselineAtSleepOnset)
{
    // The same night with and without a restless evening in front: once
    // the evening is cut off by the period, the period's stages must be
    // the evening-free night's — the evening's 88 bpm can't leak into
    // the baseline.
    std::vector<EpochRecord> alone;
    {
        ServiceHarness h;
        h.peer.startTracking();
        alone = liveNight(h, 0);
    }
    ServiceHarness h;
    h.peer.startTracking();
    std::vector<EpochRecord> withEvening = liveNight(h, epochsFor(90));
    const uint16_t n = static_cast<uint16_t>(withEvening.size());
    const uint16_t evening = static_cast<uint16_t>(epochsFor(90));

    P::Span p = P::detect(withEvening.data(), n);
    ASSERT_EQ(p.start, evening);
    P::restage(withEvening.data(), n, p);
    for (uint16_t i = p.start; i < p.end; ++i) {
        ASSERT_EQ(withEvening[i].stage(), alone[i - evening].stage()) << "epoch " << i;
    }
}

// ---- the Python reference on the recorded nights ---------------------

TEST(SleepPeriod, DetectionMatchesSleepPeriodStudyOnRecordedNights)
{
    // tools/sleep_period_study.py on nights/slp_2026*.bin (raw records,
    // before the still-as-unworn marking).
    struct Ref { const char* date; uint16_t start, end; };
    const Ref refs[] = {
        {"20260902", 120, 1174}, {"20260903", 0, 1017}, {"20260904", 0, 971},
        {"20260905", 0, 1513},   {"20260906", 0, 1100}, {"20260907", 0, 1070},
        {"20260908", 151, 1190}, {"20260909", 40, 944}, {"20260910", 202, 1055},
        {"20260911", 115, 1256}, {"20260913", 0, 1327}, {"20260914", 0, 1030},
        {"20260915", 0, 981},
    };
    int checked = 0;
    for (const Ref& ref : refs) {
        std::filesystem::path path = std::filesystem::path(SLEEPVUE_NIGHTS_DIR)
                                   / (std::string("slp_") + ref.date + ".bin");
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            continue;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        NightView v(ss.str());
        ASSERT_TRUE(v.ok) << ref.date;
        P::Span p = P::detect(v.epochs.data(), static_cast<uint16_t>(v.epochs.size()));
        EXPECT_EQ(p.start, ref.start) << ref.date;
        EXPECT_EQ(p.end, ref.end) << ref.date;
        ++checked;
    }
    if (checked == 0) {
        GTEST_SKIP() << "no recorded nights in " << SLEEPVUE_NIGHTS_DIR;
    }
}
