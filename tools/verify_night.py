#!/usr/bin/env python3
"""Reference parser for SleepVue night files (SLP1 and SLP2).

Independent Python implementation of the night-file contract, used to check
the iOS parser: its output is line-for-line identical to the ParserCheck
harness (ios/ParserCheck), so the two can be diffed directly:

    ios/ParserCheck/parsercheck --fixture /tmp/slp2.bin          # writes the fixture
    ios/ParserCheck/parsercheck nights/slp_*.bin /tmp/slp2.bin > /tmp/swift.txt
    python3 tools/verify_night.py nights/slp_*.bin /tmp/slp2.bin > /tmp/py.txt
    diff /tmp/swift.txt /tmp/py.txt                              # must be empty

(Pass the same files in the same order.)

Formats (SleepVue/Software/Libs/Header/SleepTypes.hpp, ADR-0007):
- SLP1, 32-byte header: the session is the sleep period, nothing unworn.
- SLP2, 48-byte header: the session is the recording window; the header
  holds the detected period, records start at headerSize, and quality
  bit 31 marks unworn epochs, which count toward nothing.

Every stat covers the period's worn epochs only; minutes are
epochs * 30 // 60, each rounded down on its own; the HR range is P5/P95
with the rank rule sorted[(p*(n-1))//100]; coverage is
100 * (period epochs with HR) // (worn period epochs).

Times print in local time, like ParserCheck. Standard library only.
"""

import struct
import sys
import time
import zlib


def hhmm(unix):
    return time.strftime("%H:%M", time.localtime(unix))


def parse_epochs(data, offset, n):
    out = []
    for i in range(n):
        (bits,) = struct.unpack_from("<I", data, offset + 4 * i)
        out.append({
            "stage": bits & 0x3,
            "movement": (bits >> 2) & 0x3F,
            "hr": (bits >> 8) & 0xFF,
            "spo2": (bits >> 16) & 0xFF,
            "samples": (bits >> 24) & 0x3F,
            "dropped": (bits >> 30) & 1,
            "unworn": (bits >> 31) & 1,
        })
    return out


def stats(epochs):
    """Stats over a period slice, skipping unworn epochs."""
    counts = [0, 0, 0, 0]
    hrs = []
    worn = 0
    for e in epochs:
        if e["unworn"]:
            continue
        worn += 1
        counts[e["stage"]] += 1
        if e["hr"] > 0:
            hrs.append(e["hr"])
    hrs.sort()
    n = len(hrs)
    return {
        "total": worn * 30 // 60,
        "awake": counts[0] * 30 // 60,
        "light": counts[1] * 30 // 60,
        "deep": counts[2] * 30 // 60,
        "rem": counts[3] * 30 // 60,
        "hrMin": hrs[(5 * (n - 1)) // 100] if n else 0,
        "hrMax": hrs[(95 * (n - 1)) // 100] if n else 0,
        "hrAvg": sum(hrs) // n if n else 0,
        "coverage": 100 * n // worn if worn else 0,
        "valid": n,
        "worn": worn,
    }


def report_slp1(name, data):
    (date_key, bed, wake, n, total, awake, light, deep,
     hr_min, hr_avg, hr_max, flags, coverage) = struct.unpack_from("<IIIHHHHHBBBBB", data, 4)
    if len(data) < 32 + 4 * n:
        raise ValueError("truncated")
    epochs = parse_epochs(data, 32, n)
    end = wake if wake else bed + 30 * n
    s = stats(epochs)
    gaps = n - sum(1 for e in epochs if e["hr"] > 0)
    dropped = sum(e["dropped"] for e in epochs)
    print(f"file={name}")
    print(f"dateKey={date_key} bed={hhmm(bed)} wake={hhmm(max(bed, end))}")
    print(f"header: epochs={n} total={total} awake={awake} light={light} deep={deep} "
          f"hr={hr_min}/{hr_avg}/{hr_max} flags=0x{flags:02X} coverage={coverage}")
    print(f"derived: total={s['total']} awake={s['awake']} light={s['light']} deep={s['deep']} "
          f"hr={s['hrMin']}/{s['hrAvg']}/{s['hrMax']} coverage={s['coverage']} "
          f"gaps={gaps} dropped={dropped}")
    if coverage != 0:
        ok = (hr_min, hr_avg, hr_max, coverage) == (s["hrMin"], s["hrAvg"], s["hrMax"], s["coverage"])
        print(f"header==derived: {'OK' if ok else 'MISMATCH'}")


def report_slp2(name, data):
    if len(data) < 48:
        raise ValueError("tooShort")
    (date_key, start, end, sleep_start, sleep_end, n,
     total, awake, light, deep, rem, worn,
     hr_min, hr_avg, hr_max, coverage, flags, header_size, _trailer) = struct.unpack_from(
        "<IIIIIHHHHHHHBBBBBBI", data, 4)
    records_at = max(header_size, 48)
    if len(data) < records_at + 4 * n:
        raise ValueError("truncated")
    epochs = parse_epochs(data, records_at, n)
    session_end = max(start, end if end else start + 30 * n)

    lo = hi = 0
    period = "none"
    if sleep_start and sleep_end > sleep_start and sleep_start >= start:
        lo = min((sleep_start - start) // 30, n)
        hi = min((sleep_end - start) // 30, n)
        if lo < hi:
            p_lo, p_hi = max(sleep_start, start), min(sleep_end, session_end)
            period = f"{hhmm(p_lo)}-{hhmm(p_hi)}"
        else:
            lo = hi = 0
    s = stats(epochs[lo:hi])
    worn_min = sum(1 for e in epochs if not e["unworn"]) * 30 // 60
    dropped = sum(e["dropped"] for e in epochs)
    unworn = sum(e["unworn"] for e in epochs)

    print(f"file={name}")
    print(f"dateKey={date_key} format=SLP2 session={hhmm(start)}-{hhmm(session_end)} "
          f"period={period} slice={lo}..<{hi}")
    print(f"header: epochs={n} total={total} awake={awake} light={light} deep={deep} "
          f"rem={rem} worn={worn} hr={hr_min}/{hr_avg}/{hr_max} flags=0x{flags:02X} coverage={coverage}")
    print(f"derived: total={s['total']} awake={s['awake']} light={s['light']} deep={s['deep']} "
          f"rem={s['rem']} worn={worn_min} hr={s['hrMin']}/{s['hrAvg']}/{s['hrMax']} "
          f"coverage={s['coverage']} gaps={s['worn'] - s['valid']} dropped={dropped} unworn={unworn}")
    ok = ((total, awake, light, deep, rem, worn, hr_min, hr_avg, hr_max, coverage)
          == (s["total"], s["awake"], s["light"], s["deep"], s["rem"], worn_min,
              s["hrMin"], s["hrAvg"], s["hrMax"], s["coverage"]))
    print(f"header==derived: {'OK' if ok else 'MISMATCH'}")


def main(paths):
    if not paths:
        print(__doc__, file=sys.stderr)
        return 2
    for path in paths:
        name = path.rsplit("/", 1)[-1]
        with open(path, "rb") as f:
            data = f.read()
        try:
            if len(data) < 32:
                raise ValueError("tooShort")
            magic = data[:4]
            if magic == b"SLP1":
                report_slp1(name, data)
            elif magic == b"SLP2":
                report_slp2(name, data)
            else:
                raise ValueError("badMagic")
        except (ValueError, struct.error) as e:
            print(f"file={name} ERROR {e}")
            continue
        print(f"crc32=0x{zlib.crc32(data):08X}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
