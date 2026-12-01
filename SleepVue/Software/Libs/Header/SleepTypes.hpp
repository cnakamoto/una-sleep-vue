#ifndef SLEEP_TYPES_HPP
#define SLEEP_TYPES_HPP

#include <cstdint>

// Sleep staging configuration and on-flash record layouts (ARCHITECTURE.md
// §5-§6). All staging thresholds live here for field tuning; the probe's
// overnight HR data (run 3) validated the ballpark values.
namespace Sleep {

enum class Stage : uint8_t {
    AWAKE = 0,
    LIGHT = 1,
    DEEP  = 2,
};

namespace Config {

constexpr uint32_t kEpochSec            = 30;
// Motion events (MOTION or SIG_MOTION) in one epoch that mark it AWAKE.
constexpr uint8_t  kAwakeMovementCount  = 3;
// DEEP needs HR at least this far below baseline (run 3 showed a 23% dip).
constexpr uint8_t  kDeepHrDropPct       = 10;
// ... and at most this many motion events in the trailing 20 min
// (rolling window — position shifts must not reset deep, but real
// restlessness must block it). Window length in epochs:
constexpr uint16_t kDeepWindowEpochs    = 40;
constexpr uint8_t  kDeepMaxWindowMove   = 2;
// Baseline = median HR of still epochs during the first kBaselineWindowSec
// of the session (§5: "first-hour median while motionless"), frozen when
// the window closes. Extended if too few samples (restless onset).
constexpr uint32_t kBaselineWindowSec   = 90 * 60;
constexpr uint16_t kBaselineMinEpochs   = 30;
// Wake rule: at least kWakeMinActiveEpochs of the trailing
// kWakeWindowEpochs epochs active (any motion, or unworn). Validated
// offline against real nights as the v0.5.0 auto-wake (fires ~10 min
// after getting up; never on bathroom trips or restless patches). Since
// v0.10.0 it ends a sleep segment in the close-time pass, and live it
// only decides whether a session still asleep at the window's end keeps
// recording.
constexpr uint16_t kWakeWindowEpochs    = 20;   // trailing 10 min
constexpr uint8_t  kWakeMinActiveEpochs = 16;
// Sleep onset, detected at close over the whole session (ADR-0007; the
// v0.5.0 live auto-start rule, kept): >= 22 of the trailing 24 worn
// epochs motion-free, fires ~10 min into stillness; the onset backdates
// to just after the last significant motion, at most kBackfillMaxEpochs.
// tools/sleep_period_study.py is the reference, replayed on 2026-09-02..15:
// onsets land 0-101 min into the manually started sessions, after the
// restless lead-ins of 09-08/09-10/09-11.
constexpr uint16_t kOnsetWindowEpochs   = 24;   // trailing 12 min
constexpr uint8_t  kOnsetMinQuietEpochs = 22;
constexpr uint16_t kBackfillMaxEpochs   = 60;   // backdate at most 30 min
// Sleep segments shorter than this (dozing on the couch, a short doze
// after the alarm) don't open or extend the sleep period.
constexpr uint16_t kMinSegmentEpochs    = 120;  // 60 min
// Recording window (ADR-0007): the phone writes settings.json; missing or
// invalid falls back to 21:00-09:00. Length must be 4-16 h.
constexpr uint16_t kWindowStartDefaultMin = 21 * 60;
constexpr uint16_t kWindowEndDefaultMin   = 9 * 60;
constexpr uint16_t kWindowMinLenMin       = 4 * 60;
constexpr uint16_t kWindowMaxLenMin       = 16 * 60;
// Still asleep at the window's end: keep recording until the wake rule
// fires, at most this long past the end.
constexpr uint16_t kOverrunMaxMin       = 120;
// Worn epochs in a row without an accepted HR sample that make the wake
// rule treat the watch as off the wrist (awake). TOUCH_DETECT stayed
// silent all of 2026-11-24 and -25 (no T rows in the probe trail); on the
// charger from 08:29 the 11-25 night read "worn and still" and overran
// 09:00. 06:00-12:00 on every recorded night, the longest worn no-HR run
// is 5 epochs (11-14); the charger gave 45. Evening runs reach 230
// (11-01), but the rule is only consulted from the window's end on.
constexpr uint16_t kOffWristNoHrEpochs  = 20;   // 10 min
// RAM for the close-time pass holds a whole session: the longest window
// plus the overrun is 18 h; 20 h leaves room for a manual start before
// the window. A session reaching it closes like an overrun.
constexpr uint16_t kMaxSessionEpochs    = 2400;
// Sessions worn less than this are discarded at close (couch captures,
// bench tests, a night on the charger) — one real night per date.
constexpr uint16_t kMinWornMin          = 180;
// Motion-free stretches this long (2 h) are not sleep: the watch lay
// somewhere perfectly still. TOUCH_DETECT is NOT a reliable unworn signal
// on a bedside table — the 2026-09-05 capture "wore" the table for 12.6 h,
// staging 173 min of DEEP out of garbage optical HR. Real nights never
// exceed ~0.7 h without a motion event (2026-09-02..06 data). Since
// v0.10.0 such stretches are marked unworn at close instead of
// discarding the night.
constexpr uint16_t kMaxStillEpochs      = 240;  // 2 h
// Safety aborts while TRACKING.
constexpr uint8_t  kBatteryAbortPct     = 8;
// Flush buffered epochs to flash every N epochs (10 min).
constexpr uint16_t kFlushEveryEpochs    = 20;
// ---- HR sample cleaning (v0.9.0) -------------------------------------
// Raw 1 Hz HR is accepted into an epoch only if it passes all gates —
// motivation: the 2026-09-13 night had 22% of samples at trust 0/1 and
// 13% of epochs with ONLY low-trust samples; those epochs fed a garbage
// 51 bpm baseline and 32 min of phantom DEEP (the loose-band failure
// mode). Validated offline (tools/hr_filter_study.py replaying
// prb_20260911/0913.csv): the clean 09-11 night is unchanged (baseline
// 81->82, deep 194->196 min) while 09-13 corrects (baseline ->62,
// junk-only epochs become honest hr=0 gaps, 82% coverage).
constexpr uint8_t  kHrMinTrust        = 2;    // platform trustLevel gate
constexpr uint8_t  kHrMinValidBpm     = 30;   // physiological range, sleep
constexpr uint8_t  kHrMaxValidBpm     = 200;  // (0 hits in 68k samples — safety net)
// Spike guard: the platform pre-smooths HR (one >20 bpm 1-s jump in 68k
// probe samples), so a jump this big is accepted only when it repeats
// (next sample within kHrSpikeConfirmBpm of the pending value). After a
// kHrStaleSec measurement gap the next valid sample re-arms the chain.
constexpr uint8_t  kHrSpikeJumpBpm    = 20;
constexpr uint8_t  kHrSpikeConfirmBpm = 10;
constexpr uint32_t kHrStaleSec        = 60;
// Epoch HR = median of the accepted samples (upper median, sorted[n/2])
// — robust to residual spikes, unlike the mean (p99 mean-vs-median skew
// was 4-6 bpm/epoch in the probe nights). Buffer caps the ~30 samples a
// 1 Hz stream delivers per epoch.
constexpr uint8_t  kEpochHrMaxSamples = 32;
// HR probe (ARCHITECTURE.md §9): while TRACKING, log every raw 1 Hz HR
// sample (bpm x10 + trustLevel) plus motion, battery, session start/end
// to prb_YYYYMMDD.csv, one line per event (open/seek-end/write/flush/
// close per line — crash-safe at ~1-2 Hz). Began life as the HEART_BEAT
// RR probe; the sensor proved absent (ADR-0002) and the subscription is
// gone since v0.9.0. It stays on as the raw trail behind the cleaned
// epochs (ADR-0005): hr_filter_study.py --compare replays it against the
// night's .bin, and every follow-up HR study needs it. The knob keeps its
// historical name.
constexpr bool kBeatProbeEnabled        = true;
// RAM cap on still-HR samples used for the baseline median (8 h worth).
constexpr uint16_t kBaselineMaxSamples  = 960;

} // namespace Config

// ---- Epoch record: 4 bytes, little-endian ---------------------------
// stage:2 | movement:6 | hr:8 | spo2:8 (0 = none) | quality:8
// quality (v0.9.0): hrSamples:6 | hrDropped:1 | unworn:1 — the
// lightweight "reason code" trail: how many 1 Hz samples survived the
// cleaning gates (63 = cap), and whether any were rejected. The byte is
// 0 in pre-0.9.0 files (= unknown); readers that mask only bits 0-23
// are unaffected. unworn (SLP2, v0.10.0): the watch was off the wrist
// for the epoch — stage LIGHT, hr 0, movement 0, counted toward nothing.
struct EpochRecord {
    uint32_t bits;

