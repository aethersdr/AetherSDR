#include "gui/WaterfallHistoryBuffer.h"
#include "gui/WaterfallValue.h"

#include <QDebug>

#include <algorithm>
#include <utility>

using AetherSDR::WaterfallHistoryBuffer;

namespace {

int fail(const char* message)
{
    qCritical().noquote() << message;
    return 1;
}

} // namespace

int main()
{
    WaterfallHistoryBuffer history;
    history.configure(8, 600);
    if (!history.isConfigured() || history.size() != QSize(8, 600)) {
        return fail("history configuration was not retained");
    }
    if (history.allocatedBytes() != 0 || history.allocatedChunkCount() != 0) {
        return fail("history allocated pixel rows eagerly");
    }

    quint8* newest = history.writableRow(599);
    if (!newest) {
        return fail("last logical ring slot was not writable");
    }
    for (int x = 0; x < 8; ++x) {
        newest[x] = static_cast<quint8>(x * 10);
    }
    if (history.allocatedChunkCount() != 1
        || history.allocatedBytes() >
            WaterfallHistoryBuffer::kRowsPerChunk * history.width()) {
        return fail("first row allocated more than one bounded chunk");
    }
    if (!history.row(599) || history.row(599)[7] != 70) {
        return fail("written intensity row was not readable");
    }

    quint8* older = history.writableRow(0);
    if (!older || history.allocatedChunkCount() != 2) {
        return fail("a distant ring slot did not allocate its own chunk");
    }
    std::fill(older, older + history.width(), quint8(200));

    if (!history.resizeWidth(4) || history.width() != 4) {
        return fail("width resize failed");
    }
    const quint8* resizedNewest = history.row(599);
    if (!resizedNewest || resizedNewest[0] != 0
        || resizedNewest[1] != 20 || resizedNewest[3] != 60) {
        return fail("width resize did not preserve nearest-neighbor intensity");
    }
    if (!history.row(0) || history.row(0)[3] != 200) {
        return fail("width resize lost a second allocated chunk");
    }

    WaterfallHistoryBuffer copied = history;
    quint8* copiedOldest = copied.writableRow(0);
    if (!copiedOldest) {
        return fail("copied history row was not writable");
    }
    copiedOldest[3] = 17;
    if (!history.row(0) || history.row(0)[3] != 200
        || copied.row(0)[3] != 17) {
        return fail("copy-on-write did not isolate history chunks");
    }

    WaterfallHistoryBuffer moved = std::move(history);
    if (history.isConfigured() || !moved.isConfigured()
        || !moved.row(599) || moved.row(599)[3] != 60) {
        return fail("move did not transfer ownership and clear the source");
    }
    history.configure(4, 600);
    if (!history.isConfigured() || history.allocatedBytes() != 0
        || history.writableRow(0) == nullptr) {
        return fail("moved-from history could not be configured safely");
    }
    history = std::move(moved);
    if (moved.isConfigured() || !history.row(0)
        || history.row(0)[3] != 200) {
        return fail("move assignment did not preserve allocated rows");
    }

    history.discardRows();
    if (!history.isConfigured() || history.allocatedBytes() != 0
        || history.row(599) != nullptr) {
        return fail("discardRows did not release chunks while retaining shape");
    }

    // Rows 590..599 then 0..9 are kept: the ends of the ring stay, and the chunk
    // between them goes.
    history.writableRow(599);
    history.writableRow(300);
    history.writableRow(0)[0] = 5;
    history.releaseExpiredChunks(590, 20);
    if (history.allocatedChunkCount() != 2 || history.row(300) != nullptr
        || !history.row(599) || !history.row(0) || history.row(0)[0] != 5) {
        return fail("releasing expired chunks did not keep exactly the live rows");
    }

    history.configure(4, 600, WaterfallHistoryBuffer::Format::Value16);
    if (history.allocatedBytes() != 0 || history.writableRow(0) != nullptr
        || history.writableValueRow(599) == nullptr) {
        return fail("changing format did not start an empty 16-bit ring");
    }
    quint16* values = history.writableValueRow(599);
    for (int x = 0; x < 4; ++x) {
        values[x] = static_cast<quint16>(1000 * (x + 1));
    }
    if (history.row(599) != nullptr
        || history.allocatedBytes() != (600 - 512) * 4 * 2) {
        return fail("a 16-bit row was not stored as two bytes a sample");
    }
    if (!history.resizeWidth(2) || history.valueRow(599)[0] != 1000
        || history.valueRow(599)[1] != 3000) {
        return fail("width resize did not preserve 16-bit samples");
    }

    history.reset();
    if (history.isConfigured() || history.writableRow(0) != nullptr) {
        return fail("reset did not clear the logical history shape");
    }

    // Scrollback switches (#8077) convert the kept rows of every stream, parked
    // ones too, at the same slots: rows 595..599 and 0..4 of a 600-row ring.
    namespace WV = AetherSDR::WaterfallValue;
    WaterfallHistoryBuffer levels;
    levels.configure(3, 600, WaterfallHistoryBuffer::Format::Level8);
    for (const int row : {595, 599, 0, 4, 300}) {
        quint8* r = levels.writableRow(row);
        r[0] = 0;
        r[1] = 128;
        r[2] = static_cast<quint8>(row % 256);
    }
    int windowCalls = 0;
    const auto window = [&windowCalls](int) {
        ++windowCalls;
        return WV::CodeWindow{};
    };
    const WaterfallHistoryBuffer values16 = WV::convertedHistory(
        levels, WaterfallHistoryBuffer::Format::Value16, 595, 10, window);
    if (values16.format() != WaterfallHistoryBuffer::Format::Value16
        || values16.size() != levels.size() || windowCalls != 0) {
        return fail("level rows did not become a 16-bit ring of the same shape");
    }
    for (const int row : {595, 599, 0, 4}) {
        const quint16* v = values16.valueRow(row);
        if (!v || v[0] != WV::kNoData || v[1] != WV::encodeLevel(128)
            || v[2] != WV::encodeLevel(static_cast<quint8>(row % 256))) {
            return fail("a kept level row did not become its codes at the same slot");
        }
    }
    const quint16* outside = values16.valueRow(10);   // shares a chunk with 0..4
    if (values16.valueRow(300) != nullptr
        || (outside && outside[2] != WV::kNoData)) {
        return fail("a row outside the kept rows was converted");
    }

    const WaterfallHistoryBuffer back = WV::convertedHistory(
        values16, WaterfallHistoryBuffer::Format::Level8, 595, 10, window);
    if (windowCalls != 10 || back.format() != WaterfallHistoryBuffer::Format::Level8) {
        return fail("16-bit rows were not reduced with each row's window");
    }
    for (const int row : {595, 599, 0, 4}) {
        const quint8* l = back.row(row);
        if (!l || l[0] != 0 || l[1] != 128
            || l[2] != static_cast<quint8>(row % 256)) {
            return fail("level -> code -> level did not return the same level");
        }
    }
    const WaterfallHistoryBuffer same = WV::convertedHistory(
        levels, WaterfallHistoryBuffer::Format::Level8, 595, 10, window);
    if (!same.row(300) || same.row(300)[2] != 300 % 256) {
        return fail("a ring already in the target format was not kept whole");
    }
    return 0;
}
