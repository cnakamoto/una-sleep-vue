#ifndef __SERVICE_HPP__
#define __SERVICE_HPP__

#include "SDK/Kernel/KernelProviderService.hpp"
#include "SDK/SensorLayer/SensorConnection.hpp"
#include "SDK/SensorLayer/SensorDataBatch.hpp"

#include "Commands.hpp"
#include "SleepTypes.hpp"

#include <cstdint>
#include <ctime>

// Sleep tracker service (ARCHITECTURE.md §3, ADR-0007).
//
// IDLE: motion + touch only; starts TRACKING when the recording window
// (settings.json from the phone, default 21:00-09:00) opens, unless that
// window's night is already recorded or was stopped by hand.
// TRACKING: owns HR + motion + touch + battery subscriptions, aggregates
// 30 s epochs (unworn epochs marked, never an abort), classifies them
// (AWAKE/LIGHT/DEEP per SleepTypes.hpp), flushes to slp_cur.bin every 20
// epochs. The session closes at the window's end — or up to 2 h later
// while still asleep — or on a manual stop, battery abort or
// COMMAND_APP_STOP. Close runs the sleep-period pass (SleepPeriod.hpp),
// writes the SLP2 file, archives the night, and refreshes slp_last.bin.
//
// Crash safety: slp_cur.bin holds a placeholder header from session
// start. A boot inside the same window resumes it (the downtime padded
// with unworn epochs); otherwise the night is closed out from the epoch
// records already on flash.
class Service
{
public:
    Service(SDK::Kernel& kernel);

    virtual ~Service();

    void run();

private:
    SDK::Kernel&             mKernel;
    bool                     mGUIStarted;

    uint8_t                  mState;      // CustomMessage::TrackingState::*

    SDK::Sensor::Connection  mSensorHr;
    SDK::Sensor::Connection  mSensorMotion;
    SDK::Sensor::Connection  mSensorTouch;
    SDK::Sensor::Connection  mSensorBattery;

    // --- session in progress (TRACKING) ---
    std::time_t              mBedEpoch;      // wall clock at session start
    uint32_t                 mSessionKey;    // the night's date key
    uint32_t                 mSessionStartMs;
    uint32_t                 mNextEpochCloseMs;

    // Current epoch accumulators
    uint8_t                  mEpochMovement;
    // Accepted (cleaned) HR samples of the open epoch; epoch HR is the
    // median of these, not the mean — one residual spike must not move
    // the value that feeds staging, baseline, and the header stats.
    uint8_t                  mEpochHrSamples[Sleep::Config::kEpochHrMaxSamples];
    uint8_t                  mEpochHrCount;    // accepted, up to buffer cap
    uint8_t                  mEpochHrExtra;    // accepted beyond the cap
    bool                     mEpochHrDropped;  // any rejection this epoch

    // HR spike guard state (spans epochs within a session): a >jump bpm
    // step vs the last accepted sample is held pending until a second
    // sample confirms it (real transition) or contradicts it (artifact).
    uint8_t                  mHrLastBpm;       // 0 = no accepted sample yet
    uint32_t                 mHrLastMs;
    uint8_t                  mHrPendingBpm;    // 0 = none pending

    // Staging state
    uint16_t                 mBaselineCount;
    uint8_t                  mBaselineBpm;   // 0 = not valid yet
    bool                     mBaselineWindowOpen;
    uint8_t                  mStillHr[Sleep::Config::kBaselineMaxSamples];

    // Rolling movement window for the DEEP gate (ring of per-epoch
    // movement counts; sum covers the last kDeepWindowEpochs epochs).
    uint8_t                  mMoveWindow[Sleep::Config::kDeepWindowEpochs];
    uint16_t                 mMoveWindowIdx;
    uint16_t                 mMoveWindowCount;
    uint16_t                 mMoveWindowSum;

    // Wake rule: ring of per-epoch 0/1 "active" flags (any motion, or
    // unworn) over the trailing kWakeWindowEpochs epochs. Live it only
    // decides whether a session still asleep at the window's end keeps
    // recording.
    uint8_t                  mWakeWindow[Sleep::Config::kWakeWindowEpochs];
    uint16_t                 mWakeWindowIdx;
    uint16_t                 mWakeWindowCount;
    uint16_t                 mWakeActiveSum;
    // Worn epochs in a row with no accepted HR sample: at
    // kOffWristNoHrEpochs the wake rule takes the watch as off the wrist,
    // since TOUCH_DETECT can stay silent (on the charger, 2026-11-25).
    uint16_t                 mNoHrRun;

    // Worn state from TOUCH_DETECT; an epoch is worn if the watch was on
    // the wrist at any moment of it.
    bool                     mWornNow;
    bool                     mEpochWorn;

