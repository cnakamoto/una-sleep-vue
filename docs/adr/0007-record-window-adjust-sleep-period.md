# Record the window, adjust the sleep period

The watch records every epoch of a user-set **recording window** (default
21:00–09:00, set on the phone and pushed over FTS) each night, instead of
starting and stopping a session on detected onset and wake. Onset and wake
are still detected, but only to mark the **sleep period** inside the
session. The detection runs once at close with whole-night context, except
for a live wake check that decides whether to record up to 2 h past the
window's end. The user corrects the period on the phone afterwards. The
correction is stored beside the night, never written into the watch's file,
so the raw data stays whole and a bad guess costs nothing. Every total and
export counts only the sleep period. Motivation: a missed auto-start or an
early auto-wake used to lose sleep for good. Recording the window keeps it
recoverable for about 5 KB more flash a night and a negligible battery cost
(the residency probe drained ~2 % in 25 h).

**Considered options**:
- **Live start/stop (the previous model).** A wrong detection can't be
  undone.
- **24/7 recording segmented afterwards** (ARCHITECTURE §9). Needs a day-file
  storage redesign and the DailyHealth investigation first, and records
  daytime nobody asked for.
- **Adjustments synced back into the watch's file.** Destroys the detected
  values and needs a phone-to-watch rewrite path.

**Consequences**:

- **New night format SLP2**, designed now to also carry REM, superseding the
  "SLP2 = REM" note in ADR-0001.
  - The header holds the session span and the detected sleep period, plus
    `remMin` (zero until REM ships).
  - Unworn epochs are marked in the quality byte's spare bit, because the
    stage bits are full once REM = 3.
  - Room is left for REM's feature trailer.
  - The phone app ships first and reads SLP1 and SLP2. An older app skips
    SLP2 nights rather than misreading them.
- **Recording and discard rules change.**
  - Live auto-start is gone; outside the window only a manual Start records.
    Manual Start/Stop override the window for that night.
  - Unworn time no longer aborts a session: it's recorded as unworn
    epochs. A motion-free stretch of 2 h or more also counts as unworn
    (the watch on a bedside table fools TOUCH_DETECT).
  - A session is discarded only when worn for less than 3 h. A worn night
    with no detected sleep is kept as "no sleep detected", and the user can
    set the period by hand.
- **A night's date is the window's start date**, no longer the sleep onset
  date.
- **The watch only knows the detected period.** Its screens and FIT export
  use it, and it never learns the user's corrections.
- **The phone's corrections persist.**
  - HealthKit is rewritten for that night when it is adjusted; the exporter
    deletes only samples it wrote itself.
  - A correction survives a resync, a reinstall and a restore, and is
    removed with the night's tombstone.
- **SLP1 nights have a session exactly as long as their sleep period**, so
  there's nothing outside the period to show.
