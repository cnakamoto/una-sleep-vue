// Real recorded nights (nights/, gitignored — these tests skip on a
// checkout without them).
//
//  * Recovery: every slp_*.bin, reduced to the placeholder header the
//    watch writes at session start, must close out exactly as the spec
//    says — same records, header totals recomputed independently here.
//  * Replay gate: for every night recorded by a build with the HR
//    cleaning (v0.9.0+, quality byte set), the raw 1 Hz probe trail
//    (prb_*.csv) replayed through the service must reproduce the .bin
//    the watch wrote, byte for byte. This is hr_filter_study.py
//    --compare run against the firmware code itself.

#include <gtest/gtest.h>

#include <algorithm>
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

// Header totals from the records, straight from the spec in SleepTypes.hpp
// and ARCHITECTURE.md §6 (sorted-vector percentiles, not the histogram
// walk the firmware uses).
struct Expected {
    bool kept = false;
    SessionHeader hdr{};
};

Expected expectFrom(const NightView& v)
{
    Expected x;
    uint16_t n = static_cast<uint16_t>(v.epochs.size());
    uint16_t a = 0, l = 0, d = 0, still = 0, stillMax = 0;
    std::vector<uint8_t> hrs;
    for (const auto& e : v.epochs) {
        switch (e.stage()) {
            case Stage::AWAKE: ++a; break;
            case Stage::LIGHT: ++l; break;
            case Stage::DEEP:  ++d; break;
        }
        still = e.movement() == 0 ? still + 1 : 0;
        stillMax = std::max(stillMax, still);
        if (e.hrBpm() > 0) {
            hrs.push_back(e.hrBpm());
        }
    }
    std::sort(hrs.begin(), hrs.end());
    SessionHeader& h = x.hdr;
    h = v.hdr;
    h.epochCount = n;
    h.wakeEpoch = h.bedEpoch + n * kEpochSec;
    h.totalMin = n * kEpochSec / 60;
    h.awakeMin = a * kEpochSec / 60;
    h.lightMin = l * kEpochSec / 60;
    h.deepMin = d * kEpochSec / 60;
    if (!hrs.empty()) {
        size_t k = hrs.size();
        unsigned sum = 0;
        for (uint8_t b : hrs) sum += b;
        h.hrMin = hrs[(5 * (k - 1)) / 100];
        h.hrMax = hrs[(95 * (k - 1)) / 100];
        h.hrAvg = static_cast<uint8_t>(sum / k);
    } else {
        h.hrMin = h.hrMax = h.hrAvg = 0;
    }
    h.hrCoverage = n ? static_cast<uint8_t>(hrs.size() * 100 / n) : 0;
    h.flags = Flags::kInterrupted;
    x.kept = n > 0 && h.totalMin >= kMinSaveMin && stillMax < kMaxStillEpochs;
    return x;
}

bool hasQualityBytes(const NightView& v)
{
    return std::any_of(v.epochs.begin(), v.epochs.end(),
                       [](const EpochRecord& e) { return e.hrSamples() > 0; });
}

std::string asPlaceholder(const std::string& night)
{
    SessionHeader rec{};
    std::memcpy(&rec, night.data(), sizeof(rec));
    SessionHeader ph{};
    std::memcpy(ph.magic, rec.magic, 4);
    ph.dateKey = rec.dateKey;
    ph.bedEpoch = rec.bedEpoch;
    return std::string(reinterpret_cast<const char*>(&ph), sizeof(ph))
         + night.substr(sizeof(SessionHeader));
}

struct ProbeSample {
    uint32_t t;
    uint8_t bpm;
    uint8_t trust;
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
        }
    }
    return start != 0;
}

} // namespace

TEST(RealNights, RecoveryReproducesEveryRecordedNight)
{
    auto nights = nightFiles();
    if (nights.empty()) {
        GTEST_SKIP() << "no recorded nights in " << SLEEPVUE_NIGHTS_DIR;
    }

    for (const auto& path : nights) {
        SCOPED_TRACE(path.filename().string());
        std::string recorded = slurp(path);
        NightView rv(recorded);
        ASSERT_TRUE(rv.ok);
        Expected x = expectFrom(rv);

        ServiceHarness h;
        h.k.fileSystem.seedFile(kCurrentFile, asPlaceholder(recorded));
        h.peer.recover();
        EXPECT_FALSE(h.exists(kCurrentFile));

        std::string out = dateFile(rv.hdr.dateKey);
        ASSERT_EQ(h.exists(out), x.kept);
        if (!x.kept) {
            continue;
        }
        NightView v(h.read(out));
        ASSERT_TRUE(v.ok);
        EXPECT_EQ(h.read(out).substr(sizeof(SessionHeader)),
                  recorded.substr(sizeof(SessionHeader)));
        EXPECT_EQ(std::memcmp(&v.hdr, &x.hdr, sizeof(SessionHeader)), 0)
            << "epochs " << v.hdr.epochCount << "/" << x.hdr.epochCount
            << " min " << v.hdr.totalMin << "/" << x.hdr.totalMin
            << " hr " << int(v.hdr.hrMin) << "-" << int(v.hdr.hrMax)
            << " vs " << int(x.hdr.hrMin) << "-" << int(x.hdr.hrMax);

        // Fields whose definition never changed must also match what the
        // watch wrote; the HR range and coverage only from v0.9.0 on.
        EXPECT_EQ(v.hdr.epochCount, rv.hdr.epochCount);
        EXPECT_EQ(v.hdr.wakeEpoch, rv.hdr.wakeEpoch);
        EXPECT_EQ(v.hdr.totalMin, rv.hdr.totalMin);
        EXPECT_EQ(v.hdr.deepMin, rv.hdr.deepMin);
        EXPECT_EQ(v.hdr.hrAvg, rv.hdr.hrAvg);
        if (rv.hdr.hrCoverage != 0) {
            EXPECT_EQ(v.hdr.hrMin, rv.hdr.hrMin);
            EXPECT_EQ(v.hdr.hrMax, rv.hdr.hrMax);
            EXPECT_EQ(v.hdr.hrCoverage, rv.hdr.hrCoverage);
        }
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
        bool gate = hasQualityBytes(rv);
        if (!gate && dumpDir == nullptr) {
            continue;  // pre-0.9.0 night: no per-epoch HR trail to match
        }
        ASSERT_EQ(start, rv.hdr.bedEpoch);

        ServiceHarness h(start);
        const uint32_t base = h.k.system.nowMs;
        auto setClock = [&](uint32_t t) {
            h.k.system.nowMs = base + (t - start) * 1000;
            HostClock::set(t);
        };
        h.peer.startTracking();
        size_t s = 0;
        for (size_t i = 0; i < rv.epochs.size(); ++i) {
            uint32_t end = start + static_cast<uint32_t>((i + 1) * kEpochSec);
            for (; s < samples.size() && samples[s].t < end; ++s) {
                if (samples[s].bpm == 0) {
                    continue;  // the watch skips these before logging; belt and braces
                }
                setClock(samples[s].t);
                h.peer.hr(samples[s].bpm, samples[s].trust);
            }
            h.peer.motion(rv.epochs[i].movement());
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
        EXPECT_EQ(std::memcmp(out.data(), recorded.data(), sizeof(SessionHeader)), 0);
    }

    if (gated == 0) {
        GTEST_SKIP() << "no v0.9.0+ night with a probe trail in " << SLEEPVUE_NIGHTS_DIR;
    }
}
