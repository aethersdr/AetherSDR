# OM Power amplifier design (#7650)

OM3500A Remote Control Box is the documented and previously field-tested target. The OM2500A lacks an independently cited model-specific protocol document and has not been tested on hardware.

## Scope

OM Power is a direct-connect peripheral, implemented as a stateless decoder, TCP connection and native applet. The radio remains responsible for transmitting and physical PTT.

## Protocol authority (Principle IV)

Manufacturer: OM POWER, *Instruction Manual — Remote Control Box OM3500 A*, PDF page 5 of 6, section describing LAN/Internet communications. Public mirror: https://www.radiomanual.info/schemi/ACC_PA/OM_Power_OM3500A_remote_user.pdf . The document revision is not established; reviewer ten9876 identified PDF creation date 2010-01-04 and SHA-256 `e6361e49f3dc9cadb5312e3131009214253b0255cc0a0dca472daa895e357de0` in the review of #7778. The new decoder uses the documented byte mapping, also present in part in the working prototype. The contributor confirms that the implementation was based on the published manufacturer manual and direct TCP tests on his own OM3500A hardware. The contributor reports no modification of proprietary OM Power software. The code was independently written in C++ with ChatGPT assistance; the manufacturer manual was the source of the protocol definitions.

| Incoming ASCII or binary | Decoded event |
|---|---|
| W | Warm-up |
| Z | Standby, cannot enter operate |
| S | Standby, operate available |
| O | Operate |
| T | Fatal fault |
| G | Reset acknowledged |
| > / < | Power-on / power-off acknowledged |
| ASCII 0–8 | Fault code sample |
| 0x80–0xFF | Raw output level, subtract 128 |

The manual describes power samples at 10 Hz and alternating fault and zero reports. Its statement that only output power is sent as binary distinguishes the ASCII zero (no fault) from 0x00. A zero report is not sufficient by itself to infer that a flashing fault has cleared. Reset acknowledgment is separate from subsequent state reports. Raw power is a dimensionless level, not watts. Unknown bytes return no event.

The documented outgoing commands are `S`, `O`, `R`, `>`, `<`, and `F` (history). The stateless decoder does not transmit or encode commands. The connection layer handles outgoing commands. History is excluded because its framing and separation from live fault reports require verification.

## Behaviour and open points

- TCP port 10001 was used successfully in direct TCP tests with the contributor's OM3500A Remote Control Box. The cited protocol section does not specify a port; configuration may differ on other units.
- Confirm the manual revision and capture actual acknowledgement sequences if needed.
- The connection distinguishes stale/unknown data from live state, refuses amplifier-changing commands during TX/Tune or unknown radio state, and never replays requests across sessions or keys the radio. No data does not establish power-off.
- Physical PTT remains controlled by the radio. Raw values remain visible; operator-specific calibration is labelled, and no factory calibration is implied.
- The codec test is registered in CMake/CTest and covers all 256 byte values.

The optional dedicated CAT port responds only to the read-only Kenwood `FA;` query at 9600 8N1, based on the OM3500A hardware field test. It reports the TX slice frequency previously confirmed in RX; it never changes the radio or keys it. During TX it does not change the reported frequency.
