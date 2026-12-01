#include "SDK/Messages/SensorLayerMessages.hpp"
#include "SDK/Messages/MessageGuard.hpp"

#include "SDK/SensorLayer/DataParsers/SensorDataParserHeartRate.hpp"
#include "SDK/SensorLayer/DataParsers/SensorDataParserMotionDetect.hpp"
#include "SDK/SensorLayer/DataParsers/SensorDataParserTouch.hpp"
#include "SDK/SensorLayer/DataParsers/SensorDataParserBatteryLevel.hpp"

#include "SDK/JSON/JsonStreamReader.hpp"

#include "Service.hpp"
#include "SleepFitWriter.hpp"
#include "SleepPeriod.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#define LOG_MODULE_PRX      "Service"
#define LOG_MODULE_LEVEL    LOG_LEVEL_DEBUG
#include "SDK/UnaLogger/Logger.h"

namespace
{

// Poll interval for the message loop; epoch boundaries and the periodic
// GUI state push are driven off this cadence.
constexpr uint32_t kPollMs = 1000;

// Push SESSION_STATE to an open GUI every N polls while TRACKING.
constexpr uint32_t kStatePushEveryPolls = 5;

} // namespace

Service::Service(SDK::Kernel& kernel)
    : mKernel(kernel)
    , mGUIStarted(false)
    , mState(CustomMessage::TrackingState::IDLE)
    , mSensorHr(SDK::Sensor::Type::HEART_RATE, 10.0f)
    , mSensorMotion(SDK::Sensor::Type::MOTION_DETECT, 0.0f)
    , mSensorTouch(SDK::Sensor::Type::TOUCH_DETECT, 0.0f)
    , mSensorBattery(SDK::Sensor::Type::BATTERY_LEVEL, 300.0f)
    , mBedEpoch(0)
    , mSessionKey(0)
    , mSessionStartMs(0)
    , mNextEpochCloseMs(0)
    , mEpochMovement(0)
    , mEpochHrSamples{}
    , mEpochHrCount(0)
    , mEpochHrExtra(0)
    , mEpochHrDropped(false)
    , mHrLastBpm(0)
    , mHrLastMs(0)
    , mHrPendingBpm(0)
    , mBaselineCount(0)
    , mBaselineBpm(0)
    , mBaselineWindowOpen(true)
    , mMoveWindow{}
    , mMoveWindowIdx(0)
    , mMoveWindowCount(0)
    , mMoveWindowSum(0)
    , mWakeWindow{}
    , mWakeWindowIdx(0)
    , mWakeWindowCount(0)
    , mWakeActiveSum(0)
    , mNoHrRun(0)
    // Worn until TOUCH_DETECT says otherwise: a missing touch event must
    // not turn a night into unworn epochs (stillness is caught at close).
    , mWornNow(true)
    , mEpochWorn(true)
    , mWindowStartMin(Sleep::Config::kWindowStartDefaultMin)
    , mWindowEndMin(Sleep::Config::kWindowEndDefaultMin)
    , mSessionCloseAt(0)
    , mOverrun(false)
    , mDoneWindowKey(0)
    , mEpochBufCount(0)
    , mFlushedEpochs(0)
    , mLiveHr(0)
    , mBatteryPct(0xFF)
    , mCloseFlags(0)
    , mHasSummary(false)
{}

Service::~Service()
{
    if (mSensorHr.isConnected()) {
        mSensorHr.disconnect();
    }
    if (mSensorMotion.isConnected()) {
        mSensorMotion.disconnect();
    }
    if (mSensorTouch.isConnected()) {
        mSensorTouch.disconnect();
    }
    if (mSensorBattery.isConnected()) {
        mSensorBattery.disconnect();
    }
}

void Service::run()
{
    LOG_INFO("thread started\n");

    loadSettings();
    if (!recoverInterruptedSession()) {
        mNextEpochCloseMs = mKernel.sys.getTimeMs() + Sleep::Config::kEpochSec * 1000;
    }
    mHasSummary = mKernel.fs.exist(Sleep::kLastFile);

    // Motion + touch run in both states (worn state, wake rule); HR +
    // battery join only while TRACKING.
    mSensorMotion.connect();
    mSensorTouch.connect();

    uint32_t statePushCountdown = 0;

    while (true) {
        SDK::MessageBase *msg;
        if (mKernel.comm.getMessage(msg, kPollMs)) {
            switch (msg->getType()) {
                case SDK::MessageType::COMMAND_APP_STOP:
                    LOG_INFO("Force exit from the application\n");
                    if (mState == CustomMessage::TrackingState::TRACKING) {
                        // Power-off / USB mass-storage: bank the epochs and
                        // leave slp_cur.bin — the next boot resumes it if
                        // the window is still open, else closes it out.
                        flushEpochs();
                    }
                    // We must release message because this is the last event.
                    mKernel.comm.releaseMessage(msg);
                    return;

                case SDK::MessageType::COMMAND_APP_NOTIF_GUI_RUN:
                    LOG_INFO("GUI is now running\n");
                    onStartGUI();
                    break;

                case SDK::MessageType::COMMAND_APP_NOTIF_GUI_STOP:
                    LOG_INFO("GUI has stopped\n");
                    onStopGUI();
                    break;

                case SDK::MessageType::EVENT_SENSOR_LAYER_DATA: {
                    auto* event = static_cast<SDK::Message::Sensor::EventData*>(msg);
                    SDK::Sensor::DataBatch batch(event->data, event->count, event->stride);
                    handleSensorData(event->handle, batch);
                    } break;

                case CustomMessage::TRACKING_TOGGLE:
                    if (mState == CustomMessage::TrackingState::TRACKING) {
                        mCloseFlags |= Sleep::Flags::kManual;
                        stopTracking();
                    } else {
                        startTracking(true);
                    }
                    sendSessionState();
                    break;

                case CustomMessage::SUMMARY_REQUEST:
                    sendSessionState();
                    sendSummary();
                    break;

                case CustomMessage::HISTORY_REQUEST:
                    sendHistory();
                    break;

                default:
                    break;
            }

            mKernel.comm.releaseMessage(msg);
        }

        closeEpochsIfDue(); // epoch boundaries in both states

        if (mState == CustomMessage::TrackingState::TRACKING
                && mGUIStarted && ++statePushCountdown >= kStatePushEveryPolls) {
            statePushCountdown = 0;
            sendSessionState();
        }
    }
}

void Service::onStartGUI()
{
    mGUIStarted = true;
    sendSessionState();
    sendSummary();
    sendTimeline();
}

