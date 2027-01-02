---
title: "Remote spectrum and waterfall"
description: "Watch a paired radio engine's panadapter and diagnose missing display data."
---

A paired desktop can show a live spectrum and a scrolling waterfall while the engine holds the radio. Each desktop chooses how many samples it receives and how often it receives them. The radio's tuning, pan size and sample rate are shared by everyone.

## Connect

1. [Pair with a remote engine](./anan-g2.md#pair-and-connect) that supports display streaming.
2. On the engine, connect to the radio and confirm it owns a panadapter. You can attach the desktop before or after this step.
3. Choose the **remote engine** entry on the desktop. Watch for a live trace and new waterfall lines. A radio may start one stream before the other.

The engine keeps receiving when you disconnect the desktop. Display streaming carries no sound and gives no transmit access.

## Adjust delivery for one launch

The desktop normally accepts up to 8,192 spectrum bins and 16,384 samples per waterfall row at up to 30 updates per second each. It does not save changes to these limits.

To reduce traffic, set the environment variable `AETHERSDR_REMOTE_DISPLAY` for the desktop process before launch. Use `off` for control only or provide all five values in one JSON object. This example keeps the strongest peak in each interval across the full span and reduces the waterfall rate.

```json
{"spectrumHz":10,"waterfallHz":5,"bins":1024,"samples":16384,"peak":true}
```

With `peak` enabled, each reduced bin shows a peak across several input bins. Use native bins for measurements. A narrow source stays narrow. Waterfalls always keep their original width. A zero rate disables that stream. Leave at least one rate above zero. Invalid options disable display requests for that launch.

## Check the stream

If installed, run `aetherd_remote_display_probe` from the same user account as the paired desktop. Use the engine certificate fingerprint reported at listener startup. Add `--tailnet` to check the saved tunnel address. For multiple panadapters, supply `--pan` with the engine's pan ID.

```sh
aetherd_remote_display_probe --engine "$FINGERPRINT" --seconds 15
```

The probe uses the saved pairing in the OS keychain. It opens a separate viewer, prints a JSON summary and disconnects. It cannot tune, connect or disconnect the radio. Its counts describe the probe's connection. Check the desktop itself for rendering problems.

## Troubleshooting

- **No trace or waterfall.** Check that both ends support display streaming. For `no-owned-source`, verify that the engine owns the selected panadapter.
- **Flat spectrum.** Compare the native and output widths. If both are small, check the display size on the engine. A larger desktop window cannot add missing samples.
- **One stream missing.** For `oversize`, raise the corresponding capacity or enable peak reduction for the spectrum. If the request was refused, lower the delivery rates or capacities.
- **Stale picture.** Check the age and arrival count for each plane. A stalled viewer can reconnect without releasing the radio. A gap in the source sequence can also reflect the requested rate limit.
- **Pairing unavailable.** Use the same settings directory and OS account. A temporary desktop pairing cannot be used by a separate process. For `keychain-timeout`, check for an OS prompt. Never paste a token into a command line.
