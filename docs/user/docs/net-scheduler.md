---
title: "Net Scheduler"
slug: "/net-scheduler"
description: "The Net Scheduler keeps a list of the nets you check into and reminds you when one is about to start, with a one-click button that tunes the radio to it."
---

The Net Scheduler keeps a list of the nets you check into and reminds you when
one is about to start, with a one-click button that tunes the radio to it.

The schedule is stored on your computer, not in the radio's memory channels,
so it works with any radio and needs no radio connected to edit.

## Setup

Open it from **Tools → Net Scheduler...**

## Using the Net Scheduler

### Adding a net

Click **Add…** and fill in (a new net starts as Weekly on today's weekday):

<img src="/img/screens/net-scheduler-add-net.png" width="573" alt="Add Net dialog with its title in the canon header and a round close button in the top-right corner. Name: Tuesday 20 m Net. Repeats Weekly every 1 week(s), On with day buttons M, T, W, T, F, S, S, with Tuesday selected. At 8:00 PM, Etc/UTC. Remind me 10 minutes before. Frequency 14.250000 MHz, USB, with a Capture current VFO button. Filter 100 Hz to 2900 Hz, an empty Notes field, the next occurrence in blue, and Cancel and OK buttons." />

*Adding a net: name, repeat pattern, time, reminder and frequency.*

- **Name**
- **Repeats:** **Once (no repeat)**, **Daily**, **Weekly** or **Monthly**,
  with **every N** days, weeks or months (1–52).
  - **Weekly:** tick the days of the week it meets.
  - **Monthly:** pick the week and day, for example "on the **second**
    Tuesday". The choices are first, second, third, fourth, fifth and last.
  - **Once:** pick the date.
- **At:** the start time and its time zone. A new net starts in your system
  time zone, or in **Etc/UTC** when the system zone is UTC or can't be used.
  The list starts with that zone and **Etc/UTC**, followed by every other
  installed zone; you can also type a zone name.
- **Remind me:** **At start time**, or **5**, **10**, **15** or **30 minutes
  before**, or **1 hour before**.
- **Frequency**, with **Capture current VFO** to copy the active slice's
  frequency, mode and filter (it needs an open slice on a connected radio).
- **Mode** and **Filter**. FreeDV presets can use **FDVU** (upper sideband)
  or **FDVL** (lower sideband); **FDV** is also available for existing presets.
  **RAD2** is [RADE V2](./rade-digital-voice.md).
  Capturing or editing a preset also preserves a mode name outside the common
  choices, such as a radio waveform. Mode names are normalized to uppercase.
  The connected radio must support that mode to tune to it.
- **Notes:** net control, NetLogger name and anything else you want to keep
  with it.

A live **Next:** line under the form confirms when the net will next run, so
you can check the recurrence before saving.

### Reminders

At reminder time a banner appears in the main window with:

- **Tune Now** — tunes to the net's frequency, mode and filter, the same way
  recalling a memory channel does. It needs a connected radio with an open,
  unlocked slice; otherwise the status bar says what to do.
- **Dismiss** — closes the reminder.

AetherSDR also tries to show a desktop notification.
If the installed fonts lack the radio symbol, the banner reads **Net**.
If the close symbol is missing, the window uses **×**. When **Tune Now**
is unavailable, screen readers explain that a radio connection is needed.

On a supported radio, a captured preset also reapplies its tuning step and any
saved repeater offset or tone fields. Fields absent from the preset are left
unchanged. The net is not a radio memory slot, and applying it does not key TX.

### Import and export

**Export…** saves the schedule as a JSON file; **Import…** reads one back,
which is handy for sharing a club's net list or moving to another computer.
When an imported net matches one you already have, choose:

- **Skip existing** — keep yours.
- **Overwrite** — replace yours with the imported one.
- **Import as new** — keep both.

Imports reject presets whose mode, repeater direction or tone mode contains
spaces, control characters or other invalid token characters, or exceeds 64
characters. The error identifies the net and field to correct; the existing
schedule stays unchanged. Safe waveform mode names are preserved even when
they are outside the common choices.

### Add club nets with an assistant

Ask your MCP-connected assistant to find nets for a city or club. Have it show the
club's current schedule, receiver dial frequency and mode, local time, time zone,
and any uncertainty. Pick the nets you want. The assistant can add each reminder
without a connected radio and use `net_reminder_open` to show it in Net Scheduler.
The selected reminder displays its source URL when available. Two nets can share
a repeater and still have different schedules.

The assistant does the lookup. AetherSDR saves the schedule locally. Opening
the reminder leaves tuning under your control. [Connect an MCP assistant](./automation-bridge-and-mcp.md).

A weekly net with no explicit weekday repeats on the weekday of its start
date. Use a repeat interval from 1 to 52 and receive filter edges between
−12,000 and 12,000 Hz. An assistant can set a reminder up to 365 days ahead.

## Reference

### The schedule list

The window lists your nets with these columns:

<img src="/img/screens/net-scheduler-window.png" width="640" alt="Net Scheduler window with its title in the canon header and a round close button in the top-right corner. A table with columns On, Name, Repeats, Next, Frequency and Mode lists two nets: Tuesday 20 m Net, weekly, 14.2500 MHz USB, and Sunday 20 m Net, weekly, 14.3000 MHz USB, the second selected. Add…, Edit…, Remove, Disable, Tune Now, Import… and Export… buttons run along the bottom." />

*The Net Scheduler with two weekly nets added.*

| Column | Meaning |
|---|---|
| **On** | Whether reminders are enabled for this net |
| **Name** | The net's name |
| **Repeats** | How often it recurs |
| **Next** | The next date and time it starts |
| **Frequency** | Where it meets |
| **Mode** | The mode to tune |

Buttons: **Add…**, **Edit…**, **Remove**, **Enable** / **Disable**,
**Tune Now**, **Import…** and **Export…**.

**Remove** asks first, with **Cancel** as the default, so pressing Return
keeps the net; click **Remove** to delete it.

The window has no title bar: drag any empty part of it to move it, drag an
edge to resize it, and close it with the round button in its top-right
corner, Escape, or ⌘W (Ctrl+W on Windows and Linux). It reopens where you
left it.

## Troubleshooting

### A change to a reminder won't save

If another window is saving, try again when it finishes. If the reminder
changed or was removed, check the current list before editing or importing
again.

If the error names a damaged `NetSchedule.json` file or duplicate reminder
IDs, the assistant can't read or change the schedule. Back up the file at
the path shown, then repair it or restore a known good copy. Retry the
operation to load the repaired file.

### Tune Now doesn't tune the radio

**Tune Now** needs a connected radio with an open, unlocked slice. The status
bar says what is missing.

1. Connect to the radio.
2. Open a slice, or unlock the active one.
3. Press **Tune Now** again.

### Capture current VFO does nothing

It copies from the active slice, so it needs an open slice on a connected
radio.

1. Connect to the radio and open a slice.
2. Press **Capture current VFO** again, or type the frequency, mode and
   filter by hand.

### A net doesn't remind you

Reminders are switched off for that net.

1. Select the net and press **Enable**. Its **On** column shows that reminders
   are on. Screen readers announce **Yes** for enabled reminders and **No** for disabled reminders.

## See also

- [Memory Channels](./memory-channels.md) — for frequencies you want to recall at any time rather
  than on a schedule.