void Service::onStopGUI()
{
    mGUIStarted = false;
    // Tracking continues with the GUI closed — that's the point.
}

// ---------------------------------------------------------------- sensors

void Service::handleSensorData(uint16_t handle, SDK::Sensor::DataBatch& data)
{
    // Motion + touch run in IDLE too (worn state carries into the session).
    if (mSensorMotion.matchesDriver(handle)) {
        for (uint16_t i = 0; i < data.size(); ++i) {
            SDK::SensorDataParser::MotionDetect p(data[i]);
            if (p.isDataValid()) {
                auto id = p.getID();
                if (id == SDK::SensorDataParser::MotionDetect::Motion::MOTION
                        || id == SDK::SensorDataParser::MotionDetect::Motion::SIG_MOTION) {
                    mEpochMovement++;
                }
                if (Sleep::Config::kBeatProbeEnabled
                        && mState == CustomMessage::TrackingState::TRACKING) {
                    char line[40];
                    snprintf(line, sizeof(line), "M,%lu,%u\n",
                             static_cast<unsigned long>(time(nullptr)),
                             static_cast<unsigned>(id));
                    probeLine(line);
                }
            }
        }
        return;
    }

    if (mSensorTouch.matchesDriver(handle)) {
        SDK::SensorDataParser::Touch p(data[0]);
        if (p.isDataValid()) {
            mWornNow = p.isTouched();
            if (mWornNow) {
                mEpochWorn = true;
            }
            if (Sleep::Config::kBeatProbeEnabled
                    && mState == CustomMessage::TrackingState::TRACKING) {
                // Worn-state trail: the replay needs it for unworn epochs.
                char line[40];
                snprintf(line, sizeof(line), "T,%lu,%u\n",
                         static_cast<unsigned long>(time(nullptr)),
                         mWornNow ? 1u : 0u);
                probeLine(line);
            }
        }
        return;
    }

    if (mState != CustomMessage::TrackingState::TRACKING) {
        return;
    }

    if (mSensorHr.matchesDriver(handle)) {
        for (uint16_t i = 0; i < data.size(); ++i) {
            SDK::SensorDataParser::HeartRate p(data[i]);
            if (p.isDataValid()) {
                uint8_t bpm = static_cast<uint8_t>(p.getBpm() + 0.5f);
                if (bpm == 0) {
                    continue; // sensor ramp-up, not a real sample
                }
                addHrSample(bpm, static_cast<uint8_t>(p.getTrustLevel() + 0.5f));
                if (Sleep::Config::kBeatProbeEnabled) {
                    char line[40];
                    snprintf(line, sizeof(line), "H,%lu,%u,%u\n",
                             static_cast<unsigned long>(time(nullptr)),
                             static_cast<unsigned>(p.getBpm() * 10.0f),
                             static_cast<unsigned>(p.getTrustLevel() + 0.5f));
                    probeLine(line);
                }
            }
        }
        return;
    }

    if (mSensorBattery.matchesDriver(handle)) {
        SDK::SensorDataParser::BatteryLevel p(data[0]);
        if (p.isDataValid()) {
            mBatteryPct = static_cast<uint8_t>(p.getCharge() + 0.5f);
            if (Sleep::Config::kBeatProbeEnabled) {
                char line[40];
                snprintf(line, sizeof(line), "C,%lu,%u\n",
                         static_cast<unsigned long>(time(nullptr)),
                         static_cast<unsigned>(mBatteryPct));
                probeLine(line);
            }
        }
    }
}

void Service::idleEpochClosed()
{
    mEpochMovement = 0;
    resetEpochHr();
    mEpochWorn = mWornNow;

    // The phone may have written new settings over FTS; they apply from
    // the next session on, never to a running one.
    loadSettings();

    std::time_t now = time(nullptr);
    std::time_t windowStart = 0;
    uint32_t key = 0;
    if (!windowAt(now, windowStart, key) || key == mDoneWindowKey) {
        return;
    }
    if (windowRecorded(key, windowStart)) {
        mDoneWindowKey = key;
        return;
    }
    LOG_INFO("recording window open (night %lu)\n", static_cast<unsigned long>(key));
    startTracking(false);
}

// ------------------------------------------------------------- state flow

void Service::resetLiveState()
{
    mEpochMovement = 0;
    resetEpochHr();
    mEpochWorn = mWornNow;
    mHrLastBpm = 0;
    mHrLastMs = 0;
    mHrPendingBpm = 0;
    mBaselineCount = 0;
    mBaselineBpm = 0;
    mBaselineWindowOpen = true;
    memset(mMoveWindow, 0, sizeof(mMoveWindow));
    mMoveWindowIdx = 0;
    mMoveWindowCount = 0;
    mMoveWindowSum = 0;
    memset(mWakeWindow, 0, sizeof(mWakeWindow));
    mWakeWindowIdx = 0;
    mWakeWindowCount = 0;
    mWakeActiveSum = 0;
    mNoHrRun = 0;
    mEpochBufCount = 0;
    mLiveHr = 0;
    mOverrun = false;
}

void Service::startTracking(bool manual)
{
    LOG_INFO("start tracking (%s)\n", manual ? "manual" : "window");

    std::time_t now = time(nullptr);
    std::time_t windowStart = 0;
    uint32_t key = 0;

    mState = CustomMessage::TrackingState::TRACKING;
    mBedEpoch = now;
    mSessionKey = windowAt(now, windowStart, key) ? key : localDateKey(now);
    mSessionCloseAt = closeTimeFor(now);
    mSessionStartMs = mKernel.sys.getTimeMs();
    mNextEpochCloseMs = mSessionStartMs + Sleep::Config::kEpochSec * 1000;
    resetLiveState();
    mFlushedEpochs = 0;
    mCloseFlags = manual ? Sleep::Flags::kManual : 0;

    // Placeholder header: session start now, stats rewritten at close.
    // This is what makes a crashed/interrupted night recoverable.
    Sleep::SessionHeader hdr{};
    memcpy(hdr.magic, "SLP2", 4);
    hdr.dateKey      = mSessionKey;
    hdr.sessionStart = static_cast<uint32_t>(mBedEpoch);
    hdr.flags        = mCloseFlags;
    hdr.headerSize   = sizeof(Sleep::SessionHeader);

    auto file = mKernel.fs.file(Sleep::kCurrentFile);
    if (file && file->open(true, true)) {
        size_t bw = 0;
        file->write(reinterpret_cast<const char*>(&hdr), sizeof(hdr), bw);
        file->flush();
        file->close();
    } else {
        LOG_INFO("failed to create %s\n", Sleep::kCurrentFile);
    }

    // Motion + touch stay connected across states; HR + battery are
    // TRACKING-only.
    // The battery is only sampled while tracking, so the last reading may
    // be a previous session's (2026-11-12/13: a critical 8% from before a
    // recharge aborted both nights in their first second). Wait for this
    // session's own sample before the battery abort can fire.
    mBatteryPct = 0xFF;
    mSensorHr.connect();
    mSensorBattery.connect();

    if (Sleep::Config::kBeatProbeEnabled) {
        // Fresh probe log per session (same-date re-track replaces it,
        // matching the night archive's "newest attempt wins" rule).
        snprintf(mProbeFile, sizeof(mProbeFile), "prb_%08lu.csv",
                 static_cast<unsigned long>(hdr.dateKey));
        {
            auto file = mKernel.fs.file(mProbeFile);
            if (file && file->open(true, true)) {
                file->flush();
                file->close();
            }
        }
        char line[40];
        snprintf(line, sizeof(line), "S,%lu\n",
                 static_cast<unsigned long>(mBedEpoch));
        probeLine(line);
        // (v0.9.0: the HEART_BEAT subscription and its K diagnostic are
        // gone — ADR-0002 proved the sensor absent. The probe now exists
        // purely as the raw 1 Hz HR trail.)
    }
}

