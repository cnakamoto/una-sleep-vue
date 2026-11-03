#include "SleepPeriod.hpp"

namespace Sleep {
namespace Period {

using namespace Sleep::Config;

void markStillAsUnworn(EpochRecord* recs, uint16_t n)
{
    uint16_t runStart = 0;
    for (uint16_t i = 0; i <= n; ++i) {
        if (i < n && recs[i].movement() == 0) {
            continue;
        }
        if (i - runStart >= kMaxStillEpochs) {
            for (uint16_t k = runStart; k < i; ++k) {
                recs[k].bits = EpochRecord::packUnworn();
            }
        }
        runStart = i + 1;
    }
}

Span detect(const EpochRecord* recs, uint16_t n)
{
    auto quiet  = [&](uint16_t i) { return !recs[i].unworn() && recs[i].movement() == 0; };
    auto active = [&](uint16_t i) { return recs[i].unworn() || recs[i].movement() > 0; };

    Span first, last;
    uint16_t lastEnd = 0;          // end of the previous segment, kept or not
    bool asleep = false;
    uint16_t entry = 0;
    uint16_t quietSum = 0, activeSum = 0;  // trailing onset / wake windows

    auto closeSegment = [&](uint16_t end) {
        if (end - entry >= kMinSegmentEpochs) {
            if (first.empty()) {
                first = Span{entry, end};
            }
            last = Span{entry, end};
        }
        lastEnd = end;
        asleep = false;
    };

    for (uint16_t i = 0; i < n; ++i) {
        quietSum += quiet(i) ? 1 : 0;
        if (i >= kOnsetWindowEpochs) {
            quietSum -= quiet(i - kOnsetWindowEpochs) ? 1 : 0;
        }
        activeSum += active(i) ? 1 : 0;
        if (i >= kWakeWindowEpochs) {
            activeSum -= active(i - kWakeWindowEpochs) ? 1 : 0;
        }

        if (!asleep) {
            if (i + 1 >= kOnsetWindowEpochs && quietSum >= kOnsetMinQuietEpochs) {
                // Onset: just after the last significant motion.
                uint16_t back = 0;
                while (back < kBackfillMaxEpochs && back <= i
                       && recs[i - back].movement() < 2) {
                    ++back;
                }
                entry = static_cast<uint16_t>(i + 1 - back);
                if (entry < lastEnd) {
                    entry = lastEnd;
                }
                asleep = true;
            }
        } else if (i + 1 - entry >= kWakeWindowEpochs
                   && activeSum >= kWakeMinActiveEpochs) {
            // Wake: the first active epoch of the trailing window.
            uint16_t w = static_cast<uint16_t>(i + 1 - kWakeWindowEpochs);
            while (!active(w)) {
                ++w;
            }
            closeSegment(w > entry ? w : entry);
        }
    }
    if (asleep) {
        closeSegment(n);
    }

    if (first.empty()) {
        return Span{};
    }
    return Span{first.start, last.end};
}

void restage(EpochRecord* recs, uint16_t n, Span period)
{
    if (period.empty() || period.end > n) {
        return;
    }

    uint8_t  moveWin[kDeepWindowEpochs] = {};
    uint16_t moveCount = 0, moveSum = 0;
    uint8_t  stillHr[kBaselineMaxSamples];
    uint16_t baseCount = 0;
    uint8_t  baseBpm = 0;
    bool     baseOpen = true;

    for (uint16_t i = period.start; i < period.end; ++i) {
        uint16_t k = i - period.start;
        uint8_t mvRaw = recs[i].movement();
        uint8_t hr = recs[i].hrBpm();

        // Trailing DEEP movement window, current epoch included.
        uint8_t mv = mvRaw > 10 ? 10 : mvRaw;
        uint16_t slot = k % kDeepWindowEpochs;
        if (moveCount < kDeepWindowEpochs) {
            ++moveCount;
        } else {
            moveSum -= moveWin[slot];
        }
        moveWin[slot] = mv;
        moveSum += mv;

        Stage st = Stage::LIGHT;
        if (mvRaw >= kAwakeMovementCount) {
            st = Stage::AWAKE;
        } else if (baseBpm > 0 && hr > 0 && moveCount >= kDeepWindowEpochs
                   && moveSum <= kDeepMaxWindowMove
                   && static_cast<uint16_t>(hr) * 100
                      <= static_cast<uint16_t>(baseBpm) * (100 - kDeepHrDropPct)) {
            st = Stage::DEEP;
        }
        if (!recs[i].unworn()) {
            recs[i].setStage(st);
        }

        // Baseline: still-epoch HR of the period's first 90 min, frozen
        // then (extended while too few samples) — the live rule.
        if (baseOpen) {
            if ((static_cast<uint32_t>(k) + 1) * kEpochSec >= kBaselineWindowSec
                    && baseCount >= kBaselineMinEpochs) {
                baseOpen = false;
            } else if (mvRaw == 0 && hr > 0 && baseCount < kBaselineMaxSamples) {
                uint16_t j = baseCount;
                while (j > 0 && stillHr[j - 1] > hr) {
                    stillHr[j] = stillHr[j - 1];
                    --j;
                }
                stillHr[j] = hr;
                ++baseCount;
                if (baseCount >= kBaselineMinEpochs) {
                    baseBpm = stillHr[baseCount / 2];
                }
            }
        }
    }
}

Stats summarize(const EpochRecord* recs, uint16_t n, Span period)
{
    Stats s{};
    uint32_t worn = 0;
    for (uint16_t i = 0; i < n; ++i) {
        worn += recs[i].unworn() ? 0 : 1;
    }
    s.wornMin = static_cast<uint16_t>(worn * kEpochSec / 60);
    if (period.empty() || period.end > n) {
        return s;
    }

    uint32_t epochs = 0, awake = 0, light = 0, deep = 0;
    uint32_t hrSum = 0, hrN = 0;
    uint16_t hrHist[256] = {};
    for (uint16_t i = period.start; i < period.end; ++i) {
        if (recs[i].unworn()) {
            continue;
        }
        ++epochs;
        switch (recs[i].stage()) {
            case Stage::AWAKE: ++awake; break;
            case Stage::LIGHT: ++light; break;
            case Stage::DEEP:  ++deep;  break;
        }
        uint8_t bpm = recs[i].hrBpm();
        if (bpm > 0) {
            hrSum += bpm;
            ++hrN;
            ++hrHist[bpm];
        }
    }

    // Night HR range (ADR-0005): P5/P95 with the shared rank rule
    // sorted[(p*(n-1))/100], read off the histogram.
    if (hrN > 0) {
        uint32_t rank5 = (5 * (hrN - 1)) / 100, rank95 = (95 * (hrN - 1)) / 100;
        uint32_t seen = 0;
        for (uint16_t b = 1; b < 256; ++b) {
            seen += hrHist[b];
            if (s.hrMin == 0 && seen > rank5) s.hrMin = static_cast<uint8_t>(b);
            if (seen > rank95) { s.hrMax = static_cast<uint8_t>(b); break; }
        }
        s.hrAvg = static_cast<uint8_t>(hrSum / hrN);
    }
    s.totalMin   = static_cast<uint16_t>(epochs * kEpochSec / 60);
    s.awakeMin   = static_cast<uint16_t>(awake * kEpochSec / 60);
    s.lightMin   = static_cast<uint16_t>(light * kEpochSec / 60);
    s.deepMin    = static_cast<uint16_t>(deep * kEpochSec / 60);
    s.hrCoverage = epochs > 0 ? static_cast<uint8_t>((hrN * 100) / epochs) : 0;
    return s;
}

} // namespace Period
} // namespace Sleep
