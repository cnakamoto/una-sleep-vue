# SleepVue host tests

The watch service's epoch, staging and storage code (`Service.cpp`,
`SleepFitWriter.cpp`), compiled for the Mac and run with GoogleTest against
the SDK's kernel test doubles (`una-sdk/Tests/Host/support`: in-memory
filesystem, stub comm and system clock). No watch, no simulator.

```bash
cmake -S SleepVue/Tests/Host -B SleepVue/Tests/Host/build -DCMAKE_BUILD_TYPE=Debug
cmake --build SleepVue/Tests/Host/build -j8
ctest --test-dir SleepVue/Tests/Host/build --output-on-failure
```

The first configure fetches GoogleTest at the commit the SDK pins. The SDK
is found at `una-sdk/` or `$UNA_SDK` (needs SDK 1.5+ for the host support).

## What is covered

| File | Covers |
|---|---|
| `HrFilter_test.cpp` | HR cleaning gates: trust, range, spike hold/confirm, stale re-arm, chain across epochs |
| `Epoch_test.cpp` | Epoch HR upper median, quality byte, AWAKE/LIGHT/DEEP rules, baseline window and freeze, flush cadence |
| `Session_test.cpp` | Placeholder header, close → archive/last/index/FIT, discard rules, index ring, auto-start, auto-wake, unworn and battery aborts |
| `Recovery_test.cpp` | Boot recovery of `slp_cur.bin`: flagging, torn records, short and empty files |
| `RealNights_test.cpp` | Recorded nights in `nights/` (gitignored; skipped without them) — see below |

`RealNights_test.cpp` runs two checks:

- **Recovery:** every `nights/slp_*.bin`, cut back to the placeholder header
  written at session start, must close out to the same records. Its header
  is checked against totals recomputed independently in the test. A night
  the discard rules reject (the 2026-09-05 bedside-table capture) must be
  dropped.
- **Replay gate:** for each night recorded by v0.9.0+ (quality byte set)
  that has a `prb_*.csv`, the raw 1 Hz trail replayed through the service
  must reproduce the watch's `.bin` byte for byte. This is
  `tools/hr_filter_study.py --compare`, run against the firmware code
  itself. It skips until such a night has been pulled. Set
  `SLEEPVUE_REPLAY_DUMP=<dir>` to write each replayed night as CSV, for
  diffing against the Python tool on older nights.

## How the tests reach the service

- `Service.hpp` declares `friend class ServiceTestPeer` (in
  `support/ServiceTestPeer.hpp`), so the tests can call the private epoch
  and storage methods. The watch build doesn't use it.
- `support/HostClock.cpp` defines `time()` for the test executable, which
  makes the service's `time(nullptr)` a controllable clock. `main()` pins
  `TZ` to US Eastern, the watch's zone for every recorded night.
  `ServiceHarness` moves that clock and the kernel's ms clock together.
- The SDK's sensor connections take the kernel from the process-wide
  `KernelProviderService`, which binds only once. So all tests share one
  kernel fixture, and each harness resets its filesystem and clock.
