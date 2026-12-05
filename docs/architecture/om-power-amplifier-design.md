# OM Power amplifier — draft design note (#7650)

Status: proposed protocol-only contribution. Windows prototype tested by ON8AJ on OM3500A with Flex 6600. The new codec has not yet been hardware-tested. OM2500A remains unvalidated.

## Scope

Direct-connect peripheral. This first contribution contains only a stateless byte decoder and tests. No network connection, commands sent to hardware, transmit control, UI or calibration is implemented here.

## Protocol authority (Principle IV)

Manufacturer: OM POWER, *Instruction Manual — Remote Control Box OM3500 A*, PDF page 5 of 6, section describing LAN/Internet communications. Public mirror: https://www.radiomanual.info/schemi/ACC_PA/OM_Power_OM3500A_remote_user.pdf . The revision/date is not established. The document's extracted text was inspected; visual PDF rendering was unavailable. The new decoder uses the documented byte mapping, also present in part in the working prototype. ON8AJ confirms that the implementation was based on the published manufacturer manual and direct TCP tests on his own OM3500A hardware. The contributor reports no modification of proprietary OM Power software. The code was independently written in C++ with ChatGPT assistance; the manufacturer manual was the source of the protocol definitions.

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

The manual describes power samples at 10 Hz and alternating fault and zero reports. A zero report is not sufficient by itself to infer that a flashing fault has cleared. Reset acknowledgment is separate from subsequent state reports. Raw power is a dimensionless level, not watts. Unknown bytes return no event.

The documented outgoing commands are `S`, `O`, `R`, `>`, `<`, and `F` (history). This PR does not transmit or encode commands. History is excluded because its framing and separation from live fault reports require verification.

## Open points and future layers

- TCP port 10001 was used successfully in ON8AJ's direct TCP tests with his OM3500A Remote Control Box. The cited protocol section does not specify a port; configuration may differ on other units.
- Confirm the manual revision and capture actual acknowledgement sequences if needed.
- Connection layer must distinguish stale/unknown data from live state, refuse unsafe commands during TX/Tune or unknown radio state, avoid automatic command replay and never cause key-up. No data does not establish power-off. Test disconnect during TX, reconnect and flashing faults. These are requirements for a future contribution, not implemented guarantees.
- Physical PTT remains controlled by the radio. Calibration is deferred; operator-specific calibration must be labelled and raw levels remain visible.
- The codec test is registered in CMake/CTest. Windows x64 (MSVC 2022) compilation and exhaustive testing of all 256 byte values passed on 2026-12-01 with zero failures. Linux and macOS CI remain pending.
