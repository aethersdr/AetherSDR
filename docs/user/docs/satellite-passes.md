---
title: "Satellite Passes"
slug: "/satellite-passes"
description: "The SAT applet lists the amateur and weather satellite passes coming up over your station, with a sky plot, rise and set times and published frequencies."
status: "Experimental, display only"
applies_to: ["All radios"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Experimental, display only · **Applies to:** All radios · **Platforms:** Linux, macOS, Windows

:::

The **Satellite Passes** applet (button **SAT**) shows which amateur and
weather satellites are about to pass over your station: when each one rises
and sets, how high it gets, where to look, and its published downlink and
uplink frequencies.

AetherSDR works the passes out itself from public orbit data. The applet
shows passes only. It doesn't tune the radio, key it or turn a rotator, and
it works with no radio connected.

## Requirements

- An internet connection the first time, so AetherSDR can fetch orbit data
  from AMSAT and CelesTrak. After that the saved copy is used, and refreshed
  every 12 hours while the applet is open.
- Your station's position: a Maidenhead locator or a latitude and longitude.
  A radio with a GPS fix supplies this by itself.

## Setup

1. Open the applet drawer with the **▼** button and press **SAT**. To move
   it into the top row, right-click the bar and choose **Customize Button
   Bar**.
2. The applet opens on its settings. In the position box, type your locator
   (for example `FN20xq`) or your latitude and longitude in decimal degrees
   (for example `40.69, -74.04`), and press **Enter**.

A four-character locator such as `FN20` is enough for a pass list; six
characters place the rise and set times more closely. Your position stays on
this computer and isn't sent anywhere.

When the connected radio has a GPS fix, the applet uses the radio's position
in place of the one you typed, and says so under the position box. The typed
position is kept and used again when the radio has no fix.

## Using the pass list

The top of the applet shows one pass:

- The satellite's name and a countdown: **Rises in** before the pass,
  **Sets in** during it.
- A sky plot with north at the top and the horizon at the rim. The line is
  the satellite's path, the open circle is where it rises, and a filled dot
  shows where it is now while it is up.
- **Direction**: before the pass, the compass points where it rises and sets
  (for example `N to SE`); during it, its bearing and height now.
- **Highest**: the greatest height of the pass and the direction at that
  moment.
- **Downlink** and **Uplink**: the published frequencies in MHz, with the
  mode. Doppler shift is not included. A dash means the list gives no
  frequency.
- A note for that satellite, where the list has one (an access tone, for
  example).

Below it, three boxes hold the next three passes, each with its rise time or
**Up now**. Click a box to look at that pass. The box for the pass shown
above is marked with a dot and bold text. The first box always follows
whichever pass is next; a pass you chose stays on screen until it has set.

Under the boxes, **Later, in the next 6 hours** lists up to eight more
passes with their rise time, greatest height and downlink mode.

## Reference

| Control | What it does |
|---------|--------------|
| **Settings** | Shows or hides the two settings below. |
| **Lowest pass listed** | Leaves passes that stay below this height (5° to 45°, default 5°) out of the *Later* list. The three boxes always show the next three passes. |
| Position box | Your locator, or latitude and longitude. Used when the radio reports no position. |

A pass starts and ends when the satellite is 5° above the horizon. Times are
in your computer's local time.

### The satellite list

AetherSDR ships a list of 15 satellites, each with the source of its
frequencies: ISS, SO-50, RS-44, FO-29, AO-7, AO-73, AO-91, AO-27, JO-97,
AO-123, TEVEL2-1, AO-129, AO-130, and the weather satellites METEOR-M2-3 and
METEOR-M2-4.

Orbit data and your own additions live in a `satellites` folder beside the
settings file (see [Settings and Backups](./settings-and-backups.md)). To add
a satellite or correct one, put a file named `satellites.json` in that
folder, in the same format as the shipped list. An entry with the same `key`
as a shipped one replaces it, and one with `"hidden": true` takes that
satellite off the list. The first 50 satellites in the list are used; with
more than that the applet says **Only the first 50 satellites in the list
are used**.

## Troubleshooting

### The applet says "Enter where the station is, as a locator or as latitude, longitude"

Press **Settings** and type your position. If you typed one and the applet
says **That is not a locator or a latitude, longitude**, check the format:
a locator is 4, 6, 8 or 10 characters; a latitude and longitude are two
decimal numbers separated by a comma, with south and west negative.

### The applet says "No orbit elements yet"

Orbit data has not been fetched. After a fetch that failed, the applet says
why in its place, for example **Could not fetch orbit elements from …**.
Check the internet connection and leave the applet open: it asks again after
30 minutes.

### The applet says "Orbit data is … days old"

The saved orbit data is a week old or more, so times may be off. Connect to
the internet with the applet open and it fetches a fresh copy.

### The applet says "Not shown, orbit data out of date"

The saved orbit data for the satellites it names is more than 30 days old,
or is dated more than a day ahead of this computer's clock. Passes and
frequencies worked out from it could be minutes and kilohertz out, so
AetherSDR leaves those satellites off the list. When that is true of every
satellite, the applet says **Orbit data is out of date, so no passes are
shown**.

Connect to the internet with the applet open and it fetches a fresh copy. If
the message stays, check this computer's date.

### The applet says "Not shown, no orbit data"

The satellites it names are in the list, but none of the orbit data files
has them. A satellite that has come down is dropped from those files. For
one of your own, check the `tle` name or `catalog` number in your
`satellites.json` against the name in the orbit data.

### The applet says a site "refused the request for orbit data"

The site answered with an HTTP 403 or 404. A site that keeps being asked
after an answer like that may block the asker, so AetherSDR doesn't ask it
again, and the saved copy from that site slowly goes out of date.

To let AetherSDR ask once more, quit AetherSDR, delete the matching
`.refused` file from the `satellites` folder (`elements-amsat.refused`,
`elements-celestrak-amateur.refused` or `elements-celestrak-weather.refused`)
and start AetherSDR again. Closing the applet is not enough: the refusal
is remembered until AetherSDR quits. The file is plain text and holds the address
that refused. A new AetherSDR release that changes the address asks again
by itself.

### A satellite I expect is missing

If the applet names it under **Not shown**, see the two entries above.
Otherwise it isn't in the list: add it to your own `satellites.json` as
described above.

### The applet says "Your satellites.json was not used"

The file has a mistake, such as a missing comma, an entry with no `key`, or
the same `key` twice. A file with a mistake is ignored as a whole, so none
of your entries is in the list. The message gives the reason. Correct the
file, then close the applet and open it again.

## See also

- [AetherClock and GPS](./aetherclock-and-gps.md) — the radio's GPS position and time
- [Panadapter Controls](./panadapter-controls.md) — the applet button bar and **Customize Button Bar**
- [Settings and Backups](./settings-and-backups.md) — where the settings folder is