    static constexpr uint32_t kStageMask = 0x3;
    static constexpr uint32_t kMoveShift = 2,  kMoveMask = 0x3F  << kMoveShift;
    static constexpr uint32_t kHrShift   = 8,  kHrMask   = 0xFF  << kHrShift;
    static constexpr uint32_t kSpo2Shift = 16, kSpo2Mask = 0xFF  << kSpo2Shift;
    static constexpr uint32_t kQShift    = 24, kQSamplesMask = 0x3F << kQShift;
    static constexpr uint32_t kQDroppedBit = 1u << 30;
    static constexpr uint32_t kQUnwornBit  = 1u << 31;

    static uint32_t pack(Stage s, uint8_t movement, uint8_t hrBpm, uint8_t spo2,
                         uint8_t hrSamples = 0, bool hrDropped = false)
    {
        uint8_t mv = movement > 63 ? 63 : movement;
        uint8_t qs = hrSamples > 63 ? 63 : hrSamples;
        return (static_cast<uint32_t>(s) & kStageMask)
             | (static_cast<uint32_t>(mv) << kMoveShift)
             | (static_cast<uint32_t>(hrBpm) << kHrShift)
             | (static_cast<uint32_t>(spo2) << kSpo2Shift)
             | (static_cast<uint32_t>(qs) << kQShift)
             | (hrDropped ? kQDroppedBit : 0);
    }
    static uint32_t packUnworn()
    {
        return static_cast<uint32_t>(Stage::LIGHT) | kQUnwornBit;
    }