void Service::stopTracking()
{
    LOG_INFO("stop tracking (flags 0x%02x)\n", mCloseFlags);

    if (Sleep::Config::kBeatProbeEnabled) {
        char line[40];
        snprintf(line, sizeof(line), "E,%lu,0x%02x\n",
                 static_cast<unsigned long>(time(nullptr)),
                 static_cast<unsigned>(mCloseFlags));
        probeLine(line);
    }

    mSensorHr.disconnect();
    mSensorBattery.disconnect();

    // Closed while its own window is still open (manual stop, battery):
    // that window's night is done — don't restart it.
    std::time_t windowStart = 0;
    uint32_t key = 0;
    if (windowAt(time(nullptr), windowStart, key) && key == mSessionKey) {
        mDoneWindowKey = key;
    }

    flushEpochs();
    finalizeSessionFile();

    mState = CustomMessage::TrackingState::IDLE;
}

bool Service::asleepNow() const
{
    return mWornNow
        && mNoHrRun < Sleep::Config::kOffWristNoHrEpochs
        && mWakeWindowCount >= Sleep::Config::kWakeWindowEpochs
        && mWakeActiveSum < Sleep::Config::kWakeMinActiveEpochs;
}

// ------------------------------------------------------- epoch processing

void Service::closeEpochsIfDue()
{
    uint32_t now = mKernel.sys.getTimeMs();

    while (static_cast<int32_t>(now - mNextEpochCloseMs) >= 0) {
        if (mState == CustomMessage::TrackingState::TRACKING) {
            closeCurrentEpoch();
        } else {
            idleEpochClosed();
            if (mState == CustomMessage::TrackingState::TRACKING) {
                // The window just opened: startTracking() set the first
                // epoch's boundary 30 s out. Adding another epoch here made
                // v0.9.0's auto-started sessions open with a 60 s epoch,
                // every later epoch 30 s off its timestamp (the 2026-09/10
                // probe replays mismatch on exactly that shift).
                break;
            }
        }
        mNextEpochCloseMs += Sleep::Config::kEpochSec * 1000;
    }

    if (mState != CustomMessage::TrackingState::TRACKING) {
        return;
    }

    // Safety abort
    if (mBatteryPct > 0 && mBatteryPct <= Sleep::Config::kBatteryAbortPct) {
        LOG_INFO("aborting: battery %u%%\n", mBatteryPct);
        mCloseFlags |= Sleep::Flags::kAbortedBattery;
        stopTracking();
        return;
    }
    if (mFlushedEpochs + mEpochBufCount >= Sleep::Config::kMaxSessionEpochs) {
        LOG_INFO("closing: session at its RAM cap\n");
        mCloseFlags |= Sleep::Flags::kOverrunCap;
        stopTracking();
        return;
    }

    // Window end: close, unless still asleep — then keep recording until
    // the wake rule fires, at most kOverrunMaxMin longer.
    std::time_t wall = time(nullptr);
    if (wall < mSessionCloseAt) {
        return;
    }
    if (wall >= mSessionCloseAt
                + static_cast<std::time_t>(Sleep::Config::kOverrunMaxMin) * 60) {
        LOG_INFO("closing: overrun cap\n");
        mCloseFlags |= Sleep::Flags::kOverrunCap;
        stopTracking();
        return;
    }
    if (!asleepNow()) {
        LOG_INFO("closing: window end%s\n", mOverrun ? " (woke in overrun)" : "");
        if (mOverrun) {
            mCloseFlags |= Sleep::Flags::kAutoWake;
        }
        stopTracking();
        return;
    }
    if (!mOverrun) {
        LOG_INFO("window end: still asleep, recording on\n");
        mOverrun = true;
    }
}