    // Recording window (local minutes since midnight; may wrap midnight)
    // and this session's planned end. mOverrun: still asleep past it.
    uint16_t                 mWindowStartMin;
    uint16_t                 mWindowEndMin;
    std::time_t              mSessionCloseAt;
    bool                     mOverrun;
    // Window (by date key) the user stopped by hand: not restarted.
    uint32_t                 mDoneWindowKey;

    // Buffered, not-yet-flushed epoch records
    Sleep::EpochRecord       mEpochBuf[Sleep::Config::kFlushEveryEpochs];
    uint16_t                 mEpochBufCount;
    uint16_t                 mFlushedEpochs;

    uint8_t                  mLiveHr;

    // Abort tracking
    uint8_t                  mBatteryPct;      // 0xFF = unknown
    uint8_t                  mCloseFlags;

    bool                     mHasSummary;      // slp_last.bin exists

    // Scratch for sendTimeline(): per-column stage tallies while
    // bucketing the night's epochs into screen columns.
    uint8_t                  mColCounts[CustomMessage::SleepTimelineData::kMaxColumns][3];

    // The whole session's records for the close-time pass (~10 KB; the
    // service object is statically allocated).
    Sleep::EpochRecord       mCloseRecs[Sleep::Config::kMaxSessionEpochs];

    void onStartGUI();
    void onStopGUI();

    // Host tests (SleepVue/Tests/Host) drive the private epoch, staging
    // and storage paths directly; the watch build never sees the peer.
    friend class ServiceTestPeer;

    void handleSensorData(uint16_t handle, SDK::Sensor::DataBatch& data);
    // One cleaned 1 Hz HR sample into the open epoch's aggregate.
    void addHrSample(uint8_t bpm, uint8_t trust);
    // HR cleaning gates (Sleep::Config kHr* knobs): trust, range, spike
    // confirmation. true = sample accepted into the epoch aggregate.
    bool acceptHrSample(uint8_t bpm, uint8_t trust);
    void resetEpochHr();      // clear the per-epoch sample buffer + flags

    // Start recording now: a manual start sets Flags::kManual. The night
    // belongs to the open window (or, outside one, to today's date) and
    // is due to end with that window (or the next one).
    void startTracking(bool manual);
    void stopTracking();      // manual stop or abort; uses mCloseFlags
    void closeEpochsIfDue();  // epoch boundaries in both states
    void closeCurrentEpoch();
    void idleEpochClosed();   // IDLE: settings reload + window-open check
    bool asleepNow() const;   // live wake rule not met and worn
    void resetLiveState();    // live staging/epoch state for a new session
    Sleep::Stage classifyEpoch(uint8_t movement, uint8_t hrMean) const;
    void flushEpochs();

    // HR probe (Sleep::Config::kBeatProbeEnabled): appends one CSV line
    // to the session's prb_YYYYMMDD.csv (open/seek-end/write/flush/close
    // per line — crash-safe). No-ops when the probe is disabled. This is
    // the raw 1 Hz trail behind every cleaned epoch (ADR-0005 evidence).
    char                     mProbeFile[24];
    void probeLine(const char* line);

    // Finalizes slp_cur.bin from the epoch records on flash (used by both
    // normal close and boot recovery): sleep-period pass, SLP2 header,
    // discard or archive.
    void finalizeSessionFile();
    // Boot: resume a slp_cur.bin from the still-open window, else close
    // it out. true = resumed (TRACKING).
    bool recoverInterruptedSession();
    // Reads the records of slp_cur.bin (SLP1 or SLP2) into mCloseRecs.
    uint16_t loadCurrentSession(Sleep::SessionHeader& hdr);

    // Recording window (settings.json written by the phone over FTS).
    void loadSettings();
    // Window containing t: its start (unix) and date key; false = t is
    // outside the window.
    bool windowAt(std::time_t t, std::time_t& start, uint32_t& key) const;
    // When a session started at t is due to end: the end of the window
    // containing t, else of the next window.
    std::time_t closeTimeFor(std::time_t t) const;
    bool windowRecorded(uint32_t key, std::time_t windowStart);

    void sendSessionState();
    void sendSummary();
    void sendTimeline();       // stage columns of slp_last.bin, streamed
    bool loadLastHeader(Sleep::SessionHeader& hdr);
    static bool readHeader(SDK::Kernel& kernel, const char* path, Sleep::SessionHeader& hdr);

    // Night index ring (slp_idx.bin), updated on every session close.
    void updateIndex(const Sleep::SessionHeader& hdr);
    void sendHistory();

    // Local wall-clock helpers
    static uint16_t localMinutes(std::time_t t);
    static uint32_t localDateKey(std::time_t t);

    static uint32_t ParseVersion(const char* str);
};

#endif
