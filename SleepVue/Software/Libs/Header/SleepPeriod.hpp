#ifndef SLEEP_PERIOD_HPP
#define SLEEP_PERIOD_HPP

#include "SleepTypes.hpp"

#include <cstdint>

// Close-time pass over a whole recorded session (ADR-0007). The watch
// records the recording window; this finds the one sleep period inside
// it, restages that period with full-night context, and sums it up.
// Pure functions over an epoch array, run in this order by
// Service::finalizeSessionFile. tools/sleep_period_study.py is the
// offline reference for detect().
namespace Sleep {
namespace Period {

// Epoch indexes [start, end) of the sleep period; empty = no sleep.
struct Span {
    uint16_t start = 0;
    uint16_t end = 0;
    bool empty() const { return end <= start; }
};

struct Stats {
    uint16_t totalMin;   // worn period epochs
    uint16_t awakeMin;
    uint16_t lightMin;
    uint16_t deepMin;
    uint16_t remMin;
    uint16_t wornMin;    // whole session
    uint8_t  hrMin;      // P5 of worn period epoch HRs, 0 = none
    uint8_t  hrAvg;
    uint8_t  hrMax;      // P95
    uint8_t  hrCoverage; // % of worn period epochs with HR
};

// Motion-free stretches of kMaxStillEpochs or more become unworn: the
// watch lay still somewhere (TOUCH_DETECT misses a bedside table).
void markStillAsUnworn(EpochRecord* recs, uint16_t n);

// Sleep segments open on the onset rule (backdated) and close on the
// wake rule; the period runs from the first to the last segment of at
// least kMinSegmentEpochs. Unworn epochs are never quiet, always active.
Span detect(const EpochRecord* recs, uint16_t n);

// Restage the period's epochs with the live rules, anchored at its
// start: the baseline window and the DEEP movement window begin at
// sleep onset, not at the window's start. Over a session whose period
// is the whole session this reproduces the live stages exactly.
void restage(EpochRecord* recs, uint16_t n, Span period);

Stats summarize(const EpochRecord* recs, uint16_t n, Span period);

} // namespace Period
} // namespace Sleep

#endif // SLEEP_PERIOD_HPP
