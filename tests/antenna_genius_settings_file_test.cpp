// The 4O3A utility's settings file, read and written without a device or socket.
#include "models/AntennaGeniusSettingsFile.h"

#include <QByteArray>
#include <QFile>
#include <QMap>
#include <QString>

#include <cstdio>

using File = AetherSDR::AntennaGeniusSettingsFile;

namespace {
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    ++failures; } } while (false)

const File::Records kDevice{
    {"antenna 1", {{"name", "Hex_beam"}, {"tx", "0FFE"}, {"rx", "0FFF"}, {"inband", "0000"}, {"hotkey", "0"}}},
    {"antenna 2", {{"name", QString::fromUtf8("A_b_é\"\\")}, {"tx", "1000"}, {"rx", "2000"},
                   {"inband", "4000"}, {"hotkey", "60031"}}},
    {"band 0", {{"name", "None"}, {"freq_start", "0.000000"}, {"freq_stop", "0.000000"}}},
    {"band 1", {{"name", "160m"}, {"freq_start", "1.600000"}, {"freq_stop", "2.200000"}}},
    {"band 15", {{"name", "Test_band"}, {"freq_start", "70.123456"}, {"freq_stop", "70.234567"}}},
    {"group 1", {{"in_use", "1"}, {"name", "Grp_A"}, {"mode", "ANT"}, {"antenna", "2"}, {"allow_none", "1"}}},
    {"group 2", {{"in_use", "1"}, {"name", "Grp_B"}, {"mode", "BAND"}, {"bands", "6000"}, {"allow_none", "0"}}},
    {"output 1", {{"in_use", "1"}, {"group", "1"}, {"name", "Out_A"}, {"mask", "00"}, {"state", "01"},
                  {"hotkey", "0"}, {"trx", "0"}}},
    {"output 2", {{"in_use", "1"}, {"group", "1"}, {"name", "Out_B"}, {"mask", "00"},
                  {"state", "800000010002"}, {"hotkey", "60032"}, {"trx", "1"}}},
    {"output 3", {{"in_use", "1"}, {"group", "2"}, {"name", "Out_C"}, {"mask", "00"}, {"state", "04"},
                  {"hotkey", "0"}, {"trx", "0"}}},
    {"conf", {{"name", "SECRETNAME"}, {"inband_port", "2"}}},
    {"network", {{"address", "192.0.2.77"}, {"auth", "SECRETCODE"}}}};

// Field order, number style and escaping as utility 4.1.19 writes them.
const QByteArray kFile =
    "{\"Antennas\":["
    "{\"Index\":1,\"Name\":\"Hex beam\",\"TX\":4094,\"RX\":4095,\"Inband\":0,\"Hotkey\":0},"
    "{\"Index\":2,\"Name\":\"A b \xC3\xA9\\\"\\\\\",\"TX\":4096,\"RX\":8192,\"Inband\":16384,\"Hotkey\":393265}],"
    "\"Bands\":[{\"Index\":1,\"Name\":\"160m\",\"FreqStart\":1.600000,\"FreqStop\":2.200000},"
    "{\"Index\":15,\"Name\":\"Test band\",\"FreqStart\":70.123456,\"FreqStop\":70.234567}],"
    "\"OutputGroups\":[{\"Index\":1,\"Name\":\"Grp A\",\"Mode\":1,\"Antenna\":2,\"AntennaItem\":"
    "{\"Index\":2,\"Name\":\"A b \xC3\xA9\\\"\\\\\",\"TX\":4096,\"RX\":8192,\"Inband\":16384,\"Hotkey\":393265},"
    "\"Bands\":0,\"AllowNone\":true,\"Outputs\":["
    "{\"Index\":1,\"Name\":\"Out A\",\"Mask\":[0,0,0,0],\"State\":[1,0,0,0],\"ToggleRX\":false},"
    "{\"Index\":2,\"Name\":\"Out B\",\"Mask\":[0,0,0,0],\"State\":[65538,32768,0,0],\"ToggleRX\":true}]},"
    "{\"Index\":2,\"Name\":\"Grp B\",\"Mode\":0,\"Antenna\":0,\"AntennaItem\":null,\"Bands\":24576,"
    "\"AllowNone\":false,\"Outputs\":["
    "{\"Index\":3,\"Name\":\"Out C\",\"Mask\":[0,0,0,0],\"State\":[4,0,0,0],\"ToggleRX\":false}]}]}";

