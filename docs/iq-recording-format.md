# I/Q recording format

An I/Q recording is a [SigMF](https://sigmf.org) 1.2.6 pair with one base name:
`<name>.sigmf-data` holds the samples and `<name>.sigmf-meta` (JSON) describes
them. `SigMfWriter` (`src/core/iq/`) writes both. Any SigMF reader can open the
pair; the `aethersdr:` fields below are optional extras.

A *sample* is one I,Q pair. The samples are what the radio sent: 32-bit
little-endian floats (`cf32_le`), neither rescaled nor conjugated. A signal above
the center frequency has a positive frequency.

## Standard fields

| Fact | Field |
|---|---|
| Sample format, rate, SigMF version | `core:datatype`, `core:sample_rate`, `core:version` |
| Program and version | `core:recorder` |
| The radio's model | `core:hw` |
| Center frequency (Hz) and UTC time of a stretch | `core:frequency`, `core:datetime` in `captures` |
| Transmitting | an annotation with `core:label` `TX`, from key down to key up |

The recording holds no serial number, station name, callsign or address.

A new entry in `captures` starts where the pan's center changes and after every
gap. Retunes and transmissions are marked at the first packet written after the
radio reported them. The time of the first capture is this computer's clock when
its first packet arrived; the later ones follow from the sample count, gaps
included.

## Gaps

Lost samples are not in the data file and nothing is put in their place. Every
capture carries `core:global_index`, the position the sample would have with
nothing lost. For each capture

    lost so far = core:global_index - core:sample_start

so the gap before a capture is the amount by which this grows from the capture
before it. It covers packets the network lost, packets that arrived after a later
one, and packets dropped because the disk was too slow.

The length comes from the radio's own time stamps and is exact. If a packet has
none, the length comes from the packet count, which wraps at 16. That is a
minimum, and the capture is marked with `aethersdr:gap_minimum`.

## Level reference

The samples alone do not say what dBm they were. The recording therefore names one
band and its level: the S-meter of one slice on the recorded pan, power-averaged
over the recording, and the passband it measured. A player measures the same band
in the samples; the difference is the offset from sample power to dBm.

Readings taken while transmitting, or while the passband is not wholly inside the
recording, are left out. The three fields are missing when there was no slice on
the pan, or when the slice was tuned, its filter changed or the pan's RF gain
changed during the recording: the average would then mix two bands or two offsets.

## The `aethersdr` extension, version 1.0.0

| Field | Object | Type | Meaning |
|---|---|---|---|
| `aethersdr:full_scale` | global | integer | The sample value that is full scale: 32768, because DAX IQ is float scaled as 16-bit integers |
| `aethersdr:level_ref_dbm` | global | number | The average S-meter level of the reference band, in dBm |
| `aethersdr:level_ref_band_hz` | global | array of two integers | The band's lower and upper edge, in Hz at RF |
| `aethersdr:level_ref_readings` | global | integer | The number of S-meter readings averaged |
| `aethersdr:gap_minimum` | capture | boolean | `true`: at least this many samples were lost before this capture |

## An unfinished recording

The metadata is written when the recording starts, again after a change, and when
it ends, each time through a temporary file. If the program is killed, the pair
stays readable: the size of the data file gives the number of samples, and a `TX`
annotation without `core:sample_count` was still open.