    Stage   stage()    const { return static_cast<Stage>(bits & kStageMask); }
    uint8_t movement() const { return (bits & kMoveMask) >> kMoveShift; }
    uint8_t hrBpm()    const { return (bits & kHrMask)   >> kHrShift; }
    uint8_t spo2()     const { return (bits & kSpo2Mask) >> kSpo2Shift; }
    uint8_t hrSamples() const { return (bits & kQSamplesMask) >> kQShift; }
    bool    hrDropped() const { return (bits & kQDroppedBit) != 0; }
    bool    unworn()    const { return (bits & kQUnwornBit) != 0; }
    void    setStage(Stage s) { bits = (bits & ~kStageMask) | (static_cast<uint32_t>(s) & kStageMask); }
};
static_assert(sizeof(EpochRecord) == 4, "epoch record must stay 4 bytes");

// ---- Session header (SLP2, v0.10.0): 48 bytes at offset 0 -----------
// Followed by epochCount EpochRecords at headerSize. A session is the
// whole recording window (ADR-0007); the sleep period inside it is
// detected at close. Epoch i covers [sessionStart + i*30s, +30s); the
// period's epochs are [(sleepStart - sessionStart)/30,
// (sleepEnd - sessionStart)/30). Every stat but wornMin covers only the
// period's worn epochs. Mirrored by NightFile.swift and the tools.
struct SessionHeader {
    char     magic[4];       // "SLP2"
    uint32_t dateKey;        // YYYYMMDD the window (or manual recording) started, local
    uint32_t sessionStart;   // unix time
    uint32_t sessionEnd;     // unix time (0 while recording)
    uint32_t sleepStart;     // detected, epoch-aligned; 0 = no sleep detected
    uint32_t sleepEnd;       // detected, epoch-aligned; 0 = none
    uint16_t epochCount;
    uint16_t totalMin;       // worn period epochs
    uint16_t awakeMin;
    uint16_t lightMin;
    uint16_t deepMin;
    uint16_t remMin;         // 0 until REM ships (ADR-0001)
    uint16_t wornMin;        // whole session
    // Night HR range (ADR-0005): P5 / P95 with the shared integer rank
    // rule sorted[(p*(n-1))/100]; 0 = no valid HR in the period.
    uint8_t  hrMin;
    uint8_t  hrAvg;
    uint8_t  hrMax;
    uint8_t  hrCoverage;     // % of worn period epochs with HR
    uint8_t  flags;          // Sleep::Flags::*
    uint8_t  headerSize;     // 48: records start here
    uint32_t trailerOffset;  // 0 = none; reserved for REM features
};
static_assert(sizeof(SessionHeader) == 48, "SLP2 header must stay 48 bytes");

// ---- SLP1 header (v0.1-0.9): 32 bytes, read-only legacy -------------
// Session == sleep period (onset to wake); no unworn epochs. Only boot
// recovery of a pre-0.10.0 slp_cur.bin still reads it.
struct SessionHeaderV1 {
    char     magic[4];       // "SLP1"
    uint32_t dateKey;        // YYYYMMDD of sleep onset
    uint32_t bedEpoch;
    uint32_t wakeEpoch;
    uint16_t epochCount;
    uint16_t totalMin;
    uint16_t awakeMin;
    uint16_t lightMin;
    uint16_t deepMin;
    uint8_t  hrMin;
    uint8_t  hrAvg;
    uint8_t  hrMax;
    uint8_t  flags;
    uint8_t  hrCoverage;
    uint8_t  reserved[1];
};
static_assert(sizeof(SessionHeaderV1) == 32, "SLP1 header is 32 bytes");

namespace Flags {
constexpr uint8_t kAbortedUnworn  = 0x01;  // SLP1 only: unworn no longer aborts
constexpr uint8_t kAbortedBattery = 0x02;
constexpr uint8_t kInterrupted    = 0x04;
constexpr uint8_t kAutoWake       = 0x08;  // SLP2: ran past the window, closed at wake
constexpr uint8_t kManual         = 0x10;  // started or stopped by hand
constexpr uint8_t kOverrunCap     = 0x20;  // still asleep at window end + kOverrunMaxMin
}

// ---- Night index: slp_idx.bin ---------------------------------------
// Ring of the last kMaxNights sessions, most recent first. One slot
// carries everything a history row needs, so the GUI never opens the
// per-night files to build the list.
constexpr uint8_t kMaxNights = 14;

// Since v0.10.0 the bed/wake minutes and totals are the sleep period's
// (layout unchanged; dateKey is the window's start date).
struct IndexSlot {
    uint32_t dateKey;     // YYYYMMDD of the night
    uint16_t bedMin;      // local minutes since midnight (sleep start)
    uint16_t wakeMin;
    uint16_t totalMin;
    uint16_t deepMin;
    uint16_t lightMin;
    uint16_t awakeMin;
    uint8_t  hrAvg;
    uint8_t  flags;       // Sleep::Flags::*
};
static_assert(sizeof(IndexSlot) == 20, "index slot layout changed");

struct IndexHeader {
    char     magic[4];    // "SIDX"
    uint32_t version;     // 1
    uint32_t count;       // valid slots (<= kMaxNights)
};
static_assert(sizeof(IndexHeader) == 12, "index header must stay 12 bytes");

// File names (app-private dir; see deploy layout /Apps/SleepVue/).
constexpr const char* kCurrentFile = "slp_cur.bin";   // session in progress
constexpr const char* kLastFile    = "slp_last.bin";  // most recent closed night
constexpr const char* kIndexFile   = "slp_idx.bin";   // night index ring
constexpr const char* kSettingsFile = "settings.json"; // written by the phone (FTS)

} // namespace Sleep

#endif // SLEEP_TYPES_HPP
