// Real recorded nights (nights/, gitignored — these tests skip on a
// checkout without them).
//
//  * Recovery: every SLP1 slp_*.bin (pre-0.10.0: session == sleep
//    period), reduced to the placeholder header the watch writes at
//    session start, must close out as an SLP2 night exactly as the spec
//    says — records outside the period untouched, header totals
//    recomputed independently here over the period. Set
//    SLEEPVUE_SLP2_DUMP=<dir> to keep the converted nights.
//  * Replay gate: for every SLP2 night (v0.10.0+) with a probe trail, the
//    raw 1 Hz HR, motion and worn-state trail (prb_*.csv) replayed
//    through the service must reproduce the .bin the watch wrote, byte
//    for byte past the date and flags. This is hr_filter_study.py
//    --compare run against the firmware code itself.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ServiceTestPeer.hpp"

using namespace Sleep;
using namespace Sleep::Config;
namespace fs = std::filesystem;

namespace {

std::string slurp(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// slp_YYYYMMDD.bin files in the nights directory, oldest first.
std::vector<fs::path> nightFiles()
{
    std::vector<fs::path> out;
    fs::path dir(SLEEPVUE_NIGHTS_DIR);
    if (!fs::is_directory(dir)) {
        return out;
    }
    for (const auto& e : fs::directory_iterator(dir)) {
        std::string n = e.path().filename().string();
        if (n.size() == 16 && n.rfind("slp_", 0) == 0 && n.substr(12) == ".bin"
                && std::all_of(n.begin() + 4, n.begin() + 12, ::isdigit)) {
            out.push_back(e.path());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Period totals from the records, straight from the spec in
// SleepTypes.hpp (sorted-vector percentiles, not the histogram walk the
// firmware uses).
void expectPeriodTotals(const NightView& v)
{
    uint32_t first = v.hdr.sleepStart ? (v.hdr.sleepStart - v.hdr.sessionStart) / kEpochSec : 0;
    uint32_t end = v.hdr.sleepStart ? (v.hdr.sleepEnd - v.hdr.sessionStart) / kEpochSec : 0;
    unsigned worn = 0, n = 0, a = 0, l = 0, d = 0;
    std::vector<uint8_t> hrs;
    for (size_t i = 0; i < v.epochs.size(); ++i) {
        const EpochRecord& e = v.epochs[i];
        worn += e.unworn() ? 0 : 1;
        if (i < first || i >= end || e.unworn()) {
            continue;
        }
        ++n;
        switch (e.stage()) {
            case Stage::AWAKE: ++a; break;
            case Stage::LIGHT: ++l; break;
            case Stage::DEEP:  ++d; break;
        }
        if (e.hrBpm() > 0) {
            hrs.push_back(e.hrBpm());
        }
    }
    std::sort(hrs.begin(), hrs.end());
    EXPECT_EQ(v.hdr.wornMin, worn * kEpochSec / 60);
    EXPECT_EQ(v.hdr.totalMin, n * kEpochSec / 60);
    EXPECT_EQ(v.hdr.awakeMin, a * kEpochSec / 60);
    EXPECT_EQ(v.hdr.lightMin, l * kEpochSec / 60);
    EXPECT_EQ(v.hdr.deepMin, d * kEpochSec / 60);
    if (hrs.empty()) {
        EXPECT_EQ(v.hdr.hrAvg, 0);
        return;
    }
    size_t k = hrs.size();
    unsigned sum = 0;
    for (uint8_t b : hrs) sum += b;
    EXPECT_EQ(v.hdr.hrMin, hrs[(5 * (k - 1)) / 100]);
    EXPECT_EQ(v.hdr.hrMax, hrs[(95 * (k - 1)) / 100]);
    EXPECT_EQ(v.hdr.hrAvg, sum / k);
    EXPECT_EQ(v.hdr.hrCoverage, n ? hrs.size() * 100 / n : 0);
}

// Motion-free runs of kMaxStillEpochs or more, as the close marks them.
std::vector<EpochRecord> withStillAsUnworn(std::vector<EpochRecord> recs)
{
    size_t run = 0;
    for (size_t i = 0; i <= recs.size(); ++i) {
        if (i < recs.size() && recs[i].movement() == 0) {
            ++run;
            continue;
        }
        if (run >= kMaxStillEpochs) {
            for (size_t k = i - run; k < i; ++k) {
                recs[k].bits = EpochRecord::packUnworn();
            }
        }
        run = 0;
    }
    return recs;
}

std::string asPlaceholder(const std::string& night)
{
    SessionHeaderV1 rec{};
    std::memcpy(&rec, night.data(), sizeof(rec));
    SessionHeaderV1 ph{};
    std::memcpy(ph.magic, rec.magic, 4);
    ph.dateKey = rec.dateKey;
    ph.bedEpoch = rec.bedEpoch;
    return std::string(reinterpret_cast<const char*>(&ph), sizeof(ph))
         + night.substr(sizeof(SessionHeaderV1));
}

struct ProbeSample {
    uint32_t t;
    uint8_t bpm;    // 0: a worn-state line, trust carries worn 0/1
    uint8_t trust;
    bool boundary = false;  // B line: the watch closed an epoch here
};

bool loadProbe(const fs::path& p, uint32_t& start, std::vector<ProbeSample>& out)
{
    std::ifstream in(p);
    if (!in) {
        return false;
    }
    std::string line;
    start = 0;
    while (std::getline(in, line)) {
        if (line.size() < 2 || line[1] != ',') {
            continue;
        }
        unsigned long t = 0;
        unsigned a = 0, b = 0;
        if (line[0] == 'S' && std::sscanf(line.c_str() + 2, "%lu", &t) == 1) {
            start = static_cast<uint32_t>(t);
        } else if (line[0] == 'H' && start != 0
                   && std::sscanf(line.c_str() + 2, "%lu,%u,%u", &t, &a, &b) == 3) {
            // The watch logs bpm x10 truncated, and rounds when it uses it.
            out.push_back({static_cast<uint32_t>(t),
                           static_cast<uint8_t>((a + 5) / 10),
                           static_cast<uint8_t>(b)});
        } else if (line[0] == 'T' && start != 0
                   && std::sscanf(line.c_str() + 2, "%lu,%u", &t, &a) == 2) {
            out.push_back({static_cast<uint32_t>(t), 0, static_cast<uint8_t>(a)});
        } else if (line[0] == 'B' && start != 0
                   && std::sscanf(line.c_str() + 2, "%lu,%u", &t, &a) == 2) {
            out.push_back({static_cast<uint32_t>(t), 0, 0, true});
        }
    }
    return start != 0;
}

} // namespace

TEST(RealNights, RecoveryClosesEveryRecordedNightOutAsSlp2)
{
    auto nights = nightFiles();
    if (nights.empty()) {
        GTEST_SKIP() << "no recorded nights in " << SLEEPVUE_NIGHTS_DIR;
    }

    int checked = 0;
    for (const auto& path : nights) {
        SCOPED_TRACE(path.filename().string());
        std::string recorded = slurp(path);
        NightView rv(recorded);
        ASSERT_TRUE(rv.ok);
        if (!rv.slp1) {
            continue;  // SLP2 nights are covered by the replay gate
        }
        ++checked;
        std::vector<EpochRecord> marked = withStillAsUnworn(rv.epochs);
        unsigned worn = 0;
        for (const auto& e : marked) worn += e.unworn() ? 0 : 1;
        bool kept = worn * kEpochSec / 60 >= kMinWornMin;

        ServiceHarness h;
        h.k.fileSystem.seedFile(kCurrentFile, asPlaceholder(recorded));
        EXPECT_FALSE(h.peer.recover());
        EXPECT_FALSE(h.exists(kCurrentFile));

        std::string out = dateFile(rv.v1.dateKey);
        ASSERT_EQ(h.exists(out), kept);
        if (!kept) {
            continue;
        }
        if (const char* dump = std::getenv("SLEEPVUE_SLP2_DUMP")) {
            // The night as v0.10.0 closes it, for plot_night.py & co.
            std::ofstream(fs::path(dump) / out, std::ios::binary) << h.read(out);
        }
        NightView v(h.read(out));
        ASSERT_TRUE(v.ok);
        ASSERT_FALSE(v.slp1);
        EXPECT_EQ(v.hdr.dateKey, rv.v1.dateKey);
        EXPECT_EQ(v.hdr.sessionStart, rv.v1.bedEpoch);
        EXPECT_EQ(v.hdr.sessionEnd, rv.v1.wakeEpoch);
        EXPECT_EQ(v.hdr.epochCount, rv.v1.epochCount);
        EXPECT_EQ(v.hdr.flags, Flags::kInterrupted);
        ASSERT_EQ(v.epochs.size(), marked.size());

        // Inside the period only the stage bits may change (restaged from
        // sleep onset); outside it the records stay as recorded. A worn
        // night without sleep (2026-09-23, a 06:39-10:42 morning capture)
        // is kept with no period at all.
        uint32_t first = 0, end = 0;
        if (v.hdr.sleepStart != 0) {
            first = (v.hdr.sleepStart - v.hdr.sessionStart) / kEpochSec;
            end = (v.hdr.sleepEnd - v.hdr.sessionStart) / kEpochSec;
            ASSERT_LT(first, end);
        } else {
            EXPECT_EQ(v.hdr.sleepEnd, 0u);
        }
        ASSERT_LE(end, v.epochs.size());
        for (size_t i = 0; i < v.epochs.size(); ++i) {
            uint32_t mask = (i >= first && i < end) ? ~EpochRecord::kStageMask : ~0u;
            ASSERT_EQ(v.epochs[i].bits & mask, marked[i].bits & mask) << "epoch " << i;
        }
        expectPeriodTotals(v);
    }
    if (checked == 0) {
        GTEST_SKIP() << "no SLP1 nights in " << SLEEPVUE_NIGHTS_DIR;
    }
}

TEST(RealNights, ProbeReplayMatchesTheWatchByteForByte)
{
    const char* dumpDir = std::getenv("SLEEPVUE_REPLAY_DUMP");
    int gated = 0;

    for (const auto& path : nightFiles()) {
        std::string date = path.filename().string().substr(4, 8);
        fs::path prb = path.parent_path() / ("prb_" + date + ".csv");
        uint32_t start = 0;
        std::vector<ProbeSample> samples;
        if (!loadProbe(prb, start, samples)) {
            continue;
        }
        SCOPED_TRACE(path.filename().string());
        std::string recorded = slurp(path);
        NightView rv(recorded);
        ASSERT_TRUE(rv.ok);
        // SLP2 nights replay in full; a resumed night has a hole the
        // trail can't fill. SLP1 nights only dump (for the Python tool).
        bool gate = !rv.slp1 && !(rv.hdr.flags & Flags::kInterrupted);
        if (!gate && dumpDir == nullptr) {
            continue;
        }
        ASSERT_EQ(start, rv.slp1 ? rv.v1.bedEpoch : rv.hdr.sessionStart);

        ServiceHarness h(start);
        const uint32_t base = h.k.system.nowMs;
        auto setClock = [&](uint32_t t) {
            h.k.system.nowMs = base + (t - start) * 1000;
            HostClock::set(t);
        };
        h.peer.startTracking();
        // v0.10.0 trails mark each epoch boundary (B lines); older ones
        // are split by wall-clock time, which drifts from the watch's
        // epoch clock.
        bool marked = std::any_of(samples.begin(), samples.end(),
                                  [](const ProbeSample& x) { return x.boundary; });
        size_t s = 0;
        for (size_t i = 0; i < rv.epochs.size(); ++i) {
            uint32_t end = start + static_cast<uint32_t>((i + 1) * kEpochSec);
            for (; s < samples.size(); ++s) {
                if (marked ? samples[s].boundary : samples[s].t >= end) {
                    break;
                }
                setClock(samples[s].t);
                if (samples[s].bpm == 0) {
                    h.peer.setWorn(samples[s].trust != 0);
                } else {
                    h.peer.hr(samples[s].bpm, samples[s].trust);
                }
            }
            if (marked && s < samples.size()) {
                end = samples[s].t;
                ++s;  // consume this epoch's B line
            }
            h.peer.motion(rv.epochs[i].unworn() ? 0 : rv.epochs[i].movement());
            setClock(end);
            h.peer.closeEpoch();
        }
        h.peer.flush();

        if (dumpDir != nullptr) {
            NightView cur(h.read(kCurrentFile));
            std::ofstream d(fs::path(dumpDir) / ("replay_" + date + ".csv"));
            for (size_t i = 0; i < cur.epochs.size(); ++i) {
                d << i << ',' << int(cur.epochs[i].hrBpm()) << ','
                  << int(cur.epochs[i].hrSamples()) << ','
                  << (cur.epochs[i].hrDropped() ? 1 : 0) << ','
                  << int(static_cast<uint8_t>(cur.epochs[i].stage())) << '\n';
            }
        }
        if (!gate) {
            continue;
        }

        ++gated;
        h.peer.stopTracking(rv.hdr.flags);
        std::string out = h.read(dateFile(rv.hdr.dateKey));
        ASSERT_EQ(out.size(), recorded.size());
        NightView v(out);
        size_t mismatches = 0;
        for (size_t i = 0; i < v.epochs.size(); ++i) {
            if (v.epochs[i].bits != rv.epochs[i].bits && mismatches++ < 10) {
                ADD_FAILURE() << "epoch " << i << ": replay hr " << int(v.epochs[i].hrBpm())
                              << " n " << int(v.epochs[i].hrSamples())
                              << " stage " << int(static_cast<uint8_t>(v.epochs[i].stage()))
                              << " vs watch hr " << int(rv.epochs[i].hrBpm())
                              << " n " << int(rv.epochs[i].hrSamples())
                              << " stage " << int(static_cast<uint8_t>(rv.epochs[i].stage()));
            }
        }
        EXPECT_EQ(mismatches, 0u);
        // Past magic and date key (which window the replay falls in
        // depends on the settings at the time), up to the flags.
        EXPECT_EQ(std::memcmp(out.data() + 8, recorded.data() + 8,
                              offsetof(SessionHeader, flags) - 8), 0);
    }

    if (gated == 0) {
        GTEST_SKIP() << "no SLP2 night with a probe trail in " << SLEEPVUE_NIGHTS_DIR;
    }
}
