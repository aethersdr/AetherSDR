# TCI captures for [AetherSDR #7367](https://github.com/aethersdr/AetherSDR/issues/7367)

[PR #8231](https://github.com/aethersdr/AetherSDR/pull/8231) · 2026-12-29 UTC · macOS arm64 · AetherSDR core built against Qt 6.12.0. The test executables also reported a Homebrew Qt 6.11.1 framework loaded at runtime. No desktop AetherSDR GUI or transmission.

The first column on wire records is Unix time in milliseconds. C>S is client to server and S>C is server to client. Each connection file includes all captured text messages from initialization through shutdown. Combined files retain interleaving and test markers. Only the physical radio's dial frequency in VFO reports is masked. SHA256SUMS covers the logs.

## Physical IC-9700 on LAN

| Code | Interleaved TCI, CI-V mode and counters | Probe A | Probe B | Independent radio checks |
| --- | --- | --- | --- | --- |
| Parent `c625f0ec0e71c761a7bf6d1327d6259c4498b78e` | [Before](icom-before.log) | [A](icom-before-A.log) | [B](icom-before-B.log) | [Pre](icom-before-pre.log) / [post](icom-before-post.log) |
| PR `4108959a014f80258482ded414270d44c4b9008f` | [After](icom-after.log) | [A](icom-after-A.log) | [B](icom-after-B.log) | [Pre](icom-after-pre.log) / [post](icom-after-post.log) |

Before and after denote code revisions. The patched run occurred first. Both used IC-9700 model ID A2, receiver 0, FM preset 1, no antenna. Firmware revision was unavailable in the captured session. The harness ran IcomCivBackend, RadioModel and TciServer. Test guards restricted the WebSocket listener to loopback, disabled TX streaming, rejected keying and allowed CI-V reads plus two explicitly gated FM preset selections. CI-V IN/OUT lines show mode payloads. PTT and power polls are counted separately. There is no full network or audio capture.

1. Start Qt WebSocket probe A. Wait 1.6 s, then count 25 s idle. The inline markers end each measurement window. Both builds saw 12 mode replies and 12 filter confirmations in the model. Duplicate filter and permission messages each fell from 12 to 0. PTT was off on all 94/89 idle checks and the power setting was zero on all 8/8 idle checks.
2. Join passive probe B. Inspect each connection through `ready;`. Only A sends commands. Read `rx_filter_band:0;` and request ±6200 Hz. B sees the immediate edit. On the patch B also sees a second provisional report. The preset-only FM path keeps slot 1. Its next readback restores ±7500 on both A and B. This exercises reconciliation without a hardware NAK.
3. Set and clear the live pan's transmit inhibit in RadioModel. Both probes see `tx_enable` false, then true. This reports eligibility. No inbound permission query or PTT action was used.
4. Select FM preset 2 and restore 1 by CI-V. Check for `26 00 05 00 02` then `26 00 05 00 01` and corresponding ±5000 and ±7500 reports. Reconnect independently and check slot 1, PTT off and power setting zero.

## Live client pairs on the patched core

The radio side used the repository's PanControlFixture (RecordingPanBackend derived from FlexBackend, inert session and simulated Flex status). No physical Flex radio was connected. Both panadapter objects had to exist and the slice assignments had to differ before starting TCI. The two desktop clients in each pair were real processes with isolated profiles using TCI audio and FT8 mode. The log captures WebSocket text at the TciIoWorker boundary. This checks receiver identity and control traffic only. It does not establish audio quality, decoding or RF behavior.

| Application | Combined | RX1 initial | RX2 initial | RX2 restart | RX1 restart | Client UDP Status fields |
| --- | --- | --- | --- | --- | --- | --- |
| JTDX 2.2.159 | [Trace](jtdx.log) | [1](jtdx-connection-1.log) | [3](jtdx-connection-3.log) | [5](jtdx-connection-5.log) | [7](jtdx-connection-7.log) | [Status](jtdx-status.log) |
| WSJT-X Improved 3.1.0 | [Trace](wsjtx.log) | [1](wsjtx-connection-1.log) | [3](wsjtx-connection-3.log) | [5](wsjtx-connection-5.log) | [7](wsjtx-connection-7.log) | [Status](wsjtx-status.log) |

JTDX was built from tag 159 at `2a0e2bea8c66c9ca94d2ea8034cf83a68cfa40eb` with a local `EXTERNAL SPLIT` declaration in lib/jplsubs.f for GNU Fortran compatibility. TCI sources were unchanged. The second run used the installed WSJT-X Improved macOS app.

RX1 uses TCI 0, pan 0x40000000, starting at 7.074 MHz. RX2 uses TCI 1, pan 0x40000001, starting at 3.573 MHz. Both use DIGU. Each step adds 2000 Hz to RX1 and 1000 Hz to RX2, with filter edges moving inward 20 Hz per step starting at 100 and 3000 Hz. Restart the second application, then the first, leaving the peer running. The server broadcasts state for both receivers. Check each connection's own `audio_start` selection and the clients' independent UDP Status records for receiver identity.

Status columns are capture time, one-based application RX number, dial Hz and the TX-enabled and transmitting flags. Zero dial reports occur during startup. At step 4 after both restarts, both pairs reported 7084000 and 3578000 Hz respectively, with both flags clear. The WSJT-X trace includes another step during intentional shutdown.
