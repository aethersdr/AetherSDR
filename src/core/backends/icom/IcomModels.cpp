#include "core/backends/icom/IcomModels.h"

#include "core/backends/icom/CivCodec.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <string>

namespace AetherSDR::icom {
namespace {

constexpr std::array<IcomModel, 9> kModels{{
    {
         0xA4,  "IC-705",
         1,  2,
         true,  true,
         true,  475,  160,
         11,
         kFreqBytes,
         true,  10.0,
         30'000ULL,  470'000'000ULL,
         true,
         "160m,80m,60m,40m,30m,20m,17m,15m,12m,10m,6m,2m,440",
    },
    {
        0xBA, "IC-7110", 2, 2,
         true,  true,
         true, 475, 160, 11,
        kFreqBytes,
         false, 0.0,
        30'000ULL, 440'000'000ULL,
         true,
         "160m,80m,60m,40m,30m,20m,17m,15m,12m,10m,6m,2m,440",
    },
    {
        0xA2, "IC-9700", 2, 2,
         true,  false,
         true, 475, 160, 11,
        kFreqBytes,
        true, 100.0,
        144'000'000ULL, 1'300'000'000ULL,
         false,
         "2m,440,23cm",
    },
    {
        0x98, "IC-7610", 2, 1,
         true,  false,
         true, 689, 200, 15,
        kFreqBytes,
        true, 100.0,
        30'000ULL, 60'000'000ULL,
         true,
         "",
    },
    {
        0xB2, "IC-7760", 2, 1, true, false,
        true, 689, 200, 15, kFreqBytes,
        true, 200.0, 30'000ULL, 60'000'000ULL, true, "",
    },
    {
        0x8E, "IC-7851", 2, 1,
        true, false,
        true, 689, 200, 15,
        kFreqBytes,
        true, 200.0,
        30'000ULL, 60'000'000ULL,
        false,
         "",
    },
    {
        0x94, "IC-7300", 1, 2,
         false,  false,
        true, 475, 160, 11,
        kFreqBytes,
        true, 100.0,
        30'000ULL, 74'800'000ULL,
        false,
         "",
    },
    {
        0xB6, "IC-7300MK2", 1, 2,
         true,  false,
         true, 475, 160, 11,
        kFreqBytes,
        true, 100.0,
        30'000ULL, 74'800'000ULL,
         true,
         "",
    },
    {
        0xAC, "IC-905", 1, 2,
        true, false,
        true, 475, 160, 11,
         6,
        true, 10.0,
        144'000'000ULL, 10'500'000'000ULL,
        false,
         "",
    },
}};

constexpr IcomModel kUnknown{
     0x00,  "Unknown Icom",
     1,  2,
     true,  false,
     false,  0,  0,
     11,
     kFreqBytes,
     false,  0.0,
     0,  0,
     false,
     "",
};

constexpr std::array<IcomBand, 3> kIc9700Bands{{
    {"2m",     144'000'000ULL,   148'000'000ULL, 100.0},
    {"440",    430'000'000ULL,   450'000'000ULL,  75.0},
    {"23cm", 1'240'000'000ULL, 1'300'000'000ULL,  10.0},
}};

constexpr std::array<IcomBand, 2> kIc7110Bands{{
    {"",          30'000ULL, 146'000'000ULL, 0.0},
    {"440",  430'000'000ULL, 440'000'000ULL, 0.0},
}};

constexpr std::array<IcomBand, 2> kIc7110UsBands{{
    {"",         30'000ULL, 148'000'000ULL, 0.0},
    {"440", 420'000'000ULL, 450'000'000ULL, 0.0},
}};

constexpr std::array<ModulationInputChoice, 4> kIc705ModInputs{{
    {0x00, "MIC",     ModSourceMic},
    {0x01, "USB",     ModSourceUsb},
    {0x02, "MIC+USB", ModSourceMic | ModSourceUsb},
    {0x03, "WLAN",    ModSourceNetwork},
}};

constexpr std::array<ModulationInputChoice, 6> kIc9700ModInputs{{
    {0x00, "MIC",     ModSourceMic},
    {0x01, "ACC",     ModSourceAccessory},
    {0x02, "MIC+ACC", ModSourceMic | ModSourceAccessory},
    {0x03, "USB",     ModSourceUsb},
    {0x04, "MIC+USB", ModSourceMic | ModSourceUsb},
    {0x05, "LAN",     ModSourceNetwork},
}};

constexpr std::array<ModulationInputChoice, 6> kIc7300Mk2ModInputs{{
    {0x00, "MIC",     ModSourceMic},
    {0x01, "USB",     ModSourceUsb},
    {0x02, "ACC",     ModSourceAccessory},
    {0x03, "MIC+USB", ModSourceMic | ModSourceUsb},
    {0x04, "MIC+ACC", ModSourceMic | ModSourceAccessory},
    {0x05, "LAN",     ModSourceNetwork},
}};

constexpr std::array<std::string_view, 3> kHfPreampLabels{
    "OFF", "P.AMP1", "P.AMP2"};
constexpr std::array<std::string_view, 2> kIc9700PreampLabels{
    "OFF", "P.AMP INT"};
constexpr std::array<AttenStep, 2> kHfAttenuatorSteps{{
    {"OFF", 0}, {"20 dB", 20}}};
constexpr std::array<AttenStep, 8> kIc7851AttenuatorSteps{{
    {"OFF", 0}, {"3 dB", 3}, {"6 dB", 6}, {"9 dB", 9},
    {"12 dB", 12}, {"15 dB", 15}, {"18 dB", 18}, {"21 dB", 21},
}};
constexpr std::array<std::string_view, 12> kIc7300Mk2Modes{
    "LSB", "USB", "CW", "CWL", "AM", "DAM", "FM", "DIGL", "DIGU", "DFM", "RTTY", "RTTYR"};
constexpr std::array<std::string_view, 13> kIc705Modes{
    "USB", "LSB", "CW", "CWL", "AM", "DAM", "FM", "DFM", "WFM", "DIGU", "DIGL", "RTTY", "RTTYR"};
constexpr std::array<std::string_view, 1> kIc705ReceiveOnlyModes{"WFM"};

constexpr std::array<std::string_view, 12> kIc9700Modes{
    "USB", "LSB", "CW", "CWL", "AM", "DAM", "FM", "DFM", "DIGU", "DIGL", "RTTY", "RTTYR"};
constexpr std::array<std::string_view, 0> kIc9700ReceiveOnlyModes{};

constexpr std::array<std::string_view, 8> kExtendedFmAccessModes{
    "off", "ctcss_tx", "ctcss_rx", "ctcss_txrx",
    "dtcs_tx", "dtcs_txrx", "ctcss_tx_dtcs_rx", "dtcs_tx_ctcss_rx"};
constexpr std::array<std::string_view, 4> kToneSquelchFmAccessModes{
    "off", "ctcss_tx", "ctcss_rx", "ctcss_txrx"};

constexpr std::array<FeatureEvidence, 6> kIc7110Evidence{{
    {IcomFeature::Core, EvidenceKind::OfficialGuide,
     "IC-7110 A7894-4J, CI-V identity 19 00 and MAIN/SUB operating band 07 D2"},
    {IcomFeature::Scope, EvidenceKind::OfficialGuide,
     "IC-7110 A7894-4J pp.16-17,29-31: one selectable 475-point Wi-Fi scope, 0-160"},
    {IcomFeature::VfoMode, EvidenceKind::OfficialGuide,
     "IC-7110 A7894-4J pp.16,29: 25/26 select MAIN-band VFOs, DATA 00/01"},
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuide,
     "IC-7110 A7894-4J pp.6-7,18, commands 14 0C and 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-7110 A7894-4J pp.6-7, commands 14 09, 14 0C, 16 47"},
    {IcomFeature::SelectedBandDualwatch, EvidenceKind::OfficialGuide,
     "IC-7110 A7894-4J: 16 59 reads or sets Dualwatch"},
}};

constexpr std::array<FeatureEvidence, 9> kDualReceiverEvidence{{
    {IcomFeature::Core, EvidenceKind::OfficialGuide,
     "IC-7610 A7380-7EX-4; IC-7760 A7788-8EX-2, 25/26/29 and 1C 00/03"},
    {IcomFeature::Scope, EvidenceKind::OfficialGuide,
     "IC-7610 pp.14-15; IC-7760 pp.24-26, 689 amplitudes, 0-200"},
    {IcomFeature::VfoMode, EvidenceKind::OfficialGuide,
     "Model CI-V guides: 26 MAIN/SUB, DATA OFF/D1/D2/D3, FIL1/FIL2/FIL3"},
    {IcomFeature::ModulationInput, EvidenceKind::OfficialGuide,
     "IC-7610 SET 0090-0094; IC-7760 SET 0128-0132"},
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuide,
     "IC-7610 A7380-7EX-4 pp.3-4,10 and IC-7760 A7788-8EX-2 pp.4-5,17, commands 14 0C and 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-7610 A7380-7EX-4 pp.3-4 and IC-7760 A7788-8EX-2 p.4, commands 14 09, 14 0C, 16 47"},
    {IcomFeature::AntennaTuner, EvidenceKind::OfficialGuide,
     "IC-7610 and IC-7760 model CI-V guides, 1C 01"},
    {IcomFeature::AntennaRouting, EvidenceKind::OfficialGuide,
     "IC-7610 A7380-7EX-4 and IC-7760 A7788-8EX-2, commands 12/29 and antenna TYPE SET"},
    {IcomFeature::DigitalPredistortion, EvidenceKind::OfficialGuide,
     "IC-7610 A7380-7EX-4 p.4 (fw 1.41+) and IC-7760 A7788-8EX-2 p.5, command 16 67"},
}};
constexpr std::array<std::string_view, 12> kDualReceiverModes{
    "LSB", "USB", "CW", "CWL", "AM", "DAM", "FM", "DIGL", "DIGU", "DFM", "RTTY", "RTTYR"};
constexpr std::array<FeatureEvidence, 14> kIc785xEvidence{{
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuide,
     "IC-7850/7851 A7205H-1EX-3 pp.18-3,18-4,18-13, commands 14 0C and 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-7850/7851 A7205H-1EX-3 pp.18-3,18-4, commands 14 09, 14 0C, 16 47"},
    {IcomFeature::Core, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, 25/26/29 and 1C 00/03"},
    {IcomFeature::Scope, EvidenceKind::OfficialGuide,
     "IC-7850/7851 firmware 1.40 supplement; 689 bins, 0-200 modern display"},
    {IcomFeature::VfoMode, EvidenceKind::OfficialGuide,
     "IC-7850/7851 edition 3, 26 MAIN/SUB DATA OFF/D1/D2/D3 and FIL1/FIL2/FIL3"},
    {IcomFeature::ModulationInput, EvidenceKind::OfficialGuide,
     "IC-7850/7851 SET 0062-0066; LAN output 0056"},
    {IcomFeature::TxBandwidth, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, 16 58 and SET 0019-0021, 0320"},
    {IcomFeature::AntennaTuner, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual, 1C 01"},
    {IcomFeature::AntennaRouting, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, commands 12/29 and SET 0306-0308"},
    {IcomFeature::DialLock, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, 16 50 / 29 rr 16 50"},
    {IcomFeature::FmRepeaterBasic, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, 16 42 and 1B 00"},
    {IcomFeature::FmRepeaterCtcssRx, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, 16 42/43 and 1B 00/01"},
    {IcomFeature::TxFrequencyCheck, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, 1C 02/03"},
    {IcomFeature::MemoryChannels, EvidenceKind::OfficialGuide,
     "IC-7850/7851 instruction manual edition 3, command 1A 00 single-VFO memory records"},
}};
constexpr std::array<ModulationInputChoice, 6> kIc7610LanChoice{{
    {0x00, "MIC", ModSourceMic}, {0x01, "ACC", ModSourceAccessory},
    {0x02, "MIC/ACC", ModSourceMic | ModSourceAccessory},
    {0x03, "USB", ModSourceUsb}, {0x04, "MIC/USB", ModSourceMic | ModSourceUsb},
    {0x05, "LAN", ModSourceNetwork}}};
constexpr std::array<ModulationInputChoice, 10> kIc7760LanChoice{{
    {0x00, "MIC", ModSourceMic}, {0x01, "USB", ModSourceUsb},
    {0x02, "LINE-IN", ModSourceAccessory}, {0x03, "ACC", ModSourceAccessory},
    {0x04, "MIC/USB", ModSourceMic | ModSourceUsb},
    {0x05, "MIC/LINE-IN", ModSourceMic | ModSourceAccessory},
    {0x06, "MIC/ACC", ModSourceMic | ModSourceAccessory},
    {0x07, "MIC/USB/ACC", ModSourceMic | ModSourceUsb | ModSourceAccessory},
    {0x08, "MIC/LINE-IN/ACC", ModSourceMic | ModSourceAccessory},
    {0x09, "LAN", ModSourceNetwork}}};
constexpr std::array<ModulationInputChoice, 11> kIc785xModChoices{{
    {0x00, "MIC", ModSourceMic}, {0x01, "ACC-A", ModSourceAccessory},
    {0x02, "ACC-B", ModSourceAccessory},
    {0x03, "MIC/ACC-A", ModSourceMic | ModSourceAccessory},
    {0x04, "MIC/ACC-B", ModSourceMic | ModSourceAccessory},
    {0x05, "ACC-A/ACC-B", ModSourceAccessory},
    {0x06, "MIC/ACC-A/ACC-B", ModSourceMic | ModSourceAccessory},
    {0x07, "S/P DIF", ModSourceNone}, {0x08, "USB", ModSourceUsb},
    {0x09, "LAN", ModSourceNetwork}, {0x10, "MIC/USB", ModSourceMic | ModSourceUsb}}};

constexpr std::array<FeatureEvidence, 18> kIc705Evidence{{
    {IcomFeature::Core, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020; live IC-705 bring-up"},
    {IcomFeature::Scope, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020, command 27"},
    {IcomFeature::VfoMode, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020, 26 00"},
    {IcomFeature::ModulationInput, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020, SET 0116-0119"},
    {IcomFeature::TxBandwidth, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide 2020, SET 0019-0022"},
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020, command 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide p.4, commands 14 09, 14 0C, 16 47"},
    {IcomFeature::FmRepeaterBasic, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020; live tone/level/offset/XFC proof"},
    {IcomFeature::FmRepeaterExtended, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide 2020, 16 5D and 1B 00/01/02"},
    {IcomFeature::FmRepeaterExtendedReadback, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide 2020, 16 5D and 1B 01/02"},
    {IcomFeature::FmRepeaterCtcssRx, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide 2020, 16 5D and 1B 00/01"},
    {IcomFeature::TxFrequencyCheck, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020, 1C 02"},
    {IcomFeature::DialLock, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide 2020, 16 50"},
    {IcomFeature::RxAntenna, EvidenceKind::None, "not supported"},
    {IcomFeature::GpsPosition, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020, 23 00/01; live position proof 2026-08-21"},
    {IcomFeature::GpsTimeConfiguration, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-705 CI-V Reference Guide 2020, SET 0167-0169 and 1A 07/08; live NTP proof 2026-08-21"},
    {IcomFeature::MemoryChannels, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide 2020, command 1A 00 memory-channel records"},
    {IcomFeature::AntennaTuner, EvidenceKind::OfficialGuide,
     "IC-705 CI-V Reference Guide 2020, command 1C 01"},
}};

constexpr std::array<FeatureEvidence, 16> kIc7300Mk2Evidence{{
    {IcomFeature::Core, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-7300MK2 CI-V Reference Guide; live IC-7300MK2 bring-up"},
    {IcomFeature::Scope, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, command 27"},
    {IcomFeature::VfoMode, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, 26 00"},
    {IcomFeature::ModulationInput, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-7300MK2 CI-V Reference Guide, SET 0081-0085"},
    {IcomFeature::TxBandwidth, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, SET 0014-0017"},
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, command 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide pp.5-6, commands 14 09, 14 0C, 16 47"},
    {IcomFeature::RxAntenna, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-7300MK2 CI-V Reference Guide, 12 00; live readback returned FB"},
    {IcomFeature::FmRepeaterBasic, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, 0C/0D, 0F, 16 42, 1B 00"},
    {IcomFeature::FmRepeaterExtended, EvidenceKind::None,
     "DTCS and mixed tone access not documented for IC-7300MK2"},
    {IcomFeature::FmRepeaterExtendedReadback, EvidenceKind::None,
     "extended repeater readback is not attested"},
    {IcomFeature::FmRepeaterCtcssRx, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, 16 42/43 and 1B 00/01"},
    {IcomFeature::TxFrequencyCheck, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, 1C 02/03"},
    {IcomFeature::DialLock, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, 16 50"},
    {IcomFeature::MemoryChannels, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, command 1A 00 memory-channel records"},
    {IcomFeature::AntennaTuner, EvidenceKind::OfficialGuide,
     "IC-7300MK2 CI-V Reference Guide, command 1C 01"},
}};

constexpr std::array<FeatureEvidence, 16> kIc9700Evidence{{
    {IcomFeature::Core, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 CI-V Reference Guide 2019; live IC-9700 trace"},
    {IcomFeature::Scope, EvidenceKind::LiveHardware,
     "live IC-9700 475-point scope trace, 2026-08-05"},
    {IcomFeature::VfoMode, EvidenceKind::LiveHardware,
     "live IC-9700 26 00 reply, 2026-08-14"},
    {IcomFeature::ModulationInput, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 CI-V Reference Guide 2019, SET 0112-0116 (printed p.7); "
     "live IC-9700 LAN MOD read/write proof"},
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuide,
     "IC-9700 CI-V A7508-3EX-4 pp.4-5,13, commands 14 0C and 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-9700 CI-V A7508-3EX-4 pp.4-5, commands 14 09, 14 0C, 16 47"},
    {IcomFeature::FmRepeaterBasic, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 CI-V Reference Guide 2019; PR #5149 live trace"},
    {IcomFeature::FmRepeaterExtended, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 CI-V Reference Guide 2019, pp. 4-5 and 11; PR #5149 live trace"},
    {IcomFeature::FmRepeaterExtendedReadback,
     EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 16 5D, 1B 01/02 and 1C 03; PR #5149 live trace"},
    {IcomFeature::FmRepeaterCtcssRx, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 CI-V Reference Guide 2019, 16 5D and 1B 00/01; live IC-9700"},
    {IcomFeature::TxFrequencyCheck, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 CI-V Reference Guide 2019, 1C 02/03; PR #5149 live trace"},
    {IcomFeature::DialLock, EvidenceKind::OfficialGuideAndLiveHardware,
     "IC-9700 CI-V Reference Guide 2019, 16 50; PR #5261 live proof"},
    {IcomFeature::CivDataRestart, EvidenceKind::CrossReferenced,
     "wfview RS-BA1 data-start implementation and published physical IC-9700 watchdog log"},
    {IcomFeature::MemoryChannels, EvidenceKind::OfficialGuide,
     "IC-9700 CI-V Reference Guide 2019, command 1A 00 memory-channel records"},
    {IcomFeature::RxAntenna, EvidenceKind::None, "not attested"},
    {IcomFeature::AntennaTuner, EvidenceKind::None,
     "IC-9700 CI-V Reference Guide does not declare an antenna tuner"},
}};

constexpr std::array<FeatureEvidence, 3> kIc7300Evidence{{
    {IcomFeature::AntennaTuner, EvidenceKind::OfficialGuide,
     "IC-7300 Full Manual A7292-4EX-12 p.19-7, command 1C 01"},
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuide,
     "IC-7300 Full Manual A7292-4EX-12 pp.19-3,19-4,19-13, commands 14 0C and 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-7300 Full Manual A7292-4EX-12 p.19-3, commands 14 09, 14 0C, 16 47"},
}};

constexpr std::array<FeatureEvidence, 2> kIc905Evidence{{
    {IcomFeature::CwTextKeyer, EvidenceKind::OfficialGuide,
     "IC-905 CI-V A7711-9EX-2 pp.4-5,17, commands 14 0C and 17"},
    {IcomFeature::CwKeyerControls, EvidenceKind::OfficialGuide,
     "IC-905 CI-V A7711-9EX-2 p.4, commands 14 09, 14 0C, 16 47"},
}};

}

namespace {
constexpr std::array<std::string_view, 2> kIc7110Markets{"US", "EU"};
}

const IcomModel* modelForId(std::uint8_t addr, std::string_view market)
{
    if (addr == 0xBA && std::ranges::find(kIc7110Markets, market) != kIc7110Markets.end()) {
        static const IcomModel us = [] {
            auto m = *modelForId(0xBA);
            m.market = "US";
            m.tuningMaxHz = kIc7110UsBands.back().highHz;
            return m;
        }();
        static const IcomModel eu = [] {
            auto m = *modelForId(0xBA);
            m.market = "EU";
            m.bands = "160m,80m,60m,40m,30m,20m,17m,15m,12m,10m,6m,4m,2m,440";
            return m;
        }();
        return market == "US" ? &us : &eu;
    }
    for (const auto& m : kModels)
        if (m.civAddress == addr)
            return &m;
    return nullptr;
}

std::optional<IcomTuningEnvelope> regionalTuningEnvelope(std::uint8_t addr)
{
    const IcomModel* base = modelForId(addr);
    if (!base)
        return std::nullopt;
    IcomTuningEnvelope envelope{base->tuningMinHz, base->tuningMaxHz};
    for (const std::string_view market : kIc7110Markets) {
        const IcomModel* regional = modelForId(addr, market);
        envelope.minHz = std::min(envelope.minHz, regional->tuningMinHz);
        envelope.maxHz = std::max(envelope.maxHz, regional->tuningMaxHz);
    }
    return envelope;
}

namespace {
std::string canonicalName(std::string_view in)
{
    std::string out;
    for (char c : in) {
        if (c == '-' || c == ' ' || c == '_')
            continue;
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return out;
}
}

const IcomModel* modelForName(std::string_view name)
{
    if (name.empty())
        return nullptr;
    const std::string wanted = canonicalName(name);
    for (const auto& m : kModels)
        if (canonicalName(m.name) == wanted)
            return &m;
    return nullptr;
}

std::span<const IcomModel> knownModels() { return kModels; }

const IcomModel& unknownModel() { return kUnknown; }

std::span<const IcomBand> bandsFor(const IcomModel& model) noexcept
{
    return profileFor(model).bands;
}

std::optional<double> bandRatedPowerWatts(const IcomModel& model,
                                          std::uint64_t hz) noexcept
{
    const std::span<const IcomBand> bands = bandsFor(model);
    const auto active = std::ranges::find_if(bands, [hz](const IcomBand& band) {
        return hz >= band.lowHz && hz <= band.highHz;
    });
    if (active == bands.end() || active->maxWatts <= 0.0) {
        return std::nullopt;
    }
    return active->maxWatts;
}

bool supportsFrequency(const IcomModel& model, std::uint64_t hz) noexcept
{
    if (const std::span<const IcomBand> bands = bandsFor(model); !bands.empty()) {
        return std::ranges::any_of(bands, [hz](const IcomBand& band) {
            return hz >= band.lowHz && hz <= band.highHz;
        });
    }
    if (model.tuningMinHz == 0 || model.tuningMaxHz == 0) {
        return true;
    }
    return hz >= model.tuningMinHz && hz <= model.tuningMaxHz;
}

std::uint64_t nearestSupportedFrequency(const IcomModel& model,
                                        std::uint64_t hz) noexcept
{
    if (supportsFrequency(model, hz)) {
        return hz;
    }
    if (const std::span<const IcomBand> bands = bandsFor(model); !bands.empty()) {
        std::uint64_t nearest = bands.front().lowHz;
        std::uint64_t distance = hz > nearest ? hz - nearest : nearest - hz;
        for (const IcomBand& band : bands) {
            for (const std::uint64_t edge : {band.lowHz, band.highHz}) {
                const std::uint64_t edgeDistance = hz > edge ? hz - edge : edge - hz;
                if (edgeDistance < distance) {
                    nearest = edge;
                    distance = edgeDistance;
                }
            }
        }
        return nearest;
    }
    if (model.tuningMinHz == 0 || model.tuningMaxHz == 0) {
        return hz;
    }
    return std::clamp(hz, model.tuningMinHz, model.tuningMaxHz);
}

std::optional<ModulationProfile> modulationProfileFor(const IcomModel& model)
{
    return profileFor(model).modulation;
}

constexpr std::array<int, 4> kTbwLowIc705{100, 200, 300, 500};
constexpr std::array<int, 6> kTbwLowIc7300Mk2{100, 120, 150, 200, 300, 500};
constexpr std::array<int, 4> kTbwHigh{2500, 2700, 2800, 2900};

std::optional<TxBandwidthProfile> txBandwidthProfileFor(const IcomModel& model)
{
    return profileFor(model).txBandwidth;
}

int edgeIndexFor(std::span<const int> table, int hz) noexcept
{
    if (table.empty())
        return 0;
    std::size_t best = 0;
    int bestDelta = std::abs(table[0] - hz);
    for (std::size_t i = 1; i < table.size(); ++i) {
        const int delta = std::abs(table[i] - hz);
        if (delta < bestDelta) {
            best = i;
            bestDelta = delta;
        }
    }
    return static_cast<int>(best);
}

int nearestEdgeHz(std::span<const int> table, int hz) noexcept
{
    if (table.empty())
        return hz;
    return table[static_cast<std::size_t>(edgeIndexFor(table, hz))];
}

std::optional<std::uint8_t> parseModelIdReply(const CivFrame& frame)
{
    if (frame.cmd != cmd::kReadId || !frame.hasSub || frame.sub != 0x00)
        return std::nullopt;
    if (frame.data.size() != 1 || frame.from == kBroadcastAddress
        || frame.from >= kControllerAddress
        || (frame.to != kControllerAddress && frame.to != kBroadcastAddress)) {
        return std::nullopt;
    }
    return frame.data[0];
}

std::span<const CurvePoint> powerCurveFor(const IcomModel& model)
{
    const MeterCalibrationProfile& meters = profileFor(model).meters;
    if (meters.powerConversion
        == MeterCalibrationProfile::PowerConversion::RelativePercentOfBandRating) {
        return powerCurveIc9700();
    }
    return powerCurveForCalibration(meters.calibration);
}

std::span<const std::string_view> preampLabelsFor(const IcomModel& model,
                                                      std::uint64_t frequencyHz)
{
    const IcomModelProfile& profile = profileFor(model);
    const auto labels = profile.preampLabels;
    const std::uint64_t limit = profile.preampTwoStageUpperExclusiveHz;
    if (limit != 0 && (frequencyHz == 0 || frequencyHz >= limit)) {
        return labels.first(std::min<std::size_t>(2, labels.size()));
    }
    return labels;
}

std::span<const std::string_view> modeListFor(const IcomModel& model)
{
    return profileFor(model).modes;
}

bool modeIsReceiveOnly(const IcomModel& model, std::string_view neutralMode)
{
    const std::span<const std::string_view> modes = profileFor(model).receiveOnlyModes;
    return std::ranges::find(modes, neutralMode) != modes.end();
}

std::span<const AttenStep> attenStepsFor(const IcomModel& model)
{
    return profileFor(model).attenuatorSteps;
}

std::span<const AttenStep> attenStepsFor(const IcomModel& model, std::uint64_t frequencyHz)
{
    const auto steps = attenStepsFor(model);
    const auto limit = profileFor(model).attenuatorUpperExclusiveHz;
    if (!steps.empty() && limit && (frequencyHz == 0 || frequencyHz >= limit)) {
        return steps.first(1);
    }
    return steps;
}

const FeatureEvidence* IcomModelProfile::evidenceFor(IcomFeature feature) const noexcept
{
    const auto it = std::ranges::find(features, feature, &FeatureEvidence::feature);
    return it == features.end() ? nullptr : &*it;
}

bool IcomModelProfile::supports(IcomFeature feature) const noexcept
{
    if (feature == IcomFeature::Core) {
        return true;
    }
    const FeatureEvidence* evidence = evidenceFor(feature);
    return evidence && evidence->evidence != EvidenceKind::None;
}

const IcomModelProfile& profileFor(const IcomModel& model) noexcept
{
    static const IcomModelProfile kIc705Profile{
        .supportedBringup = true,
        .hasGpsHardware = true,
        .pollCwSquelchAndTxBandwidth = true,
        .speechProcessorLevelMaximum = 10,
        .speechProcessorLabel = "COMP",
        .guideRevision = "IC-705 CI-V Reference Guide 2020",
        .features = kIc705Evidence,
        .modulation = ModulationProfile{116, -1, 117, 118, 119, 0x03, 0x00,
                                        kIc705ModInputs},
        .txBandwidth = TxBandwidthProfile{kTbwLowIc705, kTbwHigh, 19, 20, 21, 22},
        .fmRepeater = FmRepeaterProfile{FmRepeaterDialect::Extended,
                                       kExtendedFmAccessModes,
                                       true, true, true, true, true, true},
        .cwTextKeyer = CwTextKeyerProfile{},
        .gps = GpsProfile{setting::kNtpEnabled, setting::kNtpServer,
                          setting::kGpsTimeCorrect, true},
        .setMenu = SetMenuProfile{359, 131},
        .scope = ScopeCommandProfile{true, true, true, true, false, 4, ScopeEdgeTable::Ic705},
        .meters = MeterCalibrationProfile{
            .calibration = MeterCalibration::Ic705,
            .currentFullScaleAmps = 4.0,
            .scaleForwardPowerToRatedOutput = true,
            .holdIsolatedTxMinimums = true,
        },
        .powerOn = PowerOnProfile{0, kControllerAddress, 1000},
        .remoteStandbyItem = 73,
        .memory = MemoryProfile{MemoryDialect::Ic705, 0, 99, 0, 99, true, "Group"},
        .preampLabels = kHfPreampLabels,
        .preampTwoStageUpperExclusiveHz = 74'800'000,
        .attenuatorSteps = kHfAttenuatorSteps,
        .attenuatorUpperExclusiveHz = 74'800'000,
        .modes = kIc705Modes,
        .receiveOnlyModes = kIc705ReceiveOnlyModes,
        .hasCompositeSquelch = true,
        .needsDelayedRepeaterReadback = true,
    };
    static const IcomModelProfile kIc7110Profile{
        .supportedBringup = true,
        .cwPitchStepHz = 5,
        .hasCwTune = false,
        .guideRevision = "IC-7110 CI-V A7894-4J (November 2026), receive bring-up",
        .features = kIc7110Evidence,
        .bands = kIc7110Bands,
        .cwTextKeyer = CwTextKeyerProfile{},
        .scope = ScopeCommandProfile{true, true, true, true, true, 4, ScopeEdgeTable::Ic705, true},
        .modes = kIc705Modes,
        .receiveOnlyModes = kIc705ReceiveOnlyModes,
        .selectedBandDualwatch = true,
        .networkAfIfItem = 122,
    };
    static const IcomModelProfile kIc9700Profile{
        .supportedBringup = true,
        .speechProcessorLevelMaximum = 100,
        .speechProcessorLabel = "COMP",
        .guideRevision = "IC-9700 CI-V Reference Guide 2019",
        .features = kIc9700Evidence,
        .bands = kIc9700Bands,
        .modulation = ModulationProfile{113, 112, 114, 115, 116, 0x05, 0x00,
                                        kIc9700ModInputs, true},
        .fmRepeater = FmRepeaterProfile{FmRepeaterDialect::Extended,
                                       kExtendedFmAccessModes,
                                       true, true, true, true, true, true,
                                       true},
        .cwTextKeyer = CwTextKeyerProfile{},
        .scope = ScopeCommandProfile{true, true, true, true, false, 4, ScopeEdgeTable::Ic9700, true},
        // A quiet band can produce entire sweeps of zeros. Keep that trace above the plot edge.
        .scopeFloorMarginDb = 5.0,
        .meters = MeterCalibrationProfile{
            .calibration = MeterCalibration::Ic9700,
            .currentFullScaleAmps = 20.0,
            .powerConversion = MeterCalibrationProfile::PowerConversion::RelativePercentOfBandRating,
            .hasPaCurrentTelemetry = true,
        },
        .powerOn = PowerOnProfile{150, 0xE1, 10000},
        .remoteStandbyItem = 146,
        .civRecovery = CivRecoveryProfile{1000, 3},
        .memory = MemoryProfile{MemoryDialect::Ic9700, 1, 3, 1, 99, false, "Band"},
        .networkConfiguration = NetworkConfigurationProfile{139, 140, 141, 144},
        .preampLabels = kIc9700PreampLabels,
        .modes = kIc9700Modes,
        .receiveOnlyModes = kIc9700ReceiveOnlyModes,
    };
    static constexpr std::array<std::string_view, 11> kMk2SquelchModes{
        "USB", "LSB", "CW", "CWU", "CWL", "AM", "DAM", "DIGU", "DIGL", "RTTY", "RTTYR"};
    static const IcomModelProfile kIc7300Mk2Profile{
        .supportedBringup = true,
        .cwPitchStepHz = 5,
        .hasModeIndependentSquelch = true,
        .hasCwTune = false,
        .pollCwSquelchAndTxBandwidth = true,
        .speechProcessorLevelMaximum = 10,
        .speechProcessorLabel = "COMP",
        .guideRevision = "IC-7300MK2 CI-V Reference Guide",
        .features = kIc7300Mk2Evidence,
        .modulation = ModulationProfile{81, 82, 83, 84, 85, 0x05, 0x00,
                                        kIc7300Mk2ModInputs},
        .txBandwidth = TxBandwidthProfile{kTbwLowIc7300Mk2, kTbwHigh,
                                          14, 15, 16, 17},
        .fmRepeater = FmRepeaterProfile{FmRepeaterDialect::Basic,
                                       kToneSquelchFmAccessModes,
                                       false, true, true, false, true, true},
        .cwTextKeyer = CwTextKeyerProfile{},
        .rxAntenna = RxAntennaProfile{true, true},
        .setMenu = SetMenuProfile{267, 89},
        .scope = ScopeCommandProfile{true, true, true, true, true, 4, ScopeEdgeTable::Hf},
        .meters = MeterCalibrationProfile{
            .calibration = MeterCalibration::Ic7300Mk2,
            .currentFullScaleAmps = 25.0,
            .holdIsolatedTxMinimums = true,
        },
        .squelchScale = SquelchScaleProfile{-195.1 + 0.584 * 0.5,
                                           0.584 * 2.55, kMk2SquelchModes},
        .powerOn = PowerOnProfile{0, kControllerAddress, 1000},
        .remoteStandbyItem = 109,
        .memory = MemoryProfile{MemoryDialect::Ic7300Mk2, -1, -1, 1, 99, false,
                                "Group"},
        .networkConfiguration = NetworkConfigurationProfile{102, 103, 104, 107},
        .preampLabels = kHfPreampLabels,
        .attenuatorSteps = kHfAttenuatorSteps,
        .modes = kIc7300Mk2Modes,
        .hasCompositeSquelch = true,
        .useMk2CwSpeedTable = true,
    };
    static const IcomModelProfile kIc7610Profile{
        .supportedBringup = true,
        .guideRevision = "IC-7610 CI-V A7380-7EX-4 (Sep 2025); hardware qualification pending",
        .features = kDualReceiverEvidence,
        .modulation = ModulationProfile{-1, -1, 90, 91, 92, 0x05, 0, kIc7610LanChoice},
        .dualReceiver = DualReceiverProfile{86, {92, 93, 94}},
        .cwTextKeyer = CwTextKeyerProfile{},
        .antennaRouting = AntennaRoutingProfile{2, {-1, -1, -1}, 275},
        .scope = ScopeCommandProfile{true, true, true, true, true, 0, ScopeEdgeTable::Hf60, true},
        .meters = MeterCalibrationProfile{.calibration = MeterCalibration::Ic7610},
        .modes = kDualReceiverModes,
    };
    static const IcomModelProfile kIc7760Profile{
        .supportedBringup = true,
        .guideRevision = "IC-7760 CI-V A7788-8EX-2 (May 2025); hardware qualification pending",
        .features = kDualReceiverEvidence,
        .modulation = ModulationProfile{-1, -1, 128, 129, 130, 0x09, 0, kIc7760LanChoice},
        .dualReceiver = DualReceiverProfile{123, {130, 131, 132}},
        .cwTextKeyer = CwTextKeyerProfile{},
        .antennaRouting = AntennaRoutingProfile{4, {344, 345, 346}, 347},
        .scope = ScopeCommandProfile{true, true, true, true, true, 0, ScopeEdgeTable::Hf60, true},
        .meters = MeterCalibrationProfile{.calibration = MeterCalibration::Ic7760},
        .modes = kDualReceiverModes,
    };
    static const IcomModelProfile kIc785xProfile{
        .supportedBringup = true,
        .cwPitchStepHz = 5,
        .speechProcessorLevelMaximum = 10,
        .speechProcessorLabel = "COMP",
        .guideRevision = "IC-7850/7851 edition 3 and 1.40/1.41 supplements; modern scope profile",
        .features = kIc785xEvidence,
        .modulation = ModulationProfile{61, -1, 62, 63, 64, 0x09, 0, kIc785xModChoices},
        .dualReceiver = DualReceiverProfile{56, {64, 65, 66}, 144.0, -20.0, 20.0, false},
        .txBandwidth = TxBandwidthProfile{kTbwLowIc705, kTbwHigh, 19, 20, 21, 320},
        .fmRepeater = FmRepeaterProfile{FmRepeaterDialect::Basic,
                                        kToneSquelchFmAccessModes,
                                        false, true, true, false, true, true},
        .cwTextKeyer = CwTextKeyerProfile{},
        .antennaRouting = AntennaRoutingProfile{4, {306, 307, 308}, -1, true},
        .setMenu = SetMenuProfile{309, 155},
        .scope = ScopeCommandProfile{true, true, true, true, true, 0, ScopeEdgeTable::Hf60, true},
        .meters = MeterCalibrationProfile{
            .calibration = MeterCalibration::Ic7851,
            .currentFullScaleAmps = 15.0,
            .hasPaCurrentTelemetry = true,
            .voltageFullScaleVolts = 52.0,
        },
        .memory = MemoryProfile{MemoryDialect::Ic7851, -1, -1, 1, 99, false, "Group"},
        .networkConfiguration = NetworkConfigurationProfile{170, 171, 172, 175},
        .preampLabels = kHfPreampLabels,
        .attenuatorSteps = kIc7851AttenuatorSteps,
        .modes = kDualReceiverModes,
        .hasCompositeSquelch = true,
    };
    static const IcomModelProfile kUnprofiled{};
    static const IcomModelProfile kIc7300Profile{
        .guideRevision = "IC-7300 Full Manual A7292-4EX-12",
        .features = kIc7300Evidence,
        .cwTextKeyer = CwTextKeyerProfile{},
    };
    static const IcomModelProfile kIc905Profile{
        .guideRevision = "IC-905 CI-V A7711-9EX-2",
        .features = kIc905Evidence,
        .cwTextKeyer = CwTextKeyerProfile{},
    };

    switch (model.civAddress) {
    case 0xA4:
        return kIc705Profile;
    case 0xBA: {
        static const IcomModelProfile us = [] {
            auto p = kIc7110Profile;
            p.bands = kIc7110UsBands;
            return p;
        }();
        return model.market == "US" ? us : kIc7110Profile;
    }
    case 0xA2:
        return kIc9700Profile;
    case 0xB6:
        return kIc7300Mk2Profile;
    case 0x98:
        return kIc7610Profile;
    case 0xB2:
        return kIc7760Profile;
    case 0x8E:
        return kIc785xProfile;
    case 0x94:
        return kIc7300Profile;
    case 0xAC:
        return kIc905Profile;
    default:
        return kUnprofiled;
    }
}

int preferredRxChannelsForModelHint(std::uint8_t modelId) noexcept
{
    const auto* model = modelForId(modelId);
    return model && profileFor(*model).dualReceiver ? 2 : 1;
}

std::string_view featureName(IcomFeature feature) noexcept
{
    switch (feature) {
    case IcomFeature::Core:               return "core";
    case IcomFeature::Scope:              return "scope";
    case IcomFeature::VfoMode:            return "vfo-mode";
    case IcomFeature::ModulationInput:     return "modulation-input";
    case IcomFeature::TxBandwidth:         return "tx-bandwidth";
    case IcomFeature::CwTextKeyer:         return "cw-text-keyer";
    case IcomFeature::CwKeyerControls:     return "cw-keyer-controls";
    case IcomFeature::RxAntenna:           return "rx-antenna";
    case IcomFeature::AntennaRouting:      return "antenna-routing";
    case IcomFeature::FmRepeaterBasic:     return "fm-repeater-basic";
    case IcomFeature::FmRepeaterExtended:  return "fm-repeater-extended";
    case IcomFeature::FmRepeaterExtendedReadback:
        return "fm-repeater-extended-readback";
    case IcomFeature::FmRepeaterCtcssRx:   return "fm-repeater-ctcss-rx";
    case IcomFeature::TxFrequencyCheck:    return "tx-frequency-check";
    case IcomFeature::DialLock:            return "dial-lock";
    case IcomFeature::CivDataRestart:      return "civ-data-restart";
    case IcomFeature::GpsPosition:         return "gps-position";
    case IcomFeature::GpsTimeConfiguration: return "gps-time-configuration";
    case IcomFeature::MemoryChannels:      return "memory-channels";
    case IcomFeature::AntennaTuner:        return "antenna-tuner";
    case IcomFeature::SelectedBandDualwatch: return "selected-band-dualwatch";
    case IcomFeature::DigitalPredistortion: return "digital-predistortion";
    }
    return "unknown";
}

std::string_view evidenceName(EvidenceKind evidence) noexcept
{
    switch (evidence) {
    case EvidenceKind::None:                         return "none";
    case EvidenceKind::CrossReferenced:              return "cross-referenced";
    case EvidenceKind::OfficialGuide:                return "official-guide";
    case EvidenceKind::LiveHardware:                 return "live-hardware";
    case EvidenceKind::OfficialGuideAndLiveHardware: return "official-guide+live-hardware";
    }
    return "unknown";
}

double s9ReferenceFor(std::uint64_t hz) noexcept
{
    return usesVhfSReference(hz) ? kS9DbmVhf : kS9DbmHf;
}

}