void Service::closeCurrentEpoch()
{
    // Off the wrist for the whole epoch: an unworn placeholder — no
    // movement, no HR, no stage that counts — but "active" for the wake
    // rule (a watch taken off in the morning means awake).
    const bool unworn = !mEpochWorn;
    if (unworn) {
        mEpochMovement = 0;
        resetEpochHr();
    }

    // Epoch HR = upper median of the accepted samples (sorted[n/2]);
    // hr_filter_study.py computes the same, so a night's .bin must match
    // its prb replay byte-for-byte. Insertion sort: <= 32 values.
    uint8_t hrMean = 0;
    if (mEpochHrCount > 0) {
        for (uint8_t i = 1; i < mEpochHrCount; ++i) {
            uint8_t v = mEpochHrSamples[i];
            uint8_t j = i;
            while (j > 0 && mEpochHrSamples[j - 1] > v) {
                mEpochHrSamples[j] = mEpochHrSamples[j - 1];
                --j;
            }
            mEpochHrSamples[j] = v;
        }
        hrMean = mEpochHrSamples[mEpochHrCount / 2];
    }

    // Rolling movement window first, so the current epoch is inside its
    // own trailing-20-min window when classified.
    {
        uint8_t mv = mEpochMovement > 10 ? 10 : mEpochMovement;
        uint16_t idx = mMoveWindowIdx % Sleep::Config::kDeepWindowEpochs;
        if (mMoveWindowCount < Sleep::Config::kDeepWindowEpochs) {
            mMoveWindow[idx] = mv;
            mMoveWindowSum += mv;
            ++mMoveWindowCount;
        } else {
            mMoveWindowSum -= mMoveWindow[idx];
            mMoveWindow[idx] = mv;
            mMoveWindowSum += mv;
        }
        ++mMoveWindowIdx;
    }

    // Wake rule window: per-epoch 0/1 "active" (any motion, or unworn).
    {
        uint8_t active = (unworn || mEpochMovement > 0) ? 1 : 0;
        uint16_t idx = mWakeWindowIdx % Sleep::Config::kWakeWindowEpochs;
        if (mWakeWindowCount < Sleep::Config::kWakeWindowEpochs) {
            mWakeWindow[idx] = active;
            mWakeActiveSum += active;
            ++mWakeWindowCount;
        } else {
            mWakeActiveSum -= mWakeWindow[idx];
            mWakeWindow[idx] = active;
            mWakeActiveSum += active;
        }
        ++mWakeWindowIdx;
    }
    // No HR for kOffWristNoHrEpochs straight: off the wrist for the wake
    // rule. Unworn epochs are already active above; the record is
    // unchanged (the replay gate compares records byte for byte).
    if (!unworn && mEpochHrCount == 0) {
        if (mNoHrRun < UINT16_MAX) {
            ++mNoHrRun;
        }
    } else {
        mNoHrRun = 0;
    }

    Sleep::Stage stage = classifyEpoch(mEpochMovement, hrMean);

    // Baseline: median of still-epoch HR means from the first
    // kBaselineWindowSec of the session, then frozen. A restless onset
    // (too few samples when the window would close) extends it.
    if (mBaselineWindowOpen) {
        uint32_t now = mKernel.sys.getTimeMs();
        if (now - mSessionStartMs >= Sleep::Config::kBaselineWindowSec * 1000
                && mBaselineCount >= Sleep::Config::kBaselineMinEpochs) {
            mBaselineWindowOpen = false; // freeze with what we have
        } else if (mEpochMovement == 0 && hrMean > 0
                   && mBaselineCount < Sleep::Config::kBaselineMaxSamples) {
            uint16_t i = mBaselineCount;
            while (i > 0 && mStillHr[i - 1] > hrMean) {
                mStillHr[i] = mStillHr[i - 1];
                --i;
            }
            mStillHr[i] = hrMean;
            ++mBaselineCount;
            if (mBaselineCount >= Sleep::Config::kBaselineMinEpochs) {
                mBaselineBpm = mStillHr[mBaselineCount / 2];
            }
        }
    }

    if (mEpochBufCount < Sleep::Config::kFlushEveryEpochs) {
        // Quality byte: every accepted sample counts (buffered or not),
        // capped by pack() at 63.
        uint16_t accepted = static_cast<uint16_t>(mEpochHrCount) + mEpochHrExtra;
        mEpochBuf[mEpochBufCount].bits = unworn
            ? Sleep::EpochRecord::packUnworn()
            : Sleep::EpochRecord::pack(stage, mEpochMovement, hrMean, 0,
                                       accepted > 63 ? 63 : static_cast<uint8_t>(accepted),
                                       mEpochHrDropped);
        ++mEpochBufCount;
    }
    const uint16_t index = static_cast<uint16_t>(mFlushedEpochs + mEpochBufCount - 1);
    if (mEpochBufCount >= Sleep::Config::kFlushEveryEpochs) {
        flushEpochs();
    }

    if (Sleep::Config::kBeatProbeEnabled) {
        // Epoch boundary marker: the replay splits the trail here, not by
        // wall-clock time (epochs run on the ms clock, which drifts from
        // the wall clock and jumps when the phone sets the time).
        char line[40];
        snprintf(line, sizeof(line), "B,%lu,%u\n",
                 static_cast<unsigned long>(time(nullptr)),
                 static_cast<unsigned>(index));
        probeLine(line);
    }

    mEpochMovement = 0;
    resetEpochHr();
    mEpochWorn = mWornNow;
}

Sleep::Stage Service::classifyEpoch(uint8_t movement, uint8_t hrMean) const
{
    if (movement >= Sleep::Config::kAwakeMovementCount) {
        return Sleep::Stage::AWAKE;
    }
    if (mBaselineBpm > 0 && hrMean > 0
            && mMoveWindowCount >= Sleep::Config::kDeepWindowEpochs
            && mMoveWindowSum <= Sleep::Config::kDeepMaxWindowMove
            && static_cast<uint16_t>(hrMean) * 100
               <= static_cast<uint16_t>(mBaselineBpm) * (100 - Sleep::Config::kDeepHrDropPct)) {
        return Sleep::Stage::DEEP;
    }
    return Sleep::Stage::LIGHT;
}

void Service::addHrSample(uint8_t bpm, uint8_t trust)
{
    // Cleaning gates (kHr* knobs): the probe nights showed up to 22% of
    // samples at trust 0/1 feeding straight into epoch means; rejected
    // samples only set the epoch's dropped flag, never the aggregate.
    if (acceptHrSample(bpm, trust)) {
        mLiveHr = bpm;
        if (mEpochHrCount < Sleep::Config::kEpochHrMaxSamples) {
            mEpochHrSamples[mEpochHrCount] = bpm;
            ++mEpochHrCount;
        } else if (mEpochHrExtra < 255) {
            ++mEpochHrExtra;
        }
    } else {
        mEpochHrDropped = true;
    }
}

// HR cleaning gates — must stay byte-exact with hr_filter_study.py's
// filter_epoch(), which replays the same prb_*.csv the probe writes.
bool Service::acceptHrSample(uint8_t bpm, uint8_t trust)
{
    using namespace Sleep::Config;
    if (trust < kHrMinTrust || bpm < kHrMinValidBpm || bpm > kHrMaxValidBpm) {
        return false;
    }
    uint32_t now = mKernel.sys.getTimeMs();
    if (mHrLastBpm != 0 && now - mHrLastMs <= kHrStaleSec * 1000) {
        uint8_t jump = bpm > mHrLastBpm ? bpm - mHrLastBpm : mHrLastBpm - bpm;
        if (jump > kHrSpikeJumpBpm) {
            uint8_t agree = 0;
            if (mHrPendingBpm != 0) {
                agree = bpm > mHrPendingBpm ? bpm - mHrPendingBpm : mHrPendingBpm - bpm;
            }
            if (mHrPendingBpm == 0 || agree > kHrSpikeConfirmBpm) {
                // First sighting of a big step: hold it, drop this sample.
                mHrPendingBpm = bpm;
                return false;
            }
            // Second sample agrees with the pending one: a real
            // transition, accept and clear.
        }
        mHrPendingBpm = 0;
    } else {
        // No chain yet, or the last accepted sample is stale: accept
        // unconditionally and re-arm.
        mHrPendingBpm = 0;
    }
    mHrLastBpm = bpm;
    mHrLastMs = now;
    return true;
}

