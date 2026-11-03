// Epoch aggregation and staging (Service::closeCurrentEpoch,
// classifyEpoch): HR median + quality byte, AWAKE/LIGHT/DEEP rules,
// the frozen baseline, and the flush cadence.

#include <gtest/gtest.h>

#include "ServiceTestPeer.hpp"

using namespace Sleep;
using namespace Sleep::Config;

namespace {

struct Epochs : ::testing::Test {
    ServiceHarness h;
    ServiceTestPeer& p = h.peer;

    void SetUp() override { p.startTracking(); }

    std::vector<EpochRecord> records()
    {
        p.flush();
        NightView v(h.read(kCurrentFile));
        EXPECT_TRUE(v.ok);
        return v.epochs;
    }

    EpochRecord last() { return records().back(); }
};

} // namespace

TEST_F(Epochs, HrIsTheUpperMedianOfAcceptedSamples)
{
    h.epoch(0, {64, 60, 62, 70});  // sorted 60 62 64 70 -> [2] = 64
    EXPECT_EQ(last().hrBpm(), 64);
    h.epoch(0, {61, 59, 60});      // sorted 59 60 61 -> [1] = 60
    EXPECT_EQ(last().hrBpm(), 60);
}

TEST_F(Epochs, QualityByteCountsAcceptedSamplesAndFlagsDrops)
{
    h.epoch(0, {60, 60, 60});
    EXPECT_EQ(last().hrSamples(), 3);
    EXPECT_FALSE(last().hrDropped());

    h.epoch(0, {60, 60}, /*trust=*/0);
    EXPECT_EQ(last().hrSamples(), 0);
    EXPECT_TRUE(last().hrDropped());
}

TEST_F(Epochs, EpochWithNoAcceptedSampleIsAGap)
{
    h.epoch(0, {60, 61}, /*trust=*/1);
    EXPECT_EQ(last().hrBpm(), 0);
    EXPECT_EQ(last().stage(), Stage::LIGHT);
}

TEST_F(Epochs, SamplesBeyondTheBufferStillCountTowardQuality)
{
    // 40 accepted samples in one epoch: 32 buffered for the median, all
    // 40 counted in the quality byte.
    for (int i = 0; i < 40; ++i) {
        p.hr(i < 32 ? 60 : 75);
        h.advanceMs(500);
    }
    h.advanceSec(10);
    p.closeEpoch();
    EXPECT_EQ(last().hrSamples(), 40);
    EXPECT_EQ(last().hrBpm(), 60);  // the 75s never entered the median
}

TEST_F(Epochs, QualitySampleCountCapsAt63)
{
    for (int i = 0; i < 80; ++i) {
        p.hr(60);
        h.advanceMs(300);
    }
    p.closeEpoch();
    EXPECT_EQ(last().hrSamples(), 63);
}

TEST_F(Epochs, MovementAtTheAwakeThresholdIsAwake)
{
    h.epoch(kAwakeMovementCount - 1, {60});
    EXPECT_EQ(last().stage(), Stage::LIGHT);
    h.epoch(kAwakeMovementCount, {60});
    EXPECT_EQ(last().stage(), Stage::AWAKE);
    EXPECT_EQ(last().movement(), kAwakeMovementCount);
}

TEST_F(Epochs, MovementFieldSaturatesAt63)
{
    h.epoch(200);
    EXPECT_EQ(last().movement(), 63);
}

TEST_F(Epochs, BaselineNeedsThirtyStillEpochs)
{
    h.steadyEpochs(kBaselineMinEpochs - 1, 70);
    EXPECT_EQ(p.baselineBpm(), 0);
    h.steadyEpochs(1, 70);
    EXPECT_EQ(p.baselineBpm(), 70);
}

TEST_F(Epochs, BaselineIgnoresMovingAndGapEpochs)
{
    h.steadyEpochs(20, 70);
    h.steadyEpochs(20, 95, /*movement=*/1);  // moving: excluded
    for (int i = 0; i < 20; ++i) {
        h.epoch(0, {60}, /*trust=*/0);       // gap: excluded
    }
    EXPECT_EQ(p.baselineBpm(), 0);
    h.steadyEpochs(10, 72);
    // still samples: 20 x 70, 10 x 72 -> sorted[15] = 70
    EXPECT_EQ(p.baselineBpm(), 70);
}

TEST_F(Epochs, BaselineFreezesAfterTheWindow)
{
    int windowEpochs = static_cast<int>(kBaselineWindowSec / kEpochSec);
    h.steadyEpochs(windowEpochs + 5, 70);
    ASSERT_EQ(p.baselineBpm(), 70);
    h.steadyEpochs(400, 55);  // a lower plateau later in the night
    EXPECT_EQ(p.baselineBpm(), 70);
}

TEST_F(Epochs, DeepNeedsHrDropFullStillWindowAndBaseline)
{
    // 40 still epochs at 70: baseline set, window full.
    h.steadyEpochs(kDeepWindowEpochs, 70);
    ASSERT_EQ(p.baselineBpm(), 70);

    // 63 = exactly 10% below 70 (63*100 <= 70*90).
    h.steadyEpochs(1, 63);
    EXPECT_EQ(last().stage(), Stage::DEEP);
    h.steadyEpochs(1, 64);
    EXPECT_EQ(last().stage(), Stage::LIGHT);
}

TEST_F(Epochs, NoDeepBeforeTheMovementWindowIsFull)
{
    // Baseline from 30 still epochs, but the 40-epoch window is not full.
    h.steadyEpochs(kBaselineMinEpochs, 70);
    h.steadyEpochs(1, 55);
    EXPECT_EQ(last().stage(), Stage::LIGHT);
}

TEST_F(Epochs, RestlessnessInTheTrailingWindowBlocksDeep)
{
    h.steadyEpochs(kDeepWindowEpochs, 70);
    h.steadyEpochs(1, 70, /*movement=*/kDeepMaxWindowMove + 1);  // over the window limit
    h.steadyEpochs(1, 55);
    EXPECT_EQ(last().stage(), Stage::LIGHT);

    // Once the restless epoch slides out of the 40-epoch window, DEEP returns.
    h.steadyEpochs(kDeepWindowEpochs - 2, 55);
    EXPECT_EQ(last().stage(), Stage::LIGHT);
    h.steadyEpochs(1, 55);
    EXPECT_EQ(last().stage(), Stage::DEEP);
}

TEST_F(Epochs, WindowMovementIsCappedAtTenPerEpoch)
{
    h.steadyEpochs(5, 70);
    h.epoch(50, {70});
    EXPECT_EQ(p.moveWindowSum(), 10);
}

TEST_F(Epochs, GapEpochNeverStagesDeep)
{
    h.steadyEpochs(kDeepWindowEpochs, 70);
    h.epoch(0, {50}, /*trust=*/0);
    EXPECT_EQ(last().stage(), Stage::LIGHT);
}

TEST_F(Epochs, FlushesEveryTwentyEpochs)
{
    h.steadyEpochs(kFlushEveryEpochs - 1, 70);
    EXPECT_EQ(p.flushedEpochs(), 0);
    EXPECT_EQ(h.read(kCurrentFile).size(), sizeof(SessionHeader));
    h.steadyEpochs(1, 70);
    EXPECT_EQ(p.flushedEpochs(), kFlushEveryEpochs);
    EXPECT_EQ(p.bufferedEpochs(), 0);
    EXPECT_EQ(h.read(kCurrentFile).size(),
              sizeof(SessionHeader) + kFlushEveryEpochs * sizeof(EpochRecord));
}