void testWrite()
{
    QString error;
    int skipped = -1;
    const QByteArray json = File::write(kDevice, &error, &skipped);
    CHECK(error.isEmpty() && skipped == 0);
    CHECK(json == kFile);
    CHECK(!json.contains("SECRET") && !json.contains("192.0.2"));

    File::Records device = kDevice;
    device["output 3"]["group"] = "9";
    CHECK(!File::write(device, &error, &skipped).isEmpty() && skipped == 1);
    device["output 3"]["state"] = "80000000"; // relay 32
    CHECK(File::write(device, &error).isEmpty() && error.contains("relay 32"));
    device = kDevice;
    device["output 1"]["mask"] = "01";
    CHECK(File::write(device, &error).isEmpty() && !error.isEmpty());
    device = kDevice;
    device["antenna 9"] = device["antenna 1"];
    CHECK(File::write(device, &error).isEmpty() && !error.isEmpty());
}

void testRead()
{
    QString error;
    const File::Contents contents = File::read(kFile, kDevice, &error);
    CHECK(error.isEmpty() && contents.hasGroups && !contents.unknownFields);
    CHECK(contents.records.size() == 9);
    CHECK(contents.records["antenna 2"]
          == File::Fields({{"name", QString::fromUtf8("A b é\"\\")}, {"tx", "1000"}, {"rx", "2000"},
                           {"inband", "4000"}}));
    CHECK(contents.records["band 15"].value("freq_start") == "70.123456");
    CHECK(contents.records["group 2"] == File::Fields({{"in_use", "1"}, {"name", "Grp B"},
                                                       {"mode", "BAND"}, {"bands", "6000"},
                                                       {"allow_none", "0"}}));
    CHECK(contents.records["output 2"] == File::Fields({{"in_use", "1"}, {"group", "1"}, {"name", "Out B"},
                                                        {"state", "800000010002"}, {"trx", "1"}}));

    // A blank name the device already has is no change, so it can come back.
    File::Records blank = kDevice;
    blank["antenna 1"]["name"].clear();
    const QByteArray exported = File::write(blank, &error);
    CHECK(File::read(exported, blank, &error).records.size() == 9 && error.isEmpty());

    // A list the file does not have is left alone, not emptied.
    const File::Contents bandsOnly = File::read("{\"Bands\":[],\"Extra\":1}", kDevice, &error);
    CHECK(error.isEmpty() && !bandsOnly.hasGroups && bandsOnly.unknownFields);
}

// Files the utility wrote: read, then written back byte for byte.
void testUtilityFiles()
{
    File::Records device;
    for (int i = 1; i <= 8; ++i) {
        device[QStringLiteral("antenna %1").arg(i)] = {};
    }
    for (int i = 0; i <= 15; ++i) {
        device[QStringLiteral("band %1").arg(i)] = {};
    }
    const QMap<QString, File::Fields> hotkeys{
        {"utility-4.1.19-groups.json", {}},
        {"utility-4.1.19-hotkeys.json", {{"antenna 7", "60031"}, {"antenna 8", "10074"}}}};
    for (auto it = hotkeys.cbegin(); it != hotkeys.cend(); ++it) {
        QFile file(QStringLiteral(AETHER_SOURCE_DIR "/tests/fixtures/antenna_genius/") + it.key());
        CHECK(file.open(QIODevice::ReadOnly));
        const QByteArray json = file.readAll();
        QString error;
        File::Records records = File::read(json, device, &error).records;
        CHECK(error.isEmpty() && records.size() == 28);
        CHECK(records["antenna 4"].value("tx") == "0FFE" && records["antenna 7"].value("inband") == "4000");
        CHECK(records["output 2"].value("state") == "800000010002");
        for (File::Fields& fields : records) {
            fields["name"].replace(' ', '_');
        }
        for (auto key = it->cbegin(); key != it->cend(); ++key) {
            records[key.key()]["hotkey"] = key.value(); // read() leaves these out
        }
        CHECK(File::write(records, &error) == json);
    }
}