void Service::resetEpochHr()
{
    mEpochHrCount = 0;
    mEpochHrExtra = 0;
    mEpochHrDropped = false;
}

// ---------------------------------------------------------------- storage

void Service::probeLine(const char* line)
{
    if (!Sleep::Config::kBeatProbeEnabled) {
        return;
    }
    auto file = mKernel.fs.file(mProbeFile);
    if (!file || !file->open(true, false)) {
        return;
    }
    file->seek(file->size());
    size_t bw = 0;
    file->write(line, strlen(line), bw);
    file->flush();
    file->close();
}

void Service::flushEpochs()
{
    if (mEpochBufCount == 0) {
        return;
    }

    auto file = mKernel.fs.file(Sleep::kCurrentFile);
    if (!file || !file->open(true, false)) {
        LOG_INFO("flush: open failed\n");
        return;
    }
    file->seek(sizeof(Sleep::SessionHeader)
               + mFlushedEpochs * sizeof(Sleep::EpochRecord));
    size_t bw = 0;
    file->write(reinterpret_cast<const char*>(mEpochBuf),
                mEpochBufCount * sizeof(Sleep::EpochRecord), bw);
    file->flush();
    file->close();

    mFlushedEpochs += mEpochBufCount;
    mEpochBufCount = 0;
}

uint16_t Service::loadCurrentSession(Sleep::SessionHeader& hdr)
{
    hdr = Sleep::SessionHeader{};
    if (!readHeader(mKernel, Sleep::kCurrentFile, hdr)) {
        return 0;
    }
    auto file = mKernel.fs.file(Sleep::kCurrentFile);
    if (!file || !file->open(false)) {
        return 0;
    }
    size_t size = file->size();
    uint32_t n = size > hdr.headerSize
        ? (size - hdr.headerSize) / sizeof(Sleep::EpochRecord) : 0;
    if (n > Sleep::Config::kMaxSessionEpochs) {
        n = Sleep::Config::kMaxSessionEpochs;
    }
    file->seek(hdr.headerSize);
    size_t br = 0;
    if (n > 0 && !file->read(reinterpret_cast<char*>(mCloseRecs),
                             n * sizeof(Sleep::EpochRecord), br)) {
        br = 0;
    }
    file->close();
    return static_cast<uint16_t>(br / sizeof(Sleep::EpochRecord));
}

void Service::finalizeSessionFile()
{
    // The records on flash are the truth — this same path serves a
    // normal close and boot recovery after interruption (SLP1 files from
    // pre-0.10.0 firmware included: they come out as SLP2).
    Sleep::SessionHeader hdr{};
    uint16_t n = loadCurrentSession(hdr);
    if (hdr.magic[0] == 0) {
        LOG_INFO("finalize: no readable session\n");
        mKernel.fs.remove(Sleep::kCurrentFile);
        return;
    }

    // Close-time pass (ADR-0007): stillness as unworn, the sleep period,
    // its restaging with a baseline from sleep onset, its totals.
    Sleep::Period::markStillAsUnworn(mCloseRecs, n);
    Sleep::Period::Span period = Sleep::Period::detect(mCloseRecs, n);
    Sleep::Period::restage(mCloseRecs, n, period);
    Sleep::Period::Stats st = Sleep::Period::summarize(mCloseRecs, n, period);

    const uint32_t start = hdr.sessionStart;
    memcpy(hdr.magic, "SLP2", 4);
    hdr.epochCount = n;
    hdr.sessionEnd = start + n * Sleep::Config::kEpochSec;
    hdr.sleepStart = period.empty() ? 0 : start + period.start * Sleep::Config::kEpochSec;
    hdr.sleepEnd   = period.empty() ? 0 : start + period.end * Sleep::Config::kEpochSec;
    hdr.totalMin   = st.totalMin;
    hdr.awakeMin   = st.awakeMin;
    hdr.lightMin   = st.lightMin;
    hdr.deepMin    = st.deepMin;
    hdr.remMin     = st.remMin;
    hdr.wornMin    = st.wornMin;
    hdr.hrMin      = st.hrMin;
    hdr.hrAvg      = st.hrAvg;
    hdr.hrMax      = st.hrMax;
    hdr.hrCoverage = st.hrCoverage;
    hdr.flags     |= mCloseFlags;
    hdr.headerSize = sizeof(Sleep::SessionHeader);
    hdr.trailerOffset = 0;

    if (n == 0 || st.wornMin < Sleep::Config::kMinWornMin) {
        // Worn too little to be a night: an evening on the charger, a
        // bench test, the watch lying still on a table. One real night
        // per date is the app's model — discard quietly.
        LOG_INFO("discarding session (%u epochs, worn %u min)\n", n, st.wornMin);
        mKernel.fs.remove(Sleep::kCurrentFile);
        return;
    }

    // Rewrite the whole file: restaged records, SLP2 header.
    {
        auto file = mKernel.fs.file(Sleep::kCurrentFile);
        if (!file || !file->open(true, true)) {
            LOG_INFO("finalize: rewrite failed\n");
            return;
        }
        size_t bw = 0;
        file->write(reinterpret_cast<const char*>(&hdr), sizeof(hdr), bw);
        file->write(reinterpret_cast<const char*>(mCloseRecs),
                    n * sizeof(Sleep::EpochRecord), bw);
        file->flush();
        file->close();
    }

    // Phone-sync spike: also emit a workout-style FIT activity of the
    // sleep period into Activity/YYYYMM/ (the folder the phone pulls).
    SleepFitWriter::exportNight(mKernel, hdr);

    // Archive the night and refresh the "last night" copy the GUI reads.
    char archive[24];
    snprintf(archive, sizeof(archive), "slp_%08lu.bin",
             static_cast<unsigned long>(hdr.dateKey));
    mKernel.fs.remove(archive); // keep the newest attempt at this date
    mKernel.fs.copy(Sleep::kCurrentFile, archive);
    mKernel.fs.copy(Sleep::kCurrentFile, Sleep::kLastFile);
    mKernel.fs.remove(Sleep::kCurrentFile);

    mHasSummary = true;
    LOG_INFO("session closed: %u epochs, sleep %u min, deep %u min\n",
             n, hdr.totalMin, hdr.deepMin);

    updateIndex(hdr);
    sendSummary();
    sendTimeline();
}

