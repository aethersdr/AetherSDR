# Icom capability profiles

RFC issue #4984 defines model-specific CI-V command profiles. The implementation
lives entirely below the radio seam in `src/core/backends/icom/IcomModels.*`.
`RadioCapabilities` remains the backend-neutral publication contract; FlexRadio,
HL2, Sim, and their UI behavior do not consult these profiles.

## Identity versus command capability

`IcomModel` contains identity and transport geometry: CI-V address, receiver and
VFO counts, RS-BA1 availability, scope geometry, frequency-byte width, tuning
range, and PA ceiling. `IcomModelProfile` contains command-table facts. Keeping
them separate matters because evidence is often narrow: the live IC-9700 trace
attests its `26 00` shape and repeater registers without proving every scope and
meter fact for that model.

An absent model-specific profile facet means unsupported for code routed through
that facet. Two compatibility floors deliberately remain reachable without
profile evidence: model-neutral Core CI-V controls, and Scope controls when the
discovered identity declares scope geometry. `controls map` reports that split
as `supported: true` with `profileEvidence: none`; reachability is not an
attestation. The backend must not borrow another radio's SET address, enum,
meter curve, front-end ladder, mode vocabulary, or model-specific command
shape. Identity-only rows remain discoverable but do not receive a supported
bring-up profile.

## Initial supported profiles

| Difference | IC-705 | IC-7300MK2 | IC-9700 |
|---|---|---|---|
| CI-V address | `A4` | `B6` | `A2` |
| Network | Wi-Fi | Ethernet | Ethernet |
| `26 00` mode/DATA/filter | Official guide + live | Official guide | Live radio |
| MOD inputs | SET `0116`-`0119`, WLAN=`03` | SET `0081`-`0085`, LAN=`05`, includes ACC | Not attested |
| VOX delay | SET `0359` | SET `0267` | Not attested |
| CI-V Transceive | SET `0131` | SET `0089` | Not attested |
| SSB TX bandwidth | SET `0019`-`0022`, four low edges | SET `0014`-`0017`, six low edges | Not attested |
| Scope modes | Center | Center, Fixed, Scroll-C, Scroll-F; sweep speed | Center measured; other modes not attested |
| Mode vocabulary | Includes WFM; WFM is RX-only | Not yet published | Not yet published |
| Front end | OFF/P.AMP1/P.AMP2; OFF/20 dB | Same documented ladders | Not attested |
| Power/current calibration | IC-705 portable curves, 4 A face | IC-7300MK2 desktop curves, 25 A face | Power remains percent; Vd/Id not claimed |
| CW text keyer | Command `17` | Command `17` | Command `17` (official guide) |
| RX antenna | None | Selectable; live firmware returns ACK without readback | Not attested |
| RF decks | Continuous envelope | Continuous envelope | Three discontinuous decks with 100/75/10 W ceilings |
| FM repeater | Extended registers official-guide; basic tone/level/offset/XFC live-proved | Tone + TSQL, no DTCS claim | Extended registers official-guide + live-proved |
| CI-V data restart | Not enabled | Not enabled | `0x04` data-start recovery, three attempts at 1 s; public implementation + physical watchdog evidence |
| GPS position | `23 00/01`, official guide + live-proved | Not attested | Not attested |
| GPS/NTP clock | SET `0167`-`0169` plus `1A 07/08`, official guide + live-proved | Not attested | Not attested |

The FM row deliberately corrects the assumption in the original IC-9700 PR
that the repeater family must be hidden on IC-705. The IC-705 guide documents
`16 5D` and `1B 00/01/02`, and live hardware proves the basic tone, tone level,
offset, and XFC treatment. The IC-7300MK2 guide documents tone and tone-squelch
but not the DTCS combinations, so its profile is narrower.

Documented command coverage and activated runtime traffic remain separate
facts. `FmRepeaterExtendedReadback` activates `16 5D`, `1B 01`, `1B 02`, and
`1C 03` for the IC-705 and IC-9700 because each model's official CI-V guide
defines those registers independently. The IC-9700 also carries preserved live
trace evidence; the IC-705 extended surface remains guide-proved until an
operator pass exercises it on hardware.

## CW text

The IC-7300, IC-9700, IC-7610, IC-7760, IC-7850/7851 and IC-905 profiles
declare CI-V `17` text and `14 0C` speed from the model guides. Hardware
confirmation is pending. The IC-7110 records the same command evidence but
its receive-only profile prevents CWK advertisement and dispatch.

On MAIN/SUB radios, text requires confirmed split, TX frequency and CW mode.
The scheduler and transport check the same operation permit. A change to the
transmit receiver, its mode or its frequency invalidates queued text and
retries, even if the original selection returns. Stop (`17 FF`) remains
available during a selection change.

## MAIN/SUB antenna routing

The IC-7610, IC-7760, and IC-7850/7851 use `29 <receiver> 12` to read
the active route and `29 <receiver> 12 <port> <RX-ANT flag>` to change it.
Receiver, port, and flag are independently validated. Both receivers are
polled, and port writes share a generation with their receiver's confirming
read. The TX picker follows radio-confirmed split. The backend checks PTT
before accepting, dispatching, or retrying a switch. A serial retry can replay
only the original, still-active write. Once its authority expires the transport
fills the requested sequence with an idle packet. A queued TX pick also
requires the same confirmed transmit receiver at dispatch.

| Model | Ports | Connector configuration read from the radio |
|---|---|---|
| IC-7610 | ANT1–ANT2 | SET 0275 selects receive antenna or external device |
| IC-7760 | ANT1–ANT4 | SET 0344–0346 enable ANT2–ANT4, and SET 0347 selects receive antenna or external device |
| IC-7850/7851 | ANT1–ANT4 | SET 0306–0308 configure ANT2–ANT4. ANT4 can be RX-only and is then reached through the RX-ANT flag on ANT1–ANT3 |

The IC-7300MK2's single receiver continues to use its existing unwrapped
`12` read and fixed port byte. The flagship antenna controls do not use the
MK2's single-value automation scrub.

## Effective control registry

Each `ControlSpec` names the `IcomFeature` it requires. `controls map` returns
every declared row plus these active-profile fields:

- `supported`
- `profileFeature`
- `profileEvidence`
- `profileSource`

Unsupported rows are not credited as sent or seen and are excluded from
`controls scrub`. This makes the report model-specific without deleting useful
declarations for features that are implemented but unavailable on the active
radio.

The backend's read-only `profile.show` extension returns the active model, guide
revision, SET-item differences, per-feature evidence, FM repeater access modes,
RX-antenna readback behavior, and the scope-command and GPS facets.
It contains no credentials. The automation bridge exposes this existing
extension through read-only `civ profile`; `controls map` provides per-control
evidence, and `civ session` provides transport and source-media counters.

## Adding another Icom

1. Add or verify the identity row from the model-specific official CI-V guide.
2. Add an `IcomModelProfile`; do not copy an existing profile wholesale.
3. Record evidence independently for each command family.
4. Leave every unverified facet absent.
5. Add focused fixtures for every SET address, enum, range, and quirk.
6. Confirm `controls map` reports the intended effective surface before live
   testing.
7. Prove radio state, application state, and restart convergence. Never enable
   CI-V Transceive or CI-V Output (for ANT) silently.