void testRejects()
{
    const auto rejects = [](const QByteArray& json) {
        QString error;
        const File::Contents contents = File::read(json, kDevice, &error);
        return !error.isEmpty() && contents.records.isEmpty() && !contents.hasGroups;
    };
    const auto changed = [&rejects](const char* from, const char* to) {
        QByteArray json = kFile;
        const qsizetype at = json.indexOf(from);
        CHECK(at >= 0);
        return rejects(json.replace(at, static_cast<qsizetype>(qstrlen(from)), to));
    };
    for (const char* bad : {"", "{", "[]", "null", "{}", "<xml/>", "{\"Other\":[]}", "{\"Antennas\":{}}",
                            "{\"Antennas\":[1]}", "{\"Bands\":null}", "{\"OutputGroups\":\"\"}"}) {
        CHECK(rejects(bad));
    }
    CHECK(rejects(kFile.left(kFile.size() - 1)));
    // Valid but for its size: padding is legal JSON.
    CHECK(rejects(kFile + QByteArray(File::kMaxBytes + 1 - kFile.size(), ' ')));
    CHECK(rejects(QByteArray(100000, '[')));
    CHECK(rejects("{\"OutputGroups\":[" + QByteArray("{},").repeated(70) + "{}]}"));

    CHECK(changed("\"Index\":2", "\"Index\":1"));       // twice
    CHECK(changed("\"Index\":2", "\"Index\":3"));       // not on this device
    CHECK(changed("\"Index\":2", "\"Index\":\"2\""));
    CHECK(changed("\"Index\":15", "\"Index\":0"));
    CHECK(changed("\"Index\":2", "\"Index\":2.5"));
    CHECK(changed("\"TX\":4094", "\"TX\":65536"));
    CHECK(changed("\"TX\":4094", "\"TX\":-1"));
    CHECK(changed("\"TX\":4094", "\"TX\":1e300"));
    CHECK(changed("\"TX\":4094,", ""));
    CHECK(changed("\"Hotkey\":0", "\"Hotkey\":\"0 tx=FFFF\""));
    CHECK(changed("1.600000", "\"1.6 name=x\""));
    CHECK(changed("1.600000", "3.0"));                  // starts after it stops
    CHECK(changed("70.234567", "1e9"));
    CHECK(changed("\"Mode\":1", "\"Mode\":2"));
    CHECK(changed("\"Antenna\":2", "\"Antenna\":5"));
    CHECK(changed("\"AllowNone\":true", "\"AllowNone\":1"));
    CHECK(changed("\"Outputs\":[", "\"Outputs\":[7,"));
    CHECK(changed("\"Mask\":[0,0,0,0]", "\"Mask\":[1,0,0,0]"));
    CHECK(changed("[1,0,0,0]", "[1,0,0]"));
    CHECK(changed("[1,0,0,0]", "[2147483648,0,0,0]"));
    CHECK(changed("[1,0,0,0]", "[0,65536,0,0]"));
    CHECK(changed("[1,0,0,0]", "[0,0,1,0]"));

    // No name can end its command, start another or add a field.
    for (const char* name : {"a\\r\\nC1|reboot", "a\\nb", "a\\u0000b", "a\\tb", "a|b", "a tx=FFFF",
                             "a\\u2028b", "a\\u202eb", "a\\u0085b", "\\ud800"}) {
        CHECK(changed("Hex beam", name));
        CHECK(changed("160m", name));
        CHECK(changed("Grp A", name));
        CHECK(changed("Out A", name));
    }
    // Apply would refuse a blank name, so the file is refused first.
    for (const char* name : {"", "   "}) {
        CHECK(changed("Hex beam", name));
        CHECK(changed("160m", name));
        CHECK(changed("Grp A", name));
        CHECK(changed("Out A", name));
    }
    CHECK(changed("Hex beam", QByteArray(65, 'a').constData()));
}
}

int main()
{
    testWrite();
    testRead();
    testUtilityFiles();
    testRejects();
    if (failures == 0) {
        std::puts("antenna_genius_settings_file_test: all checks passed");
    }
    return failures == 0 ? 0 : 1;
}
