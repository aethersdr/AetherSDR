# FLEX-6300 desktop AetherPD receive-only handoff

No RF authorization. This kit never connects to a device. No service, installation,
elevated capture helper, rewiring, waveform registration or radio setting change.
The 6300 has no desktop qualification. Do not copy an 8600 setup.

## Start offline

Use Python 3.10 or later. Run `python3 check_iq.py` in this folder. Expect synthetic
self-test, 18 packets, 2,304 IQ pairs, 48 kHz, zero discontinuities and false RF
qualification. This also checks counter wrap, a missing packet and a restart.

With permission to **observe an existing receive-only session**, record the exact
model, firmware, client build and OS, receive antenna list as shown, current
slice and pan count, DAX IQ channel, supported rates, center frequency, bandwidth,
gain, FDX state and other clients. Check ordinary slice 0 audio before and after.
Do not request another receiver, select XVTR, change gain, enable FDX or activate
a waveform. If there is no existing authorized IQ export, return the observations
alone and flag packet evidence unavailable.

For an existing export of one DAX IQ stream, put one full VITA UDP payload in
hex per line in rx.hex. No Ethernet/IP/UDP headers or other streams. Run
`python3 check_iq.py rx.hex > rx.json`. Expected type 1, class 0x02e4 at 48 kHz,
finite little-endian pairs and increasing radio stamps, within half a sample.
A nonzero exit indicates invalid, silent or discontinuous data. Preserve failures.
Raw amplitude is uncalibrated. This checks recorded continuity only.

## Return evidence

Keep the original locally. Share only the reviewed rx.json and an observation
sheet with UTC interval, the fields above, anomalies, restoration and file hash.
Remove addresses, serials, account names and unrelated traffic. Report unknown
values explicitly. No raw capture or credentials are needed in a public issue.

## Separate operator checklist for future qualification

- [ ] Obtain station-specific authorization for each configuration change. First
      verify RX resource ownership, reversible borrowing on a single SCU, another
      client's changes, cancel, disconnect and recovery without keying.
- [ ] After that approval, run the app's models without transmitting:
      `AETHER_SETTINGS_DIR=<empty dir> aetherpd_product <radio> <MHz> <sampler input>`.
      It changes the slice's mode, filter and antenna, full duplex and the microphone
      choice, and puts them back. It contains no call that transmits. Return its
      output with the addresses removed. "WRONG" lines are the useful ones.
      If the computer's firewall blocks the DAX IQ stream, most lines say WRONG: check that first.
- [ ] Establish from the exact hardware and firmware whether XVTR is a protected,
      independent receive path during TX. Document its limits and permitted sampler
      connection. Unknown protection or routing stops the test.
- [ ] Require an independently reviewed load, measured power ceiling, receiver
      protection, telemetry freshness, shutdown allowance, independent timeout,
      cooling and abort plan. Approve frequency, mode, duration, count and path
      separately. No test may key automatically. Never connect TX directly to RX.
- [ ] After separate approval only, qualify mic delivery and RAW complex return
      separately, sideband, filtering, latency, spectrum, feedback under TX and
      receiver recovery. Preserve adverse results. Amplifier work needs separate
      approval and post-amplifier feedback. This kit provides no TX command.