void Service::updateIndex(const Sleep::SessionHeader& hdr)
{
    Sleep::IndexHeader idx{};
    Sleep::IndexSlot slots[Sleep::kMaxNights];
    uint32_t count = 0;

    // Load existing ring (tolerate missing/corrupt: start fresh).
    {
        auto file = mKernel.fs.file(Sleep::kIndexFile);
        if (file && file->open(false)) {
            size_t br = 0;
            if (file->read(reinterpret_cast<char*>(&idx), sizeof(idx), br)
                    && br == sizeof(idx)
                    && memcmp(idx.magic, "SIDX", 4) == 0
                    && idx.version == 1) {
                count = idx.count <= Sleep::kMaxNights ? idx.count : Sleep::kMaxNights;
                size_t br2 = 0;
                file->read(reinterpret_cast<char*>(slots),
                           count * sizeof(Sleep::IndexSlot), br2);
                count = br2 / sizeof(Sleep::IndexSlot);
            }
            file->close();
        }
    }

    // Re-tracked night: newest attempt replaces the old date entry.
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (slots[i].dateKey != hdr.dateKey) {
            slots[kept++] = slots[i];
        }
    }
    if (kept > Sleep::kMaxNights - 1) {
        kept = Sleep::kMaxNights - 1;
    }

    // Newest first.
    for (uint32_t i = kept; i > 0; --i) {
        slots[i] = slots[i - 1];
    }
    // The sleep period's bed/wake (the session's when none was detected).
    Sleep::IndexSlot& s = slots[0];
    s.dateKey  = hdr.dateKey;
    s.bedMin   = localMinutes(hdr.sleepStart ? hdr.sleepStart : hdr.sessionStart);
    s.wakeMin  = localMinutes(hdr.sleepStart ? hdr.sleepEnd : hdr.sessionEnd);
    s.totalMin = hdr.totalMin;
    s.deepMin  = hdr.deepMin;
    s.lightMin = hdr.lightMin;
    s.awakeMin = hdr.awakeMin;
    s.hrAvg    = hdr.hrAvg;
    s.flags    = hdr.flags;
    ++kept;

    memcpy(idx.magic, "SIDX", 4);
    idx.version = 1;
    idx.count   = kept;

    auto file = mKernel.fs.file(Sleep::kIndexFile);
    if (file && file->open(true, true)) {
        size_t bw = 0;
        file->write(reinterpret_cast<const char*>(&idx), sizeof(idx), bw);
        file->write(reinterpret_cast<const char*>(slots),
                    kept * sizeof(Sleep::IndexSlot), bw);
        file->flush();
        file->close();
    }
}

void Service::sendHistory()
{
    if (!mGUIStarted) {
        return;
    }

    Sleep::IndexHeader idx{};
    Sleep::IndexSlot slots[CustomMessage::HistoryEntryData::kMaxRows];
    uint32_t count = 0;

    {
        auto file = mKernel.fs.file(Sleep::kIndexFile);
        if (!file || !file->open(false)) {
            return;
        }
        size_t br = 0;
        if (file->read(reinterpret_cast<char*>(&idx), sizeof(idx), br)
                && br == sizeof(idx)
                && memcmp(idx.magic, "SIDX", 4) == 0
                && idx.version == 1) {
            uint32_t want = idx.count;
            if (want > CustomMessage::HistoryEntryData::kMaxRows) {
                want = CustomMessage::HistoryEntryData::kMaxRows;
            }
            size_t br2 = 0;
            file->read(reinterpret_cast<char*>(slots),
                       want * sizeof(Sleep::IndexSlot), br2);
            count = br2 / sizeof(Sleep::IndexSlot);
        }
        file->close();
    }

    for (uint32_t i = 0; i < count; ++i) {
        CustomMessage::HistoryEntryData d{};
        d.dateKey  = slots[i].dateKey;
        d.bedMin   = slots[i].bedMin;
        d.wakeMin  = slots[i].wakeMin;
        d.totalMin = slots[i].totalMin;
        d.deepMin  = slots[i].deepMin;
        d.lightMin = slots[i].lightMin;
        d.awakeMin = slots[i].awakeMin;
        d.hrAvg    = slots[i].hrAvg;
        d.flags    = slots[i].flags;
        d.row      = static_cast<uint8_t>(i);
        d.rowCount = static_cast<uint8_t>(count);
        SDK::send_msg<CustomMessage::HistoryEntry>(mKernel, d);
    }
}

bool Service::recoverInterruptedSession()
{
    if (!mKernel.fs.exist(Sleep::kCurrentFile)) {
        return false;
    }

    Sleep::SessionHeader hdr{};
    size_t size = 0;
    {
        auto file = mKernel.fs.file(Sleep::kCurrentFile);
        if (file && file->open(false)) {
            size = file->size();
            file->close();
        }
    }
    if (!readHeader(mKernel, Sleep::kCurrentFile, hdr) || size < hdr.headerSize) {
        LOG_INFO("dropping unreadable %s\n", Sleep::kCurrentFile);
        mKernel.fs.remove(Sleep::kCurrentFile);
        return false;
    }
    uint32_t records = (size - hdr.headerSize) / sizeof(Sleep::EpochRecord);

    // Still inside the session's window (before its planned end): resume
    // it, padding the downtime with unworn epochs, so a reboot or a USB
    // connection doesn't split the night.
    std::time_t now = time(nullptr);
    std::time_t start = static_cast<std::time_t>(hdr.sessionStart);
    std::time_t written = start + static_cast<std::time_t>(records) * Sleep::Config::kEpochSec;
    bool slp2 = memcmp(hdr.magic, "SLP2", 4) == 0;
    if (slp2 && now >= written && now < closeTimeFor(start)
            && records < Sleep::Config::kMaxSessionEpochs) {
        uint32_t gap = static_cast<uint32_t>((now - written) / Sleep::Config::kEpochSec);
        if (records + gap > Sleep::Config::kMaxSessionEpochs - 1) {
            gap = Sleep::Config::kMaxSessionEpochs - 1 - records;
        }
        LOG_INFO("resuming session (%lu epochs, %lu-epoch gap)\n",
                 static_cast<unsigned long>(records), static_cast<unsigned long>(gap));

        mState = CustomMessage::TrackingState::TRACKING;
        mBedEpoch = start;
        mSessionKey = hdr.dateKey;
        mSessionCloseAt = closeTimeFor(start);
        uint32_t nowMs = mKernel.sys.getTimeMs();
        mSessionStartMs = nowMs - static_cast<uint32_t>(now - start) * 1000;
        mNextEpochCloseMs = nowMs + Sleep::Config::kEpochSec * 1000;
        resetLiveState();
        mFlushedEpochs = static_cast<uint16_t>(records);
        mCloseFlags = static_cast<uint8_t>((hdr.flags & Sleep::Flags::kManual)
                                           | Sleep::Flags::kInterrupted);
        for (uint32_t i = 0; i < gap; ++i) {
            mEpochBuf[mEpochBufCount++].bits = Sleep::EpochRecord::packUnworn();
            if (mEpochBufCount >= Sleep::Config::kFlushEveryEpochs) {
                flushEpochs();
            }
        }
        flushEpochs();

        mSensorHr.connect();
        mSensorBattery.connect();
        // The probe trail continues in the same file (appended, not reset).
        snprintf(mProbeFile, sizeof(mProbeFile), "prb_%08lu.csv",
                 static_cast<unsigned long>(hdr.dateKey));
        return true;
    }

    LOG_INFO("closing out interrupted session\n");
    mCloseFlags = Sleep::Flags::kInterrupted;
    finalizeSessionFile();
    mFlushedEpochs = 0;
    mCloseFlags = 0;
    return false;
}

