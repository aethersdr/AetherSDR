#include "core/backends/icom/IcomMemoryCodec.h"
#include "core/backends/icom/IcomModels.h"

#include <algorithm>
#include <cstdio>
#include <vector>

using namespace AetherSDR::icom;

namespace {
int failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void putFrequency(std::vector<std::uint8_t>& record, int offset)
{
    const std::vector<std::uint8_t> frequency = encodeFreq(446'125'000);
    std::copy(frequency.begin(), frequency.end(), record.begin() + offset);
}

void putName(std::vector<std::uint8_t>& record)
{
    const char name[] = "LOCAL REPEATER";
    std::copy(std::begin(name), std::end(name) - 1, record.end() - 16);
}

std::vector<std::uint8_t> ic9700Record(std::size_t size = 67)
{
    std::vector<std::uint8_t> p(size, 0);
    p[0] = 0x02; p[1] = 0x00; p[2] = 0x42; p[3] = 0x00;
    putFrequency(p, 4);
    p[9] = 0x05; p[10] = 0x02; p[11] = 0x01; p[12] = 0x21;
    p[14] = 0x00; p[15] = 0x10; p[16] = 0x00;
    p[17] = 0x00; p[18] = 0x10; p[19] = 0x00;
    p[20] = 0x11; p[21] = 0x00; p[22] = 0x23;
    const auto offset = cmdSetRepeaterOffset(0xA2, 5'000'000);
    std::copy(offset.end() - 4, offset.end() - 1, p.begin() + 24);
    putName(p);
    return p;
}

std::vector<std::uint8_t> ic705Record()
{
    std::vector<std::uint8_t> p(68, 0);
    p[0] = 0x00; p[1] = 0x12; p[2] = 0x00; p[3] = 0x42; p[4] = 0x00;
    putFrequency(p, 5);
    p[10] = 0x05; p[11] = 0x02; p[12] = 0x00; p[13] = 0x12;
    p[15] = 0x00; p[16] = 0x10; p[17] = 0x00;
    p[18] = 0x00; p[19] = 0x10; p[20] = 0x00;
    p[21] = 0x00; p[22] = 0x00; p[23] = 0x23;
    const auto offset = cmdSetRepeaterOffset(0xA4, 600'000);
    std::copy(offset.end() - 4, offset.end() - 1, p.begin() + 25);
    putName(p);
    return p;
}

std::vector<std::uint8_t> capturedIc705Repeater()
{
    // IC-705 1A 00 reply payload for group 00, channel 00, with Split OFF.
    return {
        0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x94, 0x46, 0x01, 0x05, 0x01, 0x00, 0x11, 0x00,
        0x00, 0x14, 0x13, 0x00, 0x14, 0x13, 0x00, 0x00, 0x23, 0x00,
        0x00, 0x60, 0x00, 0x43, 0x51, 0x43, 0x51, 0x43, 0x51, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x00, 0x00, 0x00, 0x21, 0x01, 0x05, 0x01, 0x00, 0x00, 0x00,
        0x00, 0x08, 0x85, 0x00, 0x08, 0x85, 0x00, 0x00, 0x23, 0x00,
        0x00, 0x60, 0x00, 0x43, 0x51, 0x43, 0x51, 0x43, 0x51, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x46, 0x72, 0x65, 0x73, 0x6e, 0x6f, 0x20, 0x41,
        0x52, 0x43, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    };
}

std::vector<std::uint8_t> ic7300Record()
{
    // The IC-7300MK2 guide documents both 4..17 blocks in every record and a
    // separate SPLIT flag in byte 3. Live radio replies are consequently 47
    // bytes even for ordinary non-split memories.
    std::vector<std::uint8_t> p(47, 0);
    p[0] = 0x00; p[1] = 0x42; p[2] = 0x00;
    putFrequency(p, 3);
    p[8] = 0x05; p[9] = 0x02; p[10] = 0x11;
    p[11] = 0x00; p[12] = 0x10; p[13] = 0x00;
    p[14] = 0x00; p[15] = 0x10; p[16] = 0x00;
    putName(p);
    return p;
}

std::vector<std::uint8_t> ic7851Record()
{
    // IC-7851 1A 00 reply payload: 2B channel + 1B select + 14B single VFO block + 10B name = 27B.
    std::vector<std::uint8_t> p(27, 0x20);
    p[0] = 0x00; p[1] = 0x17;
    p[2] = 0x01; // star select 1, non-split
    const std::vector<std::uint8_t> freq = encodeFreq(14'074'000);
    std::copy(freq.begin(), freq.end(), p.begin() + 3);
    p[8] = 0x01; // USB
    p[9] = 0x02; // FIL2
    p[10] = 0x20; // DATA variant D2 (high nibble 2), tone OFF (low nibble 0)
    p[11] = 0x00; p[12] = 0x08; p[13] = 0x85; // 88.5 Hz
    p[14] = 0x00; p[15] = 0x08; p[16] = 0x85; // 88.5 Hz
    const char name[] = "20M FT8   ";
    std::copy(std::begin(name), std::end(name) - 1, p.begin() + 17);
    return p;
}
}  // namespace

int main()
{
    check(cmdReadMemory(0xA2, MemoryDialect::Ic9700, 3, 99)
              == std::vector<std::uint8_t>({0xFE, 0xFE, 0xA2, 0xE0, 0x1A,
                                             0x00, 0x03, 0x00, 0x99, 0xFD}),
          "IC-9700 address is band plus two-byte channel");
    check(cmdReadMemory(0xA4, MemoryDialect::Ic705, 99, 99)
              == std::vector<std::uint8_t>({0xFE, 0xFE, 0xA4, 0xE0, 0x1A,
                                             0x00, 0x00, 0x99, 0x00, 0x99, 0xFD}),
          "IC-705 address is two-byte group plus two-byte channel");
    check(cmdReadMemory(0xB6, MemoryDialect::Ic7300Mk2, -1, 99)
              == std::vector<std::uint8_t>({0xFE, 0xFE, 0xB6, 0xE0, 0x1A,
                                             0x00, 0x00, 0x99, 0xFD}),
          "IC-7300MK2 address is a two-byte channel");

    const auto m9700 = decodeMemory(MemoryDialect::Ic9700, ic9700Record());
    check(m9700 && m9700->group == 2 && m9700->channel == 42
              && m9700->mode == "DFM" && m9700->duplex == 2
              && m9700->toneMode == 1 && m9700->recallable,
          "IC-9700 official memory layout decodes");
    const auto m705 = decodeMemory(MemoryDialect::Ic705, ic705Record());
    check(m705 && m705->group == 12 && m705->channel == 42
              && m705->duplex == 1 && m705->toneMode == 2 && m705->recallable,
          "IC-705 compact grouped memory layout decodes");
    auto fullIc705Record = capturedIc705Repeater();
    const auto repeater = decodeMemory(MemoryDialect::Ic705, fullIc705Record);
    check(repeater && repeater->occupied && repeater->mode == "FM"
              && repeater->duplex == 1 && repeater->offsetHz == 600'000
              && !repeater->split && repeater->recallable,
          "captured 115-byte IC-705 FM repeater memory with Split OFF is recallable");
    fullIc705Record[4] = 0x10;
    const auto splitIc705 = decodeMemory(MemoryDialect::Ic705, fullIc705Record);
    check(splitIc705 && splitIc705->occupied && splitIc705->split && !splitIc705->recallable,
          "IC-705 memory with Split ON remains display-only");
    const auto m7300 = decodeMemory(MemoryDialect::Ic7300Mk2, ic7300Record());
    check(m7300 && m7300->group == -1 && m7300->channel == 42
              && m7300->mode == "DFM" && m7300->toneMode == 1 && m7300->recallable,
          "IC-7300MK2 official compact memory layout decodes");
    auto ic7300SplitRecord = ic7300Record();
    ic7300SplitRecord[2] = 0x10;
    const auto m7300Split = decodeMemory(
        MemoryDialect::Ic7300Mk2, ic7300SplitRecord);
    check(m7300Split && m7300Split->split && !m7300Split->recallable,
          "IC-7300MK2 split memory remains display-only");

    auto cwRecord = ic7300Record();
    cwRecord[8] = 0x07;
    cwRecord[10] = 0x00;
    const auto cw = decodeMemory(MemoryDialect::Ic7300Mk2, cwRecord);
    check(cw && cw->mode == "CWL" && cw->recallable && !cw->split,
          "ordinary 47-byte CW-R memory is recallable on explicit sync");

    for (int toneMode = 0; toneMode <= 3; ++toneMode) {
        auto record = ic9700Record();
        record[12] = static_cast<std::uint8_t>(0x20 | toneMode);
        check(decodeMemory(MemoryDialect::Ic9700, record).has_value(),
              "IC-9700 OFF/TONE/TSQL/DTCS memory tone nibble decodes");
    }
    auto invalidTone = ic9700Record();
    invalidTone[12] = 0x26;
    check(!decodeMemory(MemoryDialect::Ic9700, invalidTone),
          "live 16 5D access values are not accepted in a memory record");

    auto reverseSplit = ic9700Record();
    reverseSplit[12] = 0x31;
    const auto rps = decodeMemory(MemoryDialect::Ic9700, reverseSplit);
    check(rps && !rps->recallable, "IC-9700 RPS remains display-only");
    const auto split = decodeMemory(MemoryDialect::Ic9700, ic9700Record(114));
    check(split && split->split && !split->recallable,
          "split records remain display-only");
    auto dvRecord = ic705Record();
    dvRecord[10] = 0x17; dvRecord[11] = 0x00;
    const auto dv = decodeMemory(MemoryDialect::Ic705, dvRecord);
    check(dv && dv->mode == "DV" && !dv->recallable,
          "DV memory remains visible without pretending it is a neutral demodulator");

    check(memoryIndex(MemoryDialect::Ic9700, 1, 1) == 0
              && memoryIndex(MemoryDialect::Ic9700, 3, 99) == 296
              && memoryIndex(MemoryDialect::Ic705, 99, 99) == 9999
              && memoryIndex(MemoryDialect::Ic7300Mk2, -1, 99) == 98,
          "each model maps its documented address space to stable cache indices");

    const IcomModel* ic705 = modelForId(0xA4);
    const IcomModel* ic7300 = modelForId(0xB6);
    const IcomModel* ic9700 = modelForId(0xA2);
    check(ic705 && profileFor(*ic705).memory
              && profileFor(*ic705).memory->requiresGroupSelection,
          "IC-705 profile requires explicit group selection");
    check(ic7300 && profileFor(*ic7300).memory
              && profileFor(*ic7300).memory->dialect == MemoryDialect::Ic7300Mk2,
          "IC-7300MK2 owns its memory dialect");
    check(ic9700 && profileFor(*ic9700).memory
              && profileFor(*ic9700).memory->dialect == MemoryDialect::Ic9700,
          "IC-9700 owns its memory dialect");

    const auto recall = buildExtendedMemoryRecallFrames(
        0xA2, CivMode::Fm, false, 2, RepeaterOffsetDirection::Up,
        600'000, 0x09, 100.0, 100.0, 23, false, false);
    check(recall && recall->size() == 6
              && (*recall)[0] == cmdSetVfoMode(0xA2, CivMode::Fm, false, 2)
              && (*recall)[1] == cmdSetRepeaterOffsetDirection(0xA2, RepeaterOffsetDirection::Up)
              && (*recall)[2] == cmdSetRepeaterOffset(0xA2, 600'000)
              && (*recall)[3] == cmdSetRepeaterToneRegister(0xA2, repeaterTone::kTxCtcss, 1000)
              && (*recall)[4] == cmdSetRepeaterToneRegister(0xA2, repeaterTone::kRxCtcss, 1000)
              && (*recall)[5] == cmdSetFunction(0xA2, repeaterAccess::kFunction, 0x09),
          "extended CTCSS TX/RX recall orders 26 00 -> 0F -> 0D -> 1B 00/01 -> 16 5D and skips unused DTCS");

    const auto recallNoMode = buildExtendedMemoryRecallFrames(
        0xA4, CivMode::Fm, false, 1, RepeaterOffsetDirection::Simplex,
        0, 0x00, 0.0, 0.0, 0, false, false, false);
    check(recallNoMode && recallNoMode->size() == 2
              && (*recallNoMode)[0]
                  == cmdSetRepeaterOffsetDirection(0xA4, RepeaterOffsetDirection::Simplex)
              && (*recallNoMode)[1] == cmdSetFunction(0xA4, repeaterAccess::kFunction, 0x00),
          "simplex tone-off recall with includeMode=false skips 26 00, 0D, and all 1B writes");

    const auto recallTxOnly = buildExtendedMemoryRecallFrames(
        0xA4, CivMode::Fm, false, 1, RepeaterOffsetDirection::Down,
        600'000, 0x01, 141.3, 0.0, 23, false, false);
    check(recallTxOnly && recallTxOnly->size() == 5
              && (*recallTxOnly)[1]
                  == cmdSetRepeaterOffsetDirection(0xA4, RepeaterOffsetDirection::Down)
              && (*recallTxOnly)[2] == cmdSetRepeaterOffset(0xA4, 600'000)
              && (*recallTxOnly)[3]
                  == cmdSetRepeaterToneRegister(0xA4, repeaterTone::kTxCtcss, 1413)
              && (*recallTxOnly)[4] == cmdSetFunction(0xA4, repeaterAccess::kFunction, 0x01),
          "TONE-only recall writes 1B 00 and omits 1B 01/1B 02");

    const auto recallZeroTone = buildExtendedMemoryRecallFrames(
        0xA4, CivMode::Fm, false, 1, RepeaterOffsetDirection::Down,
        600'000, 0x01, 0.0, 0.0, 23, false, false);
    check(!recallZeroTone, "a missing required tone must not enable a stale register");
    check(!buildExtendedMemoryRecallFrames(
              0xA4, CivMode::Fm, false, 1, RepeaterOffsetDirection::Down,
              0, 0x09, 141.3, 0.0, 23, false, false),
          "two-tone recall refuses a missing receive tone");
    for (const auto direction : {RepeaterOffsetDirection::Down, RepeaterOffsetDirection::Up}) {
        const auto clearOffset = buildExtendedMemoryRecallFrames(
            0xA4, CivMode::Fm, false, 1, direction, 0, 0, 0.0, 0.0, 23, false, false);
        check(clearOffset && clearOffset->size() == 4
                  && (*clearOffset)[1] == cmdSetRepeaterOffsetDirection(0xA4, direction)
                  && (*clearOffset)[2] == cmdSetRepeaterOffset(0xA4, 0),
              "duplex recall explicitly clears the previous channel's offset");
    }

    const auto recallDtcsSimplex = buildExtendedMemoryRecallFrames(
        0xA4, CivMode::Fm, false, 1, RepeaterOffsetDirection::Simplex,
        600'000, 0x03, 0.0, 0.0, 23, true, false);
    check(recallDtcsSimplex && recallDtcsSimplex->size() == 4
              && (*recallDtcsSimplex)[1]
                  == cmdSetRepeaterOffsetDirection(0xA4, RepeaterOffsetDirection::Simplex)
              && (*recallDtcsSimplex)[2]
                  == cmdSetRepeaterToneRegister(0xA4, repeaterTone::kDtcs, 23, true, false)
              && (*recallDtcsSimplex)[3] == cmdSetFunction(0xA4, repeaterAccess::kFunction, 0x03),
          "simplex DTCS recall omits 0D and emits 1B 02 before 16 5D");

    const auto recallMixed = buildExtendedMemoryRecallFrames(
        0xA4, CivMode::Fm, false, 1, RepeaterOffsetDirection::Up,
        5'000'000, 0x07, 100.0, 0.0, 23, false, true);
    check(recallMixed && recallMixed->size() == 6
              && (*recallMixed)[3]
                  == cmdSetRepeaterToneRegister(0xA4, repeaterTone::kTxCtcss, 1000)
              && (*recallMixed)[4]
                  == cmdSetRepeaterToneRegister(0xA4, repeaterTone::kDtcs, 23, false, true)
              && (*recallMixed)[5] == cmdSetFunction(0xA4, repeaterAccess::kFunction, 0x07),
          "mixed CTCSS TX / DTCS RX recall emits 1B 00 and 1B 02 before 16 5D");

    // IC-7851 single-VFO 1A 00 memory decode.
    check(cmdReadMemory(0x8E, MemoryDialect::Ic7851, -1, 17)
              == std::vector<std::uint8_t>({0xFE, 0xFE, 0x8E, 0xE0, 0x1A,
                                            0x00, 0x00, 0x17, 0xFD}),
          "IC-7851 memory read address is two-byte BCD channel");
    check(memoryIndex(MemoryDialect::Ic7851, -1, 1) == 0
              && memoryIndex(MemoryDialect::Ic7851, -1, 99) == 98,
          "IC-7851 channel index maps 1..99 to 0..98");

    const auto blank7851 = decodeMemory(
        MemoryDialect::Ic7851, std::vector<std::uint8_t>{0x00, 0x17, 0xFF});
    check(blank7851 && !blank7851->occupied && blank7851->channel == 17,
          "IC-7851 blank memory decodes as unoccupied");

    const auto m7851 = decodeMemory(MemoryDialect::Ic7851, ic7851Record());
    check(m7851 && m7851->occupied && m7851->group == -1 && m7851->channel == 17
              && m7851->frequencyHz == 14'074'000ULL && m7851->mode == "DIGU"
              && m7851->filter == 2 && m7851->dataMode == 2 && !m7851->split
              && m7851->recallable && m7851->name == "20M FT8",
          "IC-7851 27-byte single-VFO memory (14B VFO + 10B name + D2 variant) decodes");

    auto trimmed7851 = ic7851Record();
    trimmed7851.resize(24);
    const auto m7851Trimmed = decodeMemory(MemoryDialect::Ic7851, trimmed7851);
    check(m7851Trimmed && m7851Trimmed->occupied && m7851Trimmed->name == "20M FT8",
          "IC-7851 memory with trimmed trailing name spaces decodes cleanly");

    auto psk7851 = ic7851Record();
    psk7851[8] = 0x12;
    psk7851[10] = 0x00;
    const auto m7851Psk = decodeMemory(MemoryDialect::Ic7851, psk7851);
    check(m7851Psk && m7851Psk->occupied && m7851Psk->mode == "PSK" && !m7851Psk->recallable,
          "IC-7851 PSK memory decodes as visible display-only");

    auto badData7851 = ic7851Record();
    badData7851[10] = 0x40;
    check(!decodeMemory(MemoryDialect::Ic7851, badData7851),
          "IC-7851 rejects DATA variant above D3");

    auto oversized7851 = ic7851Record();
    oversized7851.push_back(0x20);
    check(!decodeMemory(MemoryDialect::Ic7851, oversized7851),
          "IC-7851 rejects payload longer than 27 bytes");

    if (failures == 0) {
        std::printf("icom_memory_test: all checks passed\n");
        return 0;
    }
    return 1;
}
