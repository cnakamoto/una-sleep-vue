#!/usr/bin/env python3
"""Close-time sleep-period detection (ADR-0007), replayed on real nights.

The watch records the whole recording window and, at close, marks one
sleep period inside it. This is the reference for that pass
(SleepPeriod.cpp mirrors it):

  segment entry  onset rule: >= ONSET_MIN_QUIET of the trailing
                 ONSET_WINDOW worn epochs motion-free; backdated to just
                 after the last movement >= 2, at most BACKFILL_MAX
  segment exit   wake rule: >= WAKE_MIN_ACTIVE of the trailing
                 WAKE_WINDOW epochs active (any motion, or unworn), once
                 the segment is at least WAKE_WINDOW long; the wake time
                 is the first active epoch of that trailing window
  period         first..last segment of >= MIN_SEGMENT epochs; shorter
                 dozes are ignored, gaps between kept segments are AWAKE
                 time inside the one period

Usage: sleep_period_study.py nights/slp_*.bin
"""
import sys

from plot_night import load

ONSET_WINDOW = 24
ONSET_MIN_QUIET = 22
BACKFILL_MAX = 60
WAKE_WINDOW = 20
WAKE_MIN_ACTIVE = 16
MIN_SEGMENT = 120  # 60 min


def detect(moves, worn=None):
    """Return (start, end) epoch indexes of the sleep period, end
    exclusive, or None. moves[i] = motion events in epoch i; worn[i]
    False marks an unworn epoch (never quiet, always active)."""
    n = len(moves)
    if worn is None:
        worn = [True] * n
    quiet = [worn[i] and moves[i] == 0 for i in range(n)]
    active = [(not worn[i]) or moves[i] > 0 for i in range(n)]

    segments = []
    entry = None
    for i in range(n):
        if entry is None:
            if i + 1 >= ONSET_WINDOW and \
                    sum(quiet[i + 1 - ONSET_WINDOW:i + 1]) >= ONSET_MIN_QUIET:
                back = 0
                while back < BACKFILL_MAX and back <= i and moves[i - back] < 2:
                    back += 1
                entry = max(i + 1 - back, segments[-1][1] if segments else 0)
        else:
            if i + 1 - entry >= WAKE_WINDOW and \
                    sum(active[i + 1 - WAKE_WINDOW:i + 1]) >= WAKE_MIN_ACTIVE:
                w = i + 1 - WAKE_WINDOW
                while not active[w]:
                    w += 1
                segments.append((entry, max(w, entry)))
                entry = None
    if entry is not None:
        segments.append((entry, n))

    kept = [s for s in segments if s[1] - s[0] >= MIN_SEGMENT]
    if not kept:
        return None
    return kept[0][0], kept[-1][1]


def main():
    print(f"{'night':10} {'session':13} {'epochs':>6} {'period':13} "
          f"{'onset+':>7} {'wake-':>6}  note")
    for path in sys.argv[1:]:
        date_key, bed, epochs, hdr = load(path)
        moves = [e["move"] for e in epochs]
        n = len(moves)
        t = lambda i: (epochs[0]["t"] if i == 0 else
                       epochs[min(i, n - 1)]["t"]).strftime("%H:%M")
        end_t = epochs[-1]["t"].strftime("%H:%M") if n else "--:--"
        p = detect(moves)
        if p is None:
            print(f"{date_key:<10} {t(0)}-{end_t} {n:>6} {'none':13} "
                  f"{'':>7} {'':>6}  no sleep detected")
            continue
        s, e = p
        note = []
        if hdr["flags"] & 0x08:
            note.append("auto-wake night")
        print(f"{date_key:<10} {t(0)}-{end_t} {n:>6} "
              f"{t(s)}-{t(e) if e < n else end_t} "
              f"{(s) * 0.5:>6.1f}m {(n - e) * 0.5:>5.1f}m  {' '.join(note)}")


if __name__ == "__main__":
    main()