// --------------------------------------------------------------- GUI push

void Service::sendSessionState()
{
    if (!mGUIStarted) {
        return;
    }
    CustomMessage::SessionStateData d{};
    d.state = mState;
    d.aborted = mCloseFlags;
    d.liveHr = mLiveHr;
    d.hasSummary = mHasSummary ? 1 : 0;
    d.windowStartMin = mWindowStartMin;
    d.windowEndMin = mWindowEndMin;
    if (mState == CustomMessage::TrackingState::TRACKING) {
        d.elapsedMin = static_cast<uint16_t>(
            (mKernel.sys.getTimeMs() - mSessionStartMs) / 60000);
        d.untilMin = localMinutes(mOverrun
            ? mSessionCloseAt + static_cast<std::time_t>(Sleep::Config::kOverrunMaxMin) * 60
            : mSessionCloseAt);
    }
    SDK::send_msg<CustomMessage::SessionState>(mKernel, d);
}

void Service::sendSummary()
{
    if (!mGUIStarted) {
        return;
    }
    Sleep::SessionHeader hdr;
    if (!mHasSummary || !loadLastHeader(hdr)) {
        return;
    }
    CustomMessage::SleepSummaryData d{};
    d.dateKey  = hdr.dateKey;
    d.bedMin   = localMinutes(hdr.sleepStart ? hdr.sleepStart : hdr.sessionStart);
    d.wakeMin  = localMinutes(hdr.sleepStart ? hdr.sleepEnd : hdr.sessionEnd);
    d.totalMin = hdr.totalMin;
    d.awakeMin = hdr.awakeMin;
    d.lightMin = hdr.lightMin;
    d.deepMin  = hdr.deepMin;
    d.hrMin = hdr.hrMin;
    d.hrAvg = hdr.hrAvg;
    d.hrMax = hdr.hrMax;
    d.flags = hdr.flags;
    SDK::send_msg<CustomMessage::SleepSummary>(mKernel, d);
}

void Service::sendTimeline()
{
    if (!mGUIStarted) {
        return;
    }

    using Tl = CustomMessage::SleepTimelineData;

    // The sleep period only; unworn epochs inside it are skipped.
    Sleep::SessionHeader hdr;
    uint16_t first = 0, count = 0;
    if (mHasSummary && loadLastHeader(hdr) && hdr.sleepStart >= hdr.sessionStart
            && hdr.sleepEnd > hdr.sleepStart) {
        first = static_cast<uint16_t>((hdr.sleepStart - hdr.sessionStart) / Sleep::Config::kEpochSec);
        count = static_cast<uint16_t>((hdr.sleepEnd - hdr.sleepStart) / Sleep::Config::kEpochSec);
        if (first >= hdr.epochCount) {
            count = 0;
        } else if (count > hdr.epochCount - first) {
            count = hdr.epochCount - first;
        }
    }
    if (count > 0) {
        // Bucket epochs into screen columns: column c covers epochs
        // [c*N/C, (c+1)*N/C); majority stage wins, ties go lighter
        // (conservative: a mixed slice reads as the lighter stage).
        memset(mColCounts, 0, sizeof(mColCounts));

        auto file = mKernel.fs.file(Sleep::kLastFile);
        uint16_t done = 0;
        if (file && file->open(false)) {
            file->seek(hdr.headerSize + first * sizeof(Sleep::EpochRecord));
            Sleep::EpochRecord recs[64];
            while (done < count) {
                uint16_t want = count - done;
                if (want > 64) {
                    want = 64;
                }
                size_t br = 0;
                if (!file->read(reinterpret_cast<char*>(recs),
                                want * sizeof(Sleep::EpochRecord), br)
                        || br != want * sizeof(Sleep::EpochRecord)) {
                    break; // truncated file: treat as no timeline
                }
                for (uint16_t i = 0; i < want; ++i) {
                    uint32_t col = static_cast<uint32_t>(done + i)
                                   * Tl::kMaxColumns / count;
                    uint8_t st = static_cast<uint8_t>(recs[i].stage());
                    if (!recs[i].unworn() && st <= 2 && mColCounts[col][st] < 255) {
                        ++mColCounts[col][st];
                    }
                }
                done += want;
            }
            file->close();
        }

        if (done == count) {
            for (uint8_t ch = 0; ch < Tl::kChunks; ++ch) {
                CustomMessage::SleepTimelineData d{};
                d.dateKey = hdr.dateKey;
                d.epochCount = count;
                d.chunk = ch;
                d.chunkCount = Tl::kChunks;
                for (uint8_t c = 0; c < Tl::kColumnsPerChunk; ++c) {
                    uint16_t col = ch * Tl::kColumnsPerChunk + c;
                    uint8_t a = mColCounts[col][0];
                    uint8_t l = mColCounts[col][1];
                    uint8_t dp = mColCounts[col][2];
                    uint8_t st = (a >= l && a >= dp) ? 0 : (l >= dp ? 1 : 2);
                    d.columns[c / 4] |= static_cast<uint8_t>(st << ((c % 4) * 2));
                }
                SDK::send_msg<CustomMessage::SleepTimeline>(mKernel, d);
            }
            return;
        }
    }

    // No timeline: single marker so the GUI hides the bar.
    CustomMessage::SleepTimelineData none{};
    none.chunkCount = 0;
    SDK::send_msg<CustomMessage::SleepTimeline>(mKernel, none);
}

bool Service::loadLastHeader(Sleep::SessionHeader& hdr)
{
    return readHeader(mKernel, Sleep::kLastFile, hdr);
}

