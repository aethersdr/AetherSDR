#include "core/backends/icom/IcomControls.h"
#include "core/backends/icom/CivCodec.h"

#include <algorithm>
#include <array>

namespace AetherSDR::icom {

int speechProcessorRawLevel(int maximum, int level) noexcept
{
    const int bounded = std::clamp(level, 0, maximum);
    if (maximum == 100) {
        return (bounded * 255 + 99) / 100;
    }
    if (maximum > 2) {
        return (bounded * 255 + maximum / 2) / maximum;
    }
    static constexpr std::array<int, 3> kProcLevels{3, 6, 9};
    return kProcLevels[static_cast<std::size_t>(
        std::clamp(bounded, 0, 2))] * 255 / 10;
}

int speechProcessorLevelFromRaw(int maximum, int raw) noexcept
{
    const int bounded = std::clamp(raw, 0, 255);
    if (maximum == 100) {
        return bounded * 100 / 255;
    }
    const int step = bounded * (maximum > 2 ? maximum + 1 : 11) / 256;
    if (maximum > 2) {
        return step;
    }
    return step <= 4 ? 0 : (step <= 7 ? 1 : 2);
}

static_assert(kNoiseReductionMaxStep == kNrStepMax);

int noiseReductionStepFromRaw(int raw) noexcept
{
    return rawToNrStep(raw);
}

int noiseReductionRawFromStep(int step) noexcept
{
    return nrStepToRaw(step);
}

int noiseReductionPercentFromRaw(int raw) noexcept
{
    return nrRawToPercent(raw);
}

int noiseReductionRawFromPercent(int percent) noexcept
{
    return nrPercentToRaw(percent);
}

namespace {

constexpr std::array kSpecs = {
    ControlSpec{"freq", 0x05, 0, false, "Operating frequency",
                Plane::Slice, Encoding::BcdFreq, Wiring::Both,
                0, 0, "Hz", 0, 0,
                "setSliceFrequency", "vfoFreqLabel", true,
                "Read with 0x03; the radio also reports it unsolicited as 0x00 "
                "when CI-V Transceive is on. The published range spans the "
                "identified model's receive ranges, gaps included."},
    ControlSpec{"mode", 0x06, 0, false, "Operating mode + filter slot",
                Plane::Slice, Encoding::ModeFilter, Wiring::Both,
                0, 3, "enum", 0, 0,
                "setSliceMode", "vfoModeCombo", true,
                "ORDINARY mode only — DATA on/off is NOT in this frame, which is why "
                "writes go out as 0x26 (the data.mode row) on every model that has "
                "it and fall back to 0x06 only on an unrecognised radio. The radio "
                "still READS and REPORTS here (0x04, and 0x01 unsolicited). The "
                "SECOND payload byte is the filter slot (1..3) and carries the "
                "passband: an IC-705 cannot report a passband in Hz, so the slot is "
                "the only source. SAM/DRM/DSB have no equivalent and are refused."},
    ControlSpec{"data.mode", 0x26, 0x00, true, "Mode + DATA on/off + filter slot",
                Plane::Slice, Encoding::Enum, Wiring::Both,
                0, 3, "enum", 0, 0,
                "setSliceMode", "vfoModeCombo", true,
                "WHAT MAKES DIGU DIFFERENT FROM USB. Commands 01/04/06 carry only "
                "the mode byte, and USB and USB-D share it — 26 is the only command "
                "that tells them apart, in either direction. It states mode, DATA "
                "and filter slot for the selected VFO in ONE frame, so a mode "
                "change cannot clear DATA and a filter change cannot leave DATA "
                "behind. Written on every mode and filter change, confirmed by a "
                "read, and adopted from the radio at connect and after every "
                "front-panel mode change. Unselected VFO (26 01) is split, which "
                "this backend does not yet model.", IcomFeature::VfoMode},
    ControlSpec{"filter", 0x06, 0, false, "IF filter slot",
                Plane::Slice, Encoding::ModeFilter, Wiring::Both,
                1, 3, "slot", 1, 3,
                "setSliceFilter", "vfoFilterBtn", true,
                "THE SLOT, NOT THE WIDTH — see if.width for the difference. Three "
                "slots whose FACTORY widths change with the mode: SSB 3.0/2.4/1.8k, "
                "CW 1.2k/500/250, RTTY 2.4k/500/250, AM+SAM 9/6/3k, FM 15/10/7k, "
                "WFM one fixed filter. Published per mode as rxFilterWidthsHz, and "
                "those labels are DEFAULTS: an operator who redefined a slot gets a "
                "button whose label is stale, which is why the drawn passband comes "
                "from 1A 03 instead. A seam request that matches a published width "
                "exactly is taken as a slot pick; anything else is a width change."},
    ControlSpec{"if.width", 0x1A, 0x03, true, "IF filter width (actual)",
                Plane::Slice, Encoding::BcdByte, Wiring::Both,
                0, 49, "Hz", 50, 10000,
                "setSliceFilter", "spectrumPassbandEdge", true,
                "THE HZ THE SELECTED SLOT IS ACTUALLY DEFINED AS, which the slot "
                "number cannot tell you. Mode-dependent code table, identical on "
                "IC-705 and IC-7300MK2: SSB/CW 00-09 = 50-500 Hz in 50 Hz and "
                "10-40 = 600-3600 Hz in 100 Hz; RTTY the same but capped at code 31 "
                "(2.7 kHz); AM 00-49 = 200 Hz-10 kHz in 200 Hz. NOTE THE GAP — 550 Hz "
                "does not exist. FM/DV/WFM have NO settable width and this command "
                "does not apply there. Re-read after every mode, DATA and slot change, "
                "because the radio stores a separate width for each combination and "
                "announces none of them. A write REDEFINES the selected slot, which "
                "is exactly what the radio's own FILTER knob does."},
    ControlSpec{"pbt.inner", 0x14, 0x07, true, "Twin PBT inner",
                Plane::Slice, Encoding::Level255, Wiring::Both,
                0, 255, "Hz", -3600, 3600,
                "setSliceFilter", "spectrumPassbandEdge", true,
                "A SIGNED POSITION about 0128, not a magnitude — do NOT put it "
                "through the 0-255-to-percent conversion every other level uses, or "
                "the centre quantises away and the passband walks one step per "
                "round trip. Hz per step SCALES WITH THE WIDTH in circuit: full "
                "deflection is one whole filter width, so the same code is 3.6 kHz in "
                "wide SSB and 250 Hz in narrow CW. Written together with pbt.outer to "
                "SLIDE the passband; the pair moving apart is what narrows it from "
                "the inside, and is the only way an Icom produces an asymmetric "
                "response."},
    ControlSpec{"pbt.outer", 0x14, 0x08, true, "Twin PBT outer",
                Plane::Slice, Encoding::Level255, Wiring::Both,
                0, 255, "Hz", -3600, 3600,
                "setSliceFilter", "spectrumPassbandEdge", true,
                "The other end of the pair — see pbt.inner. setSliceFilter writes "
                "both to the SAME code, because 1A 03 has already set the width and "
                "separating them would subtract from a window that is already the "
                "right size."},
    ControlSpec{"repeater.shift", 0x0F, 0, false, "Repeater shift direction",
                Plane::Slice, Encoding::Enum, Wiring::Both,
                0x10, 0x12, "enum", 0, 2,
                "setSliceRepeaterOffsetDir", "vfoFmDuplexContainer", true,
                "10 simplex, 11 DUP-, 12 DUP+. Polled because CI-V Transceive "
                "does not reliably announce every front-panel change.",
                IcomFeature::FmRepeaterBasic},
    ControlSpec{"repeater.offset", 0x0D, 0, false, "Repeater offset",
                Plane::Slice, Encoding::Bcd6, Wiring::Both,
                0, 999999, "Hz", 0, 99999900,
                "setSliceFmRepeaterOffset", "vfoFmDuplexContainer", true,
                "Read with 0x0C and written with 0x0D. Three little-endian BCD "
                "bytes in 100 Hz units.", IcomFeature::FmRepeaterBasic},
    ControlSpec{"repeater.tone.frequency", 0x1B, 0x00, true,
                "Repeater CTCSS frequency",
                Plane::Slice, Encoding::Bcd6, Wiring::Both,
                0, 2999, "Hz", 0, 299,
                "setSliceFmToneValue", "vfoFmToneContainer", true,
                "Three big-endian BCD bytes in tenths of a hertz. This is the "
                "tone parameter; 16 42 is the independent enable.",
                IcomFeature::FmRepeaterBasic},
    ControlSpec{"repeater.tone.rx", 0x1B, 0x01, true,
                "Receive CTCSS frequency",
                Plane::Slice, Encoding::Bcd6, Wiring::DecodeOnly,
                0, 2999, "Hz", 0, 299,
                "", "", true,
                "IC-9700 extended readback only. Three BCD bytes in tenths of "
                "a hertz; the reserved polarity byte must be zero.",
                IcomFeature::FmRepeaterExtendedReadback},
    ControlSpec{"repeater.dtcs", 0x1B, 0x02, true,
                "DTCS code and polarity",
                Plane::Slice, Encoding::Dtcs, Wiring::Both,
                0, 999, "code", 0, 999,
                "setSliceFmDtcs", "vfoFmToneContainer", true,
                "IC-9700 extended control. Payload bit 4 is TX reverse "
                "and bit 0 is RX reverse; all other polarity bits are rejected.",
                IcomFeature::FmRepeaterExtendedReadback},
    ControlSpec{"repeater.access.ctcss", 0x16, 0x5D, true,
                "FM repeater access mode", Plane::Slice, Encoding::Enum, Wiring::Both,
                0, 9, "enum", 0, 7, "setSliceFmToneMode", "vfoFmToneContainer", true,
                "IC-9700 exposes the complete documented CTCSS, DTCS, and mixed "
                "access vocabulary through the capability-gated FM tone UI.",
                IcomFeature::FmRepeaterCtcssRx},
    ControlSpec{"repeater.tone.rx", 0x1B, 0x01, true,
                "Receive CTCSS frequency", Plane::Slice, Encoding::Bcd6, Wiring::Both,
                0, 2999, "Hz", 0, 299, "setSliceFmToneRxValue", "vfoFmToneContainer", true,
                "Three big-endian BCD bytes in tenths of a hertz. The wire encoding "
                "spans 000.0-299.9; IC-9700 writes accept only the canonical CTCSS list.",
                IcomFeature::FmRepeaterCtcssRx},

    ControlSpec{"af.gain", 0x14, 0x01, true, "AF gain",
                Plane::Slice, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setSliceAudioGain", "sliceAudioGainSlider", true,
                "Was decode-only for the whole first bring-up: read and published, "
                "with no setSliceAudioGain override, so the slider moved and the "
                "radio's volume did not."},
    ControlSpec{"rf.gain", 0x14, 0x02, true, "RF gain",
                Plane::Pan, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setPanRfGain", "panRfGainSlider", true,
                "PERCENT, not dB — the register has no published decibel mapping. "
                "This slider used to drive the preamp (16 02) and label its three "
                "positions '0/1/2 dB'."},
    ControlSpec{"squelch", 0x14, 0x03, true, "Squelch threshold",
                Plane::Slice, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setSliceSquelch", "sliceSquelchSlider", true,
                "NO separate enable exists on this radio — the threshold IS the "
                "control. Off writes 0; a 0 read is off unless it echoes our own "
                "on-at-0 write."},
    ControlSpec{"nr.level", 0x14, 0x06, true, "Noise reduction level",
                Plane::Slice, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setSliceNoiseReduction", "dspNRBtn", true,
                "The slice exposes percent. Sent only while noise reduction is enabled."},
    ControlSpec{"cw.pitch", 0x14, 0x09, true, "CW pitch",
                Plane::Transmit, Encoding::Level255, Wiring::Both,
                0, 255, "Hz", 300, 900,
                "setCwPitch", "cwPitchSlider", true,
                "Shared by the Icom text keyer and the existing CW sidebar."},
    ControlSpec{"tx.power", 0x14, 0x0A, true, "RF power",
                Plane::Transmit, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setTxPower", "txPowerSlider", true, ""},
    ControlSpec{"mic.gain", 0x14, 0x0B, true, "Mic gain",
                Plane::Transmit, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setMicGain", "phoneMicSlider", true,
                "MODEL-CONDITIONAL: normally physical MIC gain 14 0B; on the "
                "IC-9700 while LAN is the active MOD input, the same normalized "
                "Phone control reads and writes model-owned SET 0114."},
    ControlSpec{"cw.speed", 0x14, 0x0C, true, "Keyer speed",
                Plane::Transmit, Encoding::Level255, Wiring::Both,
                0, 255, "wpm", 6, 48,
                "setCwSpeed", "cwSpeedSlider", true,
                "Shared by the Icom text keyer and the existing CW sidebar."},
    ControlSpec{"notch.pos", 0x14, 0x0D, true, "Manual notch position",
                Plane::Slice, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setSliceManualNotch", "dspMNBtn", true,
                "A POSITION across the passband, not a depth. Pushed even while "
                "the notch is off, so the marker and the notch agree on enable."},
    ControlSpec{"comp.level", 0x14, 0x0E, true, "Speech compressor level",
                Plane::Transmit, Encoding::Level255, Wiring::Both,
                0, 255, "step", 0, 10,
                "setSpeechProcessor", "txProcBtn", true,
                "11 hardware steps (0..10) on IC-705/IC-7300MK2/IC-7851 returning "
                "bucket midpoints 11..244 (continuous 0..100% on IC-9700). "
                "16 44 is the enable; this is the compression level."},
    ControlSpec{"nb.level", 0x14, 0x12, true, "Noise blanker level",
                Plane::Slice, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setSliceNoiseBlanker", "dspNBBtn", true, ""},
    ControlSpec{"monitor.level", 0x14, 0x15, true, "Monitor level",
                Plane::Transmit, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setTxMonitor", "phoneMonitorSlider", true,
                "14 15 carries the level and 16 45 carries enable; both are read "
                "from the radio and operator intent crosses one neutral seam verb."},

    ControlSpec{"preamp", 0x16, 0x02, true, "Preamp",
                Plane::Pan, Encoding::Enum, Wiring::Both,
                0, 2, "step", 0, 2,
                "setPanPreamp", "panPreampBtn", true,
                "00 OFF, 01 P.AMP1, 02 P.AMP2 on HF; only 00/01 above 50 MHz. No "
                "published gain figures, so the positions are NAMED, never given "
                "decibels. A set is answered with a bare FB and never echoed."},
    ControlSpec{"agc", 0x16, 0x12, true, "AGC time constant",
                Plane::Slice, Encoding::Enum, Wiring::Both,
                1, 3, "step", 1, 3,
                "setSliceAgc", "sliceAgcCombo", true,
                "01 FAST, 02 MID, 03 SLOW. The seam also carries an AGC threshold "
                "and this radio has none — that half is a documented no-op."},
    ControlSpec{"nb", 0x16, 0x22, true, "Noise blanker",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSliceNoiseBlanker", "dspNBBtn", true, ""},
    ControlSpec{"nr", 0x16, 0x40, true, "Noise reduction",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSliceNoiseReduction", "dspNRBtn", true, ""},
    ControlSpec{"anf", 0x16, 0x41, true, "Auto notch",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSliceAutoNotch", "dspANFBtn", true,
                "A REAL Icom feature, not a Flex one — it finds its own tone, "
                "unlike the manual notch."},
    ControlSpec{"repeater.tone", 0x16, 0x42, true, "Repeater tone enable",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSliceFmToneMode", "vfoFmToneContainer", true,
                "CTCSS transmit tone only. Mutually exclusive with 16 43 TSQL "
                "on Basic-dialect radios.",
                IcomFeature::FmRepeaterBasic},
    ControlSpec{"repeater.tsql", 0x16, 0x43, true, "Tone squelch enable",
                Plane::Slice, Encoding::OnOff, Wiring::Declared,
                0, 1, "on/off", 0, 1,
                "", "", false,
                "Basic-dialect tone squelch needs a separate 16 43 switch.",
                IcomFeature::FmRepeaterCtcssRx},
    ControlSpec{"repeater.access", 0x16, 0x5D, true,
                "FM repeater access selector",
                Plane::Slice, Encoding::Enum, Wiring::DecodeOnly,
                0, 9, "mode", 0, 9,
                "", "", true,
                "IC-9700 extended readback only. Values 00/01/02/03/06/07/08/09 "
                "map to the active model profile's normalized access modes.",
                IcomFeature::FmRepeaterExtendedReadback},
    ControlSpec{"comp", 0x16, 0x44, true, "Speech compressor",
                Plane::Transmit, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSpeechProcessor", "txProcBtn", true, ""},
    ControlSpec{"monitor", 0x16, 0x45, true, "TX monitor",
                Plane::Transmit, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setTxMonitor", "txMonitorBtn", true,
                "The reply used to fall through the 0x16 switch's default and be "
                "dropped, so the button opened at OUR default on a radio that may "
                "have had the monitor on."},
    ControlSpec{"vox", 0x16, 0x46, true, "VOX",
                Plane::Transmit, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setVox", "phoneVoxBtn", true,
                "Enable only. The trigger threshold is a separate level (14 16) "
                "and the DELAY is a SET-menu item (1A 05 0359, in 0.1 s steps) — "
                "not 14 17, which is the ANTI-vox gain."},
    ControlSpec{"vox.gain", 0x14, 0x16, true, "VOX gain",
                Plane::Transmit, Encoding::Level255, Wiring::Both,
                0, 255, "%", 0, 100,
                "setVox", "phoneVoxSlider", true,
                "The trigger threshold. An operator slider change is pushed even "
                "while VOX is off because the register defines the next enable."},
    ControlSpec{"break.in", 0x16, 0x47, true, "Break-in",
                Plane::Transmit, Encoding::Enum, Wiring::Both,
                0, 2, "step", 0, 2,
                "setCwBreakIn", "cwBreakInBtn", true,
                "The existing boolean control selects OFF or semi break-in. "
                "Full break-in needs a future three-state UI."},
    ControlSpec{"notch", 0x16, 0x48, true, "Manual notch",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSliceManualNotch", "dspMNBtn", true, ""},
    ControlSpec{"dial.lock", 0x16, 0x50, true, "Dial lock",
                Plane::Radio, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setRadioDialLock", "sliceLockButtons", true,
                "IC-705, IC-7300MK2, and IC-9700 profile-gated; radio-global "
                "readback is mirrored to every slice lock surface.",
                IcomFeature::DialLock},
    ControlSpec{"notch.width", 0x16, 0x57, true, "Manual notch width",
                Plane::Slice, Encoding::Enum, Wiring::Declared,
                0, 2, "step", 0, 2,
                "", "", false,
                "STUB: 00 wide, 01 mid, 02 narrow. No seam verb carries a notch "
                "width, so the operator's own choice on the radio is left alone."},
    ControlSpec{"dpd", 0x16, 0x67, true, "Digital pre-distortion",
                Plane::Transmit, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "requestTransmitControl", "txApdBtn", true,
                "IC-7610 (fw 1.41+) and IC-7760 radio-side DPD enable/readback. "
                "Radio-owned; unsupported modes or unadjusted bands can force it OFF.",
                IcomFeature::DigitalPredistortion},

    ControlSpec{"atten", 0x11, 0, false, "Attenuator",
                Plane::Pan, Encoding::BcdByte, Wiring::Both,
                0, 0x20, "step", 0, 1,
                "setPanAttenuator", "panAttenuatorBtn", true,
                "NOT sub-addressed: the single data byte IS the setting, in BCD dB "
                "(0x00 off, 0x20 = 20 dB). HF and 50 MHz only — the radio ignores "
                "it above and reports OFF."},

    ControlSpec{"rx.antenna", 0x12, 0x00, true, "Receive-only antenna",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "main/rx", 0, 1,
                "setSliceRxAntenna", "sliceRxAntennaBtn", true,
                "IC-7300MK2-specific: 00 uses ANT1 for receive; 01 selects the "
                "RX-ANT input. A bare 12 read returns 12 00 00/01 on the "
                "tested B6 radio; 12 00 alone previously returned FB. Startup, "
                "periodic and post-write reads adopt the radio selection.",
                IcomFeature::RxAntenna},

    ControlSpec{"ptt", 0x1C, 0x00, true, "PTT",
                Plane::Transmit, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setKeying", "moxBtn", false,
                "Polled continuously, which is how the transmit indicator follows "
                "the radio's own front-panel PTT."},
    ControlSpec{"tuner", 0x1C, 0x01, true, "Antenna tuner",
                Plane::Transmit, Encoding::Enum, Wiring::Both,
                0, 2, "step", 0, 2,
                "setAtu", "txAtuBtn", true,
                "NOT a tune carrier — it runs the model's internal or external "
                "antenna-tuner matching cycle and it KEYS. There is no universal "
                "attachment query, so only exact model profiles with documented tuner "
                "paths publish capabilities().hasTuner and send this command. The "
                "shared button remains visible but unavailable otherwise.",
                IcomFeature::AntennaTuner},
    ControlSpec{"xfc", 0x1C, 0x02, true, "Transmit frequency monitor",
                Plane::Radio, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setTransmitFrequencyCheck",
                "vfoFmReverseButton / rxFmReverseButton", false,
                "Momentary press-and-hold, not persistent REV. The active model "
                "profile attests 1C 02 01 while held and 00 on release; "
                "polled so front-panel XFC updates both repeater-control surfaces. "
                "Excluded from scrub because asserting it changes the receive "
                "frequency during the check.", IcomFeature::TxFrequencyCheck},
    ControlSpec{"repeater.tx.frequency", 0x1C, 0x03, true,
                "Transmit frequency readback",
                Plane::Slice, Encoding::BcdFreq, Wiring::DecodeOnly,
                0, 0, "Hz", 0, 0,
                "", "", true,
                "IC-9700 extended readback only. Refreshed on confirmed PTT "
                "edges; it does not alter the shared RX frequency presentation.",
                IcomFeature::FmRepeaterExtendedReadback},

    ControlSpec{"rit.offset", 0x21, 0x00, true, "RIT / XIT offset",
                Plane::Slice, Encoding::Bcd4, Wiring::Both,
                -9999, 9999, "Hz", -9999, 9999,
                "setSliceRitOffset", "vfoRitSpin", true,
                "ONE register shared by both: 21 01 and 21 02 choose whether it "
                "applies to receive, transmit or both, so the decoded offset is "
                "published to each. A signed magnitude — the sign is a separate "
                "byte, and folding it into the magnitude tunes the wrong way."},
    ControlSpec{"rit.enable", 0x21, 0x01, true, "RIT enable",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSliceRitEnabled", "vfoRitBtn", true, ""},
    ControlSpec{"xit.enable", 0x21, 0x02, true, "XIT (dTX) enable",
                Plane::Slice, Encoding::OnOff, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "setSliceXitEnabled", "vfoXitBtn", true, ""},

    ControlSpec{"mod.input.dataoff", 0x1A, 0x05, true, "DATA OFF MOD input",
                Plane::Radio, Encoding::Bcd4, Wiring::Both,
                0, 5, "enum", 0, 5,
                "invokeExtension icom/audio.pc", "pcAudioBtn", true,
                "MODEL-SPECIFIC: item 0118 and WLAN=03 on IC-705; item 0084 "
                "and LAN=05 on IC-7300MK2. Auto-selected at idle connect when "
                "PC Audio is on (unless opted out) and restored on disconnect; "
                "PC Audio clicks also write only this voice-mode selection.",
                IcomFeature::ModulationInput},
    ControlSpec{"mod.input.data", 0x1A, 0x05, true, "DATA MOD input",
                Plane::Radio, Encoding::Bcd4, Wiring::DecodeOnly,
                0, 5, "enum", 0, 5,
                "", "", true,
                "MODEL-SPECIFIC: item 0119 on IC-705 and 0085 on IC-7300MK2. "
                "Auto-selected to WLAN/LAN at idle connect (unless opted out) "
                "and restored on orderly disconnect; never written by PC Audio.",
                IcomFeature::ModulationInput},

    ControlSpec{"scope.onoff", 0x27, 0x10, true, "Scope on/off",
                Plane::Pan, Encoding::OnOff, Wiring::SendOnly,
                0, 1, "on/off", 0, 1,
                "", "", false,
                "Pushed at connect. BOTH this and scope.output are needed — "
                "enabling only this turns the scope on the radio's own screen and "
                "sends us nothing, the number-one black-panadapter cause.",
                IcomFeature::Scope},
    ControlSpec{"scope.output", 0x27, 0x11, true, "Scope data output",
                Plane::Pan, Encoding::OnOff, Wiring::SendOnly,
                0, 1, "on/off", 0, 1,
                "", "", false, "Pushed at connect; see scope.onoff.", IcomFeature::Scope},
    ControlSpec{"scope.span", 0x27, 0x15, true, "Scope span",
                Plane::Pan, Encoding::Bcd4, Wiring::Both,
                2500, 500000, "Hz", 5000, 1000000,
                "setPanBandwidth", "", false,
                "A HALF-width on the wire and a TOTAL width at the seam. Snaps to "
                "one of eight values; a zoom request that resolves to the current "
                "span moves one detent in the requested direction instead.", IcomFeature::Scope},
    ControlSpec{"scope.reference", 0x27, 0x19, true, "Scope reference level",
                Plane::Pan, Encoding::Bcd4, Wiring::SendOnly,
                -20, 20, "dB", -20, 20,
                "invokeExtension icom/scope.reference", "", false,
                "Signed magnitude with a separate sign byte. Extension-only; no UI.",
                IcomFeature::Scope},
    ControlSpec{"scope.fixededge", 0x27, 0x1E, true, "Scope fixed edges",
                Plane::Pan, Encoding::Bcd4, Wiring::Declared,
                1, 4, "preset", 1, 4,
                "", "", false,
                "Not a control: the backend writes only its own slot 4, for SCROLL-F "
                "and Fixed pan gestures (#6168); operator slots 1-3 are never written.",
                IcomFeature::Scope},

    ControlSpec{"tx.bandwidth.slot", 0x16, 0x58, true, "SSB TX bandwidth slot",
                Plane::Transmit, Encoding::Enum, Wiring::DecodeOnly,
                0, 2, "enum", 0, 2,
                "", "", true,
                "00 WIDE, 01 MID, 02 NAR. NAMES A SLOT, IS NOT A PASSBAND: the edges "
                "live in the SET item the slot points at (tx.bandwidth.edges), and "
                "the radio also swaps slots on its own with the speech compressor. "
                "DECODE-ONLY deliberately — AetherSDR's seam carries Hz, not a preset "
                "name, so a write here would be a control with no operator intent "
                "behind it. Read at connect and used to route the edge read/write to "
                "the slot actually in circuit.", IcomFeature::TxBandwidth},
    ControlSpec{"tx.bandwidth.edges", 0x1A, 0x05, true, "SSB TX passband edges",
                Plane::Transmit, Encoding::Enum, Wiring::Both,
                0, 0x53, "Hz", 100, 2900,
                "setTxFilter", "TX low cut frequency", true,
                "MODEL-SPECIFIC ITEM NUMBERS: IC-7300MK2 00 14/15/16/17 and IC-705 "
                "0019/0020/0021/0022 for WIDE/MID/NAR/SSB-D. ONE PACKED BCD BYTE — "
                "high digit indexes the low-edge table, low digit the high-edge "
                "table. The tables differ: IC-7300MK2 low edges are 100/120/150/200/"
                "300/500 Hz and the IC-705's are 100/200/300/500; both share high "
                "edges 2500/2700/2800/2900. NOTHING BETWEEN THEM EXISTS, so a seam "
                "request SNAPS and the applet must show the read-back, never the "
                "request. UNVERIFIED ON THE IC-705: its own guide cites 0017/0018/0019 "
                "in the 16 58 note, which collides with the SSB TX Tone levels — the "
                "0019-0022 run is the consistent reading and the read-back is what "
                "settles it. A model with no profile gets NO write and an empty "
                "txFilterLowEdgesHz, so the UI and the backend decline together.",
                IcomFeature::TxBandwidth},

    ControlSpec{"gps.position", 0x23, 0x00, true, "GPS position and UTC",
                Plane::Radio, Encoding::GpsPosition, Wiring::DecodeOnly,
                0, 0, "coordinates", 0, 0,
                "", "gpsLocationDialog", true,
                "Latitude/longitude are converted locally to Maidenhead grid. The "
                "frame may also carry altitude, course, speed and complete UTC; it "
                "does not carry an explicit lock bit or satellite telemetry.",
                IcomFeature::GpsPosition},
    ControlSpec{"gps.source", 0x23, 0x01, true, "GPS source",
                Plane::Radio, Encoding::Enum, Wiring::DecodeOnly,
                0, 3, "enum", 0, 3,
                "", "gpsLocationDialog", true,
                "00 off, 01 internal GPS, 03 manual position.",
                IcomFeature::GpsPosition},
    ControlSpec{"gps.ntp.enabled", 0x1A, 0x05, true, "NTP client enable",
                Plane::Radio, Encoding::Bcd4, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "invokeExtension icom/gps.ntp.enabled", "gpsNtpEnabled", true,
                "MODEL-SPECIFIC SET item 0167 on IC-705; written only on operator "
                "intent and confirmed by readback.",
                IcomFeature::GpsTimeConfiguration},
    ControlSpec{"gps.ntp.server", 0x1A, 0x05, true, "NTP server address",
                Plane::Radio, Encoding::Ascii, Wiring::Both,
                1, 64, "characters", 1, 64,
                "invokeExtension icom/gps.ntp.server", "gpsNtpServer", true,
                "MODEL-SPECIFIC SET item 0168 on IC-705; the radio reports a "
                "fixed-width NUL-padded field.",
                IcomFeature::GpsTimeConfiguration},
    ControlSpec{"gps.time.correct", 0x1A, 0x05, true, "GPS Time Correct",
                Plane::Radio, Encoding::Bcd4, Wiring::Both,
                0, 1, "on/off", 0, 1,
                "invokeExtension icom/gps.time-correction", "gpsTimeCorrection", true,
                "MODEL-SPECIFIC SET item 0169 on IC-705; radio-authoritative and "
                "confirmed by readback.",
                IcomFeature::GpsTimeConfiguration},
    ControlSpec{"gps.ntp.access", 0x1A, 0x07, true, "NTP access now",
                Plane::Radio, Encoding::OnOff, Wiring::SendOnly,
                0, 1, "trigger", 0, 1,
                "invokeExtension icom/gps.ntp.sync", "gpsNtpSyncNow", false,
                "01 asks the radio to access its configured NTP server now.",
                IcomFeature::GpsTimeConfiguration},
    ControlSpec{"gps.ntp.result", 0x1A, 0x08, true, "NTP access result",
                Plane::Radio, Encoding::Enum, Wiring::DecodeOnly,
                0, 2, "enum", 0, 2,
                "", "gpsNtpSyncStatus", true,
                "00 not accessed/accessing, 01 succeeded, 02 failed.",
                IcomFeature::GpsTimeConfiguration},

    // ---- Identity / power ------------------------------------------------
    ControlSpec{"squelch.composite", 0x15, 0x05, true, "Composite squelch status",
                Plane::Meter, Encoding::OnOff, Wiring::Declared,
                0, 1, "on/off", 0, 1,
                "", "", false,
                "Composite squelch includes the active tone or digital squelch."},
    ControlSpec{"id", 0x19, 0x00, true, "Transceiver ID",
                Plane::Radio, Encoding::None, Wiring::Both,
                0, 255, "civ-addr", 0, 255,
                "", "", true,
                "Model discovery. A backend that hardcodes 0xA4 mis-decodes an "
                "IC-9700 (0xA2) or IC-7610 (0x98) and the failure looks like "
                "corrupt spectrum rather than a wrong model."},
    ControlSpec{"power", 0x18, 0, false, "Power off / on",
                Plane::Radio, Encoding::OnOff, Wiring::Declared,
                0, 1, "on/off", 0, 1,
                "", "", false,
                "Standby uses the disconnect sequence with a live power-off "
                "setting and RX check. General power-off and reboot are unavailable."},
};

consteval ControlSpec sharedSpec(std::string_view id)
{
    return *std::ranges::find(kSpecs, id, &ControlSpec::id);
}

constexpr std::array kSelectedBandSpecs{
    sharedSpec("id"),
    ControlSpec{"freq", 0x25, 0x00, true, "MAIN selected VFO frequency",
                Plane::Slice, Encoding::BcdFreq, Wiring::Both, 0, 0, "Hz", 0, 0,
                "setSliceFrequency", "vfoFreqLabel", true,
                "The published range is the readback envelope across all regions. "
                "The selected region's profile limits tuning."},
    ControlSpec{"mode", 0x26, 0x00, true, "MAIN selected VFO mode",
                Plane::Slice, Encoding::ModeFilter, Wiring::Both, 0, 0, "", 0, 0,
                "setSliceMode", "vfoModeCombo", true, "Includes DATA and filter slot.", IcomFeature::VfoMode},
    ControlSpec{"data.mode", 0x26, 0x00, true, "MAIN selected VFO DATA",
                Plane::Slice, Encoding::Enum, Wiring::Both, 0, 1, "on/off", 0, 1,
                "setSliceMode", "vfoModeCombo", true, "", IcomFeature::VfoMode},
    ControlSpec{"filter", 0x26, 0x00, true, "MAIN selected VFO filter",
                Plane::Slice, Encoding::Enum, Wiring::Both, 1, 3, "slot", 1, 3,
                "setSliceFilterPreset", "vfoFilterBtn", true, "", IcomFeature::VfoMode},
    ControlSpec{"receiver.selected", 0x07, 0xD2, true, "Operating band",
                Plane::Radio, Encoding::Enum, Wiring::DecodeOnly, 0, 1, "band", 0, 1,
                "", "", true, "00 MAIN, 01 SUB.", IcomFeature::SelectedBandDualwatch},
    ControlSpec{"receiver.dualwatch", 0x16, 0x59, true, "Dualwatch",
                Plane::Radio, Encoding::OnOff, Wiring::Both, 0, 1, "on/off", 0, 1,
                "invokeExtension icom/receiver.dualwatch", "", true, "", IcomFeature::SelectedBandDualwatch},
    ControlSpec{"ptt", 0x1C, 0x00, true, "Radio PTT readback",
                Plane::Radio, Encoding::OnOff, Wiring::DecodeOnly, 0, 1, "on/off", 0, 1,
                "", "", false, "Observes the station transmitter."},
    ControlSpec{"audio.output", 0x1A, 0x05, true, "Wi-Fi AF/IF output",
                Plane::Radio, Encoding::Enum, Wiring::DecodeOnly, 0, 1, "enum", 0, 1,
                "", "", true, "SET item 0122 selects AF (00) or 12 kHz IF (01)."},
    ControlSpec{"scope.onoff", 0x27, 0x10, true, "Scope on/off",
                Plane::Pan, Encoding::OnOff, Wiring::Both, 0, 1, "on/off", 0, 1,
                "", "", true, "Requested and read back at connect.", IcomFeature::Scope},
    ControlSpec{"scope.output", 0x27, 0x11, true, "Scope data output",
                Plane::Pan, Encoding::OnOff, Wiring::Both, 0, 1, "on/off", 0, 1,
                "", "", true, "The waveform subscription is independent of the display.", IcomFeature::Scope},
    ControlSpec{"scope.source", 0x27, 0x12, true, "Displayed scope source",
                Plane::Pan, Encoding::Enum, Wiring::Both, 0, 1, "band", 0, 1,
                "invokeExtension icom/scope.source", "", true, "00 MAIN, 01 SUB.", IcomFeature::Scope},
    ControlSpec{"scope.single", 0x27, 0x13, true, "Single scope",
                Plane::Pan, Encoding::Enum, Wiring::DecodeOnly, 0, 0, "", 0, 0,
                "", "", true, "The radio documents a fixed value of 00.", IcomFeature::Scope},
    ControlSpec{"scope.mode", 0x27, 0x14, true, "Scope mode",
                Plane::Pan, Encoding::Enum, Wiring::Both, 0, 3, "", 0, 0,
                "setPanScopeMode", "", false, "The selector identifies the displayed band.", IcomFeature::Scope},
    sharedSpec("scope.span"),
    ControlSpec{"scope.slot", 0x27, 0x16, true, "Displayed edge slot",
                Plane::Pan, Encoding::Enum, Wiring::Both, 1, 4, "slot", 1, 4,
                "", "", false, "Fixed and Scroll-F use the radio's edge presets.", IcomFeature::Scope},
    ControlSpec{"scope.reference", 0x27, 0x19, true, "Shared scope reference level",
                Plane::Pan, Encoding::Bcd4, Wiring::Both, -20, 20, "dB", -20, 20,
                "invokeExtension icom/scope.reference", "", false,
                "A single REF value applies to both source selectors in 0.5 dB increments.", IcomFeature::Scope},
    sharedSpec("scope.fixededge"),
};

}

std::span<const ControlSpec> controlSpecs(const IcomModelProfile& profile)
{
    if (profile.selectedBandDualwatch) {
        return kSelectedBandSpecs;
    }
    return kSpecs;
}

NeutralRange publishedNeutralRange(const IcomModel& model, const ControlSpec& spec)
{
    if (spec.id == "freq") {
        if (const auto envelope = regionalTuningEnvelope(model.civAddress)) {
            return {static_cast<std::int64_t>(envelope->minHz),
                    static_cast<std::int64_t>(envelope->maxHz)};
        }
    }
    return {spec.neutralLow, spec.neutralHigh};
}

bool controlSupported(const IcomModel& model, const IcomModelProfile& profile,
                      const ControlSpec& spec) noexcept
{
    if (spec.id == "squelch.composite") {
        return profile.hasCompositeSquelch;
    }
    if (spec.id == "repeater.tsql") {
        return profile.supports(IcomFeature::FmRepeaterCtcssRx)
            && profile.fmRepeater
            && profile.fmRepeater->dialect == FmRepeaterDialect::Basic;
    }
    if (spec.id == "repeater.access.ctcss"
        || (spec.id == "repeater.tone.rx"
            && spec.requiredFeature == IcomFeature::FmRepeaterCtcssRx)) {
        return profile.supports(IcomFeature::FmRepeaterCtcssRx)
            && profile.fmRepeater
            && profile.fmRepeater->dialect == FmRepeaterDialect::Extended;
    }
    if (spec.requiredFeature == IcomFeature::Scope) {
        return model.hasScope;
    }
    return profile.supports(spec.requiredFeature);
}

std::string_view encodingName(Encoding e)
{
    switch (e) {
    case Encoding::None:       return "none";
    case Encoding::Level255:   return "level255";
    case Encoding::OnOff:      return "onoff";
    case Encoding::Enum:       return "enum";
    case Encoding::BcdByte:    return "bcd-byte";
    case Encoding::BcdFreq:    return "bcd-freq";
    case Encoding::ModeFilter: return "mode+filter";
    case Encoding::Bcd4:       return "bcd4";
    case Encoding::Bcd6:       return "bcd6";
    case Encoding::Dtcs:       return "dtcs";
    case Encoding::Ascii:      return "ascii";
    case Encoding::GpsPosition: return "gps-position";
    }
    return "?";
}

std::string_view planeName(Plane p)
{
    switch (p) {
    case Plane::Slice:    return "slice";
    case Plane::Transmit: return "transmit";
    case Plane::Pan:      return "pan";
    case Plane::Radio:    return "radio";
    case Plane::Meter:    return "meter";
    case Plane::None:     return "none";
    }
    return "?";
}

std::string_view wiringName(Wiring w)
{
    switch (w) {
    case Wiring::Both:       return "both";
    case Wiring::SendOnly:   return "send-only";
    case Wiring::DecodeOnly: return "decode-only";
    case Wiring::Declared:   return "declared-only";
    }
    return "?";
}

}
