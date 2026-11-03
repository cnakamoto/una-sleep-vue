// HR cleaning gates (Service::acceptHrSample, Sleep::Config kHr* knobs):
// trust, physiological range, and the spike guard that holds a big step
// until a second sample confirms it.

#include <gtest/gtest.h>

#include "ServiceTestPeer.hpp"

using namespace Sleep::Config;

namespace {

struct HrFilter : ::testing::Test {
    ServiceHarness h;
    ServiceTestPeer& p = h.peer;

    void SetUp() override { p.startTracking(); }
};

} // namespace

TEST_F(HrFilter, RejectsLowTrust)
{
    EXPECT_FALSE(p.acceptHr(60, kHrMinTrust - 1));
    EXPECT_TRUE(p.acceptHr(60, kHrMinTrust));
}

TEST_F(HrFilter, RejectsOutOfRange)
{
    EXPECT_FALSE(p.acceptHr(kHrMinValidBpm - 1, 3));
    EXPECT_FALSE(p.acceptHr(kHrMaxValidBpm + 1, 3));
    EXPECT_TRUE(p.acceptHr(kHrMinValidBpm, 3));
    h.advanceSec(61);  // stale, so the next is not a "jump"
    EXPECT_TRUE(p.acceptHr(kHrMaxValidBpm, 3));
}

TEST_F(HrFilter, FirstSampleIsAcceptedWhateverItsValue)
{
    EXPECT_TRUE(p.acceptHr(150, 3));
}

TEST_F(HrFilter, StepOfExactlyTheJumpLimitIsAccepted)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    h.advanceSec(1);
    EXPECT_TRUE(p.acceptHr(60 + kHrSpikeJumpBpm, 3));
}

TEST_F(HrFilter, BigStepIsHeldThenAcceptedWhenItRepeats)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    h.advanceSec(1);
    EXPECT_FALSE(p.acceptHr(90, 3));                    // first sighting: held
    h.advanceSec(1);
    EXPECT_TRUE(p.acceptHr(90 + kHrSpikeConfirmBpm, 3)); // agrees: real step
    h.advanceSec(1);
    EXPECT_TRUE(p.acceptHr(98, 3));                     // chain now near 100
}

TEST_F(HrFilter, LoneSpikeIsDroppedAndChainResumes)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    h.advanceSec(1);
    EXPECT_FALSE(p.acceptHr(95, 3));  // spike
    h.advanceSec(1);
    EXPECT_TRUE(p.acceptHr(61, 3));   // back to normal: accepted, pending cleared
    h.advanceSec(1);
    EXPECT_FALSE(p.acceptHr(95, 3));  // the same spike again is a fresh sighting
}

TEST_F(HrFilter, DisagreeingSecondSpikeReplacesThePendingValue)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    h.advanceSec(1);
    EXPECT_FALSE(p.acceptHr(90, 3));
    h.advanceSec(1);
    EXPECT_FALSE(p.acceptHr(90 + kHrSpikeConfirmBpm + 1, 3));  // too far from 90
    h.advanceSec(1);
    EXPECT_TRUE(p.acceptHr(90 + kHrSpikeConfirmBpm + 1, 3));   // agrees with 101
}

TEST_F(HrFilter, StaleChainReArmsUnconditionalAcceptance)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    h.advanceSec(kHrStaleSec);       // exactly the limit: still a chain
    EXPECT_FALSE(p.acceptHr(100, 3));
    h.advanceSec(kHrStaleSec + 1);   // 60 is now stale
    EXPECT_TRUE(p.acceptHr(100, 3));
}

TEST_F(HrFilter, RejectedSampleDoesNotRefreshTheChain)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    // Low-trust samples keep arriving but never count as "last accepted".
    for (uint32_t s = 0; s < kHrStaleSec; s += 10) {
        h.advanceSec(10);
        EXPECT_FALSE(p.acceptHr(60, 0));
    }
    h.advanceSec(1);
    EXPECT_TRUE(p.acceptHr(100, 3));  // last accepted is > 60 s old
}

TEST_F(HrFilter, ChainSpansEpochBoundaries)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    h.advanceSec(1);
    p.closeEpoch();
    EXPECT_FALSE(p.acceptHr(95, 3));  // still judged against the last epoch's 60
}

TEST_F(HrFilter, NewSessionStartsAFreshChain)
{
    ASSERT_TRUE(p.acceptHr(60, 3));
    h.advanceSec(1);
    p.startTracking();
    EXPECT_TRUE(p.acceptHr(95, 3));
}