bool Service::readHeader(SDK::Kernel& kernel, const char* path, Sleep::SessionHeader& hdr)
{
    auto file = kernel.fs.file(path);
    if (!file || !file->open(false)) {
        return false;
    }
    char raw[sizeof(Sleep::SessionHeader)] = {};
    size_t br = 0;
    file->read(raw, sizeof(raw), br);
    file->close();

    if (br == sizeof(Sleep::SessionHeader) && memcmp(raw, "SLP2", 4) == 0) {
        memcpy(&hdr, raw, sizeof(hdr));
        return hdr.headerSize >= sizeof(Sleep::SessionHeader);
    }
    if (br >= sizeof(Sleep::SessionHeaderV1) && memcmp(raw, "SLP1", 4) == 0) {
        // Pre-0.10.0 night: the session is the sleep period.
        Sleep::SessionHeaderV1 v1;
        memcpy(&v1, raw, sizeof(v1));
        hdr = Sleep::SessionHeader{};
        memcpy(hdr.magic, "SLP1", 4);
        hdr.dateKey      = v1.dateKey;
        hdr.sessionStart = v1.bedEpoch;
        hdr.sessionEnd   = v1.wakeEpoch;
        hdr.sleepStart   = v1.wakeEpoch ? v1.bedEpoch : 0;
        hdr.sleepEnd     = v1.wakeEpoch;
        hdr.epochCount   = v1.epochCount;
        hdr.totalMin     = v1.totalMin;
        hdr.awakeMin     = v1.awakeMin;
        hdr.lightMin     = v1.lightMin;
        hdr.deepMin      = v1.deepMin;
        hdr.wornMin      = v1.totalMin;
        hdr.hrMin        = v1.hrMin;
        hdr.hrAvg        = v1.hrAvg;
        hdr.hrMax        = v1.hrMax;
        hdr.hrCoverage   = v1.hrCoverage;
        hdr.flags        = v1.flags;
        hdr.headerSize   = sizeof(Sleep::SessionHeaderV1);
        return true;
    }
    return false;
}

// ---------------------------------------------------------- record window

void Service::loadSettings()
{
    uint16_t start = Sleep::Config::kWindowStartDefaultMin;
    uint16_t end = Sleep::Config::kWindowEndDefaultMin;

    auto file = mKernel.fs.file(Sleep::kSettingsFile);
    if (file && file->open(false)) {
        char buf[256];
        size_t br = 0;
        file->read(buf, sizeof(buf) - 1, br);
        file->close();
        buf[br] = '\0';
        SDK::JsonStreamReader reader(buf, br);
        int32_t s = -1, e = -1;
        if (br > 0 && reader.validate()
                && reader.get("windowStartMin", s) && reader.get("windowEndMin", e)
                && s >= 0 && s < 1440 && e >= 0 && e < 1440) {
            uint16_t len = static_cast<uint16_t>((e - s + 1440) % 1440);
            if (len >= Sleep::Config::kWindowMinLenMin && len <= Sleep::Config::kWindowMaxLenMin) {
                start = static_cast<uint16_t>(s);
                end = static_cast<uint16_t>(e);
            }
        }
    }

    if (start != mWindowStartMin || end != mWindowEndMin) {
        LOG_INFO("recording window %02u:%02u-%02u:%02u\n",
                 start / 60, start % 60, end / 60, end % 60);
        mWindowStartMin = start;
        mWindowEndMin = end;
    }
}

bool Service::windowAt(std::time_t t, std::time_t& start, uint32_t& key) const
{
    std::tm tm {};
    localtime_r(&t, &tm);
    uint16_t tod = static_cast<uint16_t>(tm.tm_hour * 60 + tm.tm_min);
    uint16_t len = static_cast<uint16_t>((mWindowEndMin - mWindowStartMin + 1440) % 1440);
    uint16_t since = static_cast<uint16_t>((tod - mWindowStartMin + 1440) % 1440);
    if (since >= len) {
        return false;
    }
    start = t - static_cast<std::time_t>(since) * 60 - tm.tm_sec;
    key = localDateKey(start);
    return true;
}

std::time_t Service::closeTimeFor(std::time_t t) const
{
    uint16_t len = static_cast<uint16_t>((mWindowEndMin - mWindowStartMin + 1440) % 1440);
    std::time_t start = 0;
    uint32_t key = 0;
    if (!windowAt(t, start, key)) {
        // Outside the window (a manual start): the next window's end.
        std::tm tm {};
        localtime_r(&t, &tm);
        uint16_t tod = static_cast<uint16_t>(tm.tm_hour * 60 + tm.tm_min);
        uint16_t until = static_cast<uint16_t>((mWindowStartMin - tod + 1440) % 1440);
        start = t - tm.tm_sec + static_cast<std::time_t>(until) * 60;
    }
    return start + static_cast<std::time_t>(len) * 60;
}

bool Service::windowRecorded(uint32_t key, std::time_t windowStart)
{
    // A kept night at this date that reached into the window. (A daytime
    // nap filed under the same date doesn't count — the window's night
    // replaces it.)
    char archive[24];
    snprintf(archive, sizeof(archive), "slp_%08lu.bin", static_cast<unsigned long>(key));
    Sleep::SessionHeader hdr{};
    return readHeader(mKernel, archive, hdr)
        && static_cast<std::time_t>(hdr.sessionEnd) > windowStart;
}

// ------------------------------------------------------------------- time

uint16_t Service::localMinutes(std::time_t t)
{
    std::tm tm {};
    localtime_r(&t, &tm);
    return static_cast<uint16_t>(tm.tm_hour * 60 + tm.tm_min);
}

uint32_t Service::localDateKey(std::time_t t)
{
    std::tm tm {};
    localtime_r(&t, &tm);
    return static_cast<uint32_t>((tm.tm_year + 1900) * 10000
                                 + (tm.tm_mon + 1) * 100 + tm.tm_mday);
}

uint32_t Service::ParseVersion(const char* str)
{
    if (str == nullptr) {
        return 0;
    }

    typedef union {
        struct {
            uint8_t patch;
            uint8_t minor;
            uint8_t major;
        };
        uint32_t u32;
    } FirmwareVersion_t;

    FirmwareVersion_t v{};

    int major, minor, patch;

    if (sscanf(str, "%d.%d.%d", &major, &minor, &patch) == 3) {
        v.major = static_cast<uint8_t>(major);
        v.minor = static_cast<uint8_t>(minor);
        v.patch = static_cast<uint8_t>(patch);
        return v.u32;
    }

    return 0;
}
