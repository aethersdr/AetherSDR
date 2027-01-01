// AetherForecast: who hears the operator's signal, kept, forecast and shown by
// the radio itself. What it does and its web API are in README.md.
//
// On the radio's API it only subscribes and asks for `info`: api_send() has two
// callers, and nothing here can key the radio.
#include "forecast.h"
#include "history.h"
#include "solar.h"

#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timex.h>
#include <thread>
#include <unordered_set>
#include <unistd.h>
#include <vector>

#define AGENT_VERSION "0.2.2"

extern const char kPage[];
extern const std::size_t kPageSize;
extern const unsigned char kWeights[];
extern const std::size_t kWeightsSize;  // 0: this build has no forecast
extern const char kWeightsId[];

namespace {

using std::string;
using std::string_view;

constexpr int kPort = 48998;  // 48994 to 48997 are the other agents and the tailnet shim
constexpr std::size_t kMaxBody = 4096;
constexpr std::size_t kMaxImport = 48 * 1024 * 1024;
constexpr int kMaxCallers = 12;

void logf_(const char *fmt, ...)
{
    char ts[16], text[400];
    time_t now = time(nullptr);
    struct tm tm;
    strftime(ts, sizeof ts, "%H:%M:%S", gmtime_r(&now, &tm));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    fprintf(stderr, "aether-forecast %s %s\n", ts, text);
}

// For anything measured rather than a time of day: a radio boots with its clock
// hours off and NTP then steps it.
double mono()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return double(t.tv_sec) + double(t.tv_nsec) / 1e9;
}

bool clock_synced()
{
    struct timex tx {};
    int state = adjtimex(&tx);
    return state >= 0 && state != TIME_ERROR && !(tx.status & STA_UNSYNC);
}

std::atomic<bool> g_stop{false};

string upper(string s)
{
    for (char &c : s) c = char(toupper((unsigned char)c));
    return s;
}

// ---------------------------------------------------------------- JSON

string quoted(string_view s)
{
    string out = "\"";
    for (unsigned char c : s) {
        if (c < 32 || c > 126) continue;
        if (c == '"' || c == '\\') out += '\\';
        out += char(c);
    }
    return out + '"';
}

const char *truth(bool b) { return b ? "true" : "false"; }

// One flat JSON object: names to values, strings without their quotes and marked
// with a leading '"'. Nested values are skipped if `lenient`, else an error.
bool parse_flat(string_view s, std::map<string, string> &out, bool lenient)
{
    std::size_t i = 0;
    auto space = [&] { while (i < s.size() && strchr(" \t\r\n", s[i]) && s[i]) i++; };
    auto text = [&](string &v) {
        if (i >= s.size() || s[i] != '"') return false;
        for (i++; i < s.size() && s[i] != '"'; i++) {
            char c = s[i];
            if (c == '\\') {
                if (++i >= s.size()) return false;
                c = s[i];
                if (c == 'u') {
                    if (i + 4 >= s.size()) return false;
                    c = '?';
                    i += 4;
                } else if (!strchr("\"\\/", c)) {
                    c = '?';
                }
            }
            v += c;
        }
        return i < s.size() && s[i++] == '"';
    };
    space();
    if (i >= s.size() || s[i++] != '{') return false;
    space();
    if (i < s.size() && s[i] == '}') return true;
    for (;;) {
        string name, value;
        space();
        if (!text(name)) return false;
        space();
        if (i >= s.size() || s[i++] != ':') return false;
        space();
        if (i < s.size() && s[i] == '"') {
            value = "\"";
            if (!text(value)) return false;
        } else if (i < s.size() && (s[i] == '{' || s[i] == '[')) {
            if (!lenient) return false;
            int depth = 0;
            do {
                if (s[i] == '"') {
                    string skipped;
                    if (!text(skipped)) return false;
                    continue;
                }
                depth += s[i] == '{' || s[i] == '[' ? 1 : s[i] == '}' || s[i] == ']' ? -1 : 0;
                i++;
            } while (depth && i < s.size());
            if (depth) return false;
        } else {
            while (i < s.size() && !strchr(",} \t\r\n", s[i])) value += s[i++];
            if (value.empty()) return false;
        }
        out[name] = value;
        space();
        if (i >= s.size()) return false;
        if (s[i] == '}') break;
        if (s[i++] != ',') return false;
    }
    i++;
    space();
    return i == s.size();
}

// ---------------------------------------------------------------- state

struct Config {
    string callsign, grid;  // empty: the radio's own
    int power_dbm = 47;     // 50 W
    bool collect = false;
};

struct Slice {
    bool tx = false;
    unsigned client = 0;
    double hz = 0;
    string mode;
};

struct State {
    std::mutex mu;
    Config cfg;
    string token;
    string dir;
    bool dir_is_ram = false;
    History history{""};
    bool loaded = false;  // the history; nothing is added to it before
    std::atomic<int> generation{0};  // of the callsign and `collect`

    string radio_call, gps_grid;
    bool radio_up = false;
    bool transmitting = false, tuning = false;
    unsigned tx_client = 0;
    std::map<int, Slice> slices;

    bool feed_up = false;
    long long feed_since = 0, feed_reports = 0;
    double started = 0;

    // A new one replaces the last only when it is ready.
    std::shared_ptr<const forecast::Forecast> forecast;
    string forecast_state = "none", forecast_problem;
    double forecast_seconds = 0;
    long long forecast_id = 0;  // another one for every forecast, across restarts too
    std::size_t forecast_reports = 0, forecast_stations = 0;  // it was made from
    int history_edits = 0;  // restored or deleted
    std::map<std::pair<int, long long>, string> maps;  // answers of `forecast`
} S;

SolarClient g_solar;
std::mutex g_compute;  // one answer is calculated at a time: the radio needs its processor

string call_locked() { return upper(S.cfg.callsign.empty() ? S.radio_call : S.cfg.callsign); }
string grid_locked() { return S.cfg.grid.empty() ? S.gps_grid : S.cfg.grid; }

bool valid_call(const string &s)
{
    if (s.empty()) return true;
    if (s.size() < 3 || s.size() > 15 || s.front() == '/' || s.back() == '/') return false;
    bool letter = false, digit = false;
    for (char c : s) {
        letter |= isalpha((unsigned char)c) != 0;
        digit |= isdigit((unsigned char)c) != 0;
        if (!isalnum((unsigned char)c) && c != '/') return false;
    }
    return letter && digit;
}

bool valid_grid(const string &s)
{
    if (s.empty()) return true;
    if (s.size() != 4 && s.size() != 6) return false;
    string g = upper(s);
    return g[0] >= 'A' && g[0] <= 'R' && g[1] >= 'A' && g[1] <= 'R' && isdigit((unsigned char)g[2])
        && isdigit((unsigned char)g[3])
        && (g.size() == 4 || (g[4] >= 'A' && g[4] <= 'X' && g[5] >= 'A' && g[5] <= 'X'));
}

// What is wrong, or nullptr.
const char *config_parse(string_view text, Config &c)
{
    std::map<string, string> v;
    if (!parse_flat(text, v, false)) return "not a JSON object of settings";
    for (const auto &[name, value] : v) {
        bool str = value[0] == '"';
        string s = str ? value.substr(1) : value;
        if (name == "callsign") {
            if (!str || !valid_call(s)) return "invalid callsign";
            c.callsign = upper(s);
        } else if (name == "grid") {
            if (!str || !valid_grid(s)) return "invalid grid";
            c.grid = s;
        } else if (name == "power_dbm") {
            char *end;
            long p = strtol(s.c_str(), &end, 10);
            if (str || *end || p < 0 || p > 60) return "power_dbm must be 0 to 60";
            c.power_dbm = int(p);
        } else if (name == "collect") {
            if (str || (s != "true" && s != "false")) return "collect must be true or false";
            c.collect = s == "true";
        } else {
            return "unknown setting";
        }
    }
    return nullptr;
}

string config_json(const Config &c)
{
    return "{\"callsign\":" + quoted(c.callsign) + ",\"grid\":" + quoted(c.grid) + ",\"power_dbm\":"
        + std::to_string(c.power_dbm) + ",\"collect\":" + truth(c.collect) + "}";
}

// The token on the first line, the settings on the second.
bool save_config(const Config &c, const string &token)
{
    string path = S.dir + "/config", tmp = path + ".tmp", text = token + "\n" + config_json(c) + "\n";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, text.data(), text.size()) == ssize_t(text.size()) && fsync(fd) == 0;
    close(fd);
    if (!ok || rename(tmp.c_str(), path.c_str())) {
        unlink(tmp.c_str());
        return false;
    }
    int dir = open(S.dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        fsync(dir);
        close(dir);
    }
    return true;
}

void load_config()
{
    FILE *f = fopen((S.dir + "/config").c_str(), "re");
    if (!f) return;
    char token[64] = "", text[1024] = "";
    if (fgets(token, sizeof token, f) && fgets(text, sizeof text, f)) {
        S.token.assign(token, strcspn(token, "\n"));
        Config c;
        if (!config_parse(text, c)) S.cfg = c;
    }
    fclose(f);
}

// Beside the program, in the container's writable layer: it survives a reboot
// and goes when the container is removed. RAM if that cannot be written.
void pick_dir(const string &self_dir)
{
    for (const string &dir : {self_dir + "/aether-forecast-state", string("/dev/shm/aether-forecast-state")}) {
        mkdir(dir.c_str(), 0700);
        string probe = dir + "/.w";
        int fd = open(probe.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
            close(fd);
            unlink(probe.c_str());
            S.dir = dir;
            return;
        }
        S.dir_is_ram = true;
    }
}

// ------------------------------------------------- what the radio is doing

struct TxNow {
    int band = 0;  // 0 if not known
    string mode;
};

TxNow tx_now_locked()
{
    const Slice *found = nullptr;
    int candidates = 0;
    for (const auto &[index, s] : S.slices) {
        if (!s.tx) continue;
        if (S.tx_client && s.client == S.tx_client) {
            found = &s;
            candidates = 1;
            break;
        }
        found = &s;
        candidates++;
    }
    if (candidates != 1) return {};
    return {band_of(found->hz), found->mode};
}

// Notes the current minute for everything that is up now.
void note_minute_locked()
{
    string call = call_locked();
    if (!S.loaded || !S.cfg.collect || call.empty() || !clock_synced()) return;
    long long now = time(nullptr);
    long long hour = now / 3600;
    std::uint64_t minute = std::uint64_t{1} << (now % 3600 / 60);
    if (S.feed_up) S.history.add(CoverageKey{hour, FeedConnected, 0, call, ""}, minute, now);
    if (S.radio_up) S.history.add(CoverageKey{hour, RadioWatched, 0, call, ""}, minute, now);
    // A tuning carrier has no message that anyone could report.
    if (S.radio_up && S.transmitting && !S.tuning) {
        TxNow tx = tx_now_locked();
        S.history.add(CoverageKey{hour, Transmitted, tx.band, call, tx.mode}, minute, now);
    }
}

bool field(string_view s, string_view key, string &out)
{
    for (std::size_t at = 0; (at = s.find(key, at)) != string_view::npos; at += key.size()) {
        if (at && s[at - 1] != ' ' && s[at - 1] != ',' && s[at - 1] != '#') continue;
        s.remove_prefix(at + key.size());
        bool quote = !s.empty() && s[0] == '"';
        if (quote) s.remove_prefix(1);
        out = s.substr(0, s.find_first_of(quote ? "\"" : " ,#"));
        return true;
    }
    return false;
}

bool api_send(int fd, int seq, const char *command)
{
    string line = "C" + std::to_string(seq) + "|" + command + "\n";
    return write(fd, line.data(), line.size()) == ssize_t(line.size());
}

void radio_line(string_view l)
{
    std::size_t bar = l.find('|');
    if (l.empty() || bar == string_view::npos) return;
    string v;
    std::lock_guard lock(S.mu);
    if (l[0] == 'R') {
        // Only `info` answers with a callsign.
        if (field(l, "callsign=", v) && valid_call(v) && upper(v) != S.radio_call) {
            S.radio_call = upper(v);
            if (S.cfg.callsign.empty()) S.feed_reports = 0;
            S.generation++;
        }
        return;
    }
    if (l[0] != 'S') return;
    string_view body = l.substr(bar + 1);
    if (body.starts_with("gps ")) {
        if (field(body, "grid=", v) && valid_grid(v) && !v.empty()) S.gps_grid = v;
    } else if (body.starts_with("interlock ") && !body.starts_with("interlock band")) {
        // Fields that did not change are left out.
        if (field(body, "tx_client_handle=", v)) S.tx_client = unsigned(strtoul(v.c_str(), nullptr, 16));
        if (field(body, "state=", v)) {
            bool on = v == "TRANSMITTING";
            if (S.transmitting && !on) note_minute_locked();  // the last minute of the one that ends
            S.transmitting = on;
            if (on) note_minute_locked();
        }
    } else if (body.starts_with("transmit ") && !body.starts_with("transmit band")) {
        if (field(body, "tune=", v)) S.tuning = v == "1";
    } else if (body.starts_with("slice ")) {
        int index = atoi(string(body.substr(6, 3)).c_str());
        if (field(body, "in_use=", v) && v == "0") {
            S.slices.erase(index);
            return;
        }
        Slice &s = S.slices[index];
        if (field(body, "tx=", v)) s.tx = v == "1";
        if (field(body, "client_handle=", v)) s.client = unsigned(strtoul(v.c_str(), nullptr, 16));
        if (field(body, "RF_frequency=", v)) s.hz = atof(v.c_str()) * 1e6;
        if (field(body, "mode=", v)) s.mode = v;
    }
}

int connect_to(const char *host, int port, int timeout_ms)
{
    struct addrinfo hints {}, *list = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, std::to_string(port).c_str(), &hints, &list)) return -1;
    int found = -1;
    for (struct addrinfo *a = list; a && found < 0; a = a->ai_next) {
        int fd = socket(a->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) continue;
        int err = connect(fd, a->ai_addr, a->ai_addrlen) ? errno : 0;
        if (err == EINPROGRESS) {
            struct pollfd p = {fd, POLLOUT, 0};
            socklen_t n = sizeof err;
            if (poll(&p, 1, timeout_ms) != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n)) err = ETIMEDOUT;
        }
        if (err) {
            close(fd);
            continue;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
        struct timeval tv = {10, 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        found = fd;
    }
    freeaddrinfo(list);
    return found;
}

void nap(double seconds)
{
    for (double end = mono() + seconds; mono() < end && !g_stop;) usleep(200'000);
}

void radio_thread(string address)
{
    bool said = false;
    while (!g_stop) {
        int fd = connect_to(address.c_str(), 4992, 5000);
        if (fd < 0) {
            // The container starts before the radio listens.
            if (!said) logf_("waiting for the radio at %s", address.c_str());
            said = true;
            nap(5);
            continue;
        }
        logf_("connected to the radio");
        said = false;
        int seq = 0;
        bool ok = true;
        for (const char *c : {"info", "sub tx all", "sub slice all", "sub gps all"}) ok = ok && api_send(fd, ++seq, c);
        {
            std::lock_guard lock(S.mu);
            S.radio_up = ok;
        }
        string in;
        double heard = mono(), asked = mono();
        while (ok && !g_stop) {
            struct pollfd p = {fd, POLLIN, 0};
            if (poll(&p, 1, 1000) > 0) {
                char buf[16384];
                ssize_t n = read(fd, buf, sizeof buf);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                heard = mono();
                in.append(buf, std::size_t(n));
                std::size_t from = 0;
                for (std::size_t nl; (nl = in.find('\n', from)) != string::npos; from = nl + 1) {
                    string_view line(in.data() + from, nl - from);
                    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                    radio_line(line);
                }
                in.erase(0, from);
                if (in.size() > 256 * 1024) in.clear();
            }
            // Also notices a changed callsign and a dead connection.
            if (mono() - asked > 60) {
                asked = mono();
                ok = api_send(fd, ++seq, "info");
            }
            if (mono() - heard > 150) break;
        }
        close(fd);
        {
            std::lock_guard lock(S.mu);
            if (S.transmitting) note_minute_locked();
            S.radio_up = S.transmitting = S.tuning = false;
            S.slices.clear();
            S.tx_client = 0;
        }
        if (g_stop) return;
        logf_("the radio closed the connection");
        nap(5);
    }
}

// ------------------------------------------- PSK Reporter's live feed (MQTT)

string mqtt_text(string_view s)
{
    string out{char(s.size() >> 8), char(s.size() & 255)};
    out += s;
    return out;
}

string mqtt_packet(int type, const string &body)
{
    string out(1, char(type));
    std::size_t n = body.size();
    do {
        out += char((n & 127) | (n > 127 ? 128 : 0));
        n >>= 7;
    } while (n);
    return out + body;
}

void feed_message(string_view payload, const string &call)
{
    std::map<string, string> v;
    if (!parse_flat(payload, v, true)) return;
    auto text = [&](const char *name) {
        auto it = v.find(name);
        return it != v.end() && it->second[0] == '"' ? it->second.substr(1) : string();
    };
    auto num = [&](const char *name, double missing) {
        auto it = v.find(name);
        if (it == v.end() || it->second.empty() || it->second[0] == '"') return missing;
        char *end;
        double d = strtod(it->second.c_str(), &end);
        return *end || !std::isfinite(d) ? missing : d;
    };
    if (upper(text("sc")) != call) return;
    double t = num("t", 0), snr = num("rp", -999);
    if (t < 1 || t > 1e11) return;
    long long at = (long long)t, now = time(nullptr);
    ReportKey k{at / 3600, band_of(num("f", 0)), call, text("rc"), text("md")};
    ReportValue r{text("rl"), std::uint64_t{1} << (at % 3600 / 60), {}};
    if (snr >= -60 && snr <= 100) r.snr = int(snr);
    std::lock_guard lock(S.mu);
    if (!S.cfg.collect || call_locked() != call) return;
    if (S.history.add(k, r, now)) {
        S.feed_reports++;
    }
}

// One connection, until it ends or the callsign or `collect` changes. True if
// it was ever up.
bool feed_session(const char *host, int port, const string &call, int generation)
{
    int fd = connect_to(host, port, 10000);
    if (fd < 0) return false;
    unsigned id = 0;
    if (getentropy(&id, sizeof id)) id = unsigned(getpid());
    char client[24];
    snprintf(client, sizeof client, "af-%08x", id);
    // The feed writes the slash of a call as a dot in its topics.
    string level = call;
    for (char &c : level) if (c == '/') c = '.';
    string hello = mqtt_text("MQTT") + string("\x04\x02\x00\x3c", 4) + mqtt_text(client);
    string topic = string("\x00\x01", 2) + mqtt_text("pskr/filter/v2/+/+/" + level + "/#") + string(1, '\0');
    string out = mqtt_packet(0x10, hello);
    bool up = false, ok = write(fd, out.data(), out.size()) == ssize_t(out.size());
    string in;
    double heard = mono(), pinged = mono();
    while (ok && !g_stop && S.generation == generation) {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 1000) > 0) {
            char buf[16384];
            ssize_t n = read(fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            heard = mono();
            in.append(buf, std::size_t(n));
        }
        std::size_t used = 0;
        for (;;) {
            std::size_t at = used + 1, len = 0;
            int shift = 0;
            bool whole = false;
            while (at < in.size() && shift < 28) {
                unsigned char c = (unsigned char)in[at++];
                len |= std::size_t(c & 127) << shift;
                shift += 7;
                if (!(c & 128)) { whole = true; break; }
            }
            if (!whole) {
                ok = shift < 28;
                break;
            }
            if (len > 256 * 1024) { ok = false; break; }
            if (in.size() - at < len) break;
            string_view body(in.data() + at, len);
            int type = (unsigned char)in[used] >> 4;
            int qos = in[used] >> 1 & 3;
            used = at + len;
            if (type == 2) {
                ok = len == 2 && body[1] == 0;
                if (ok) {
                    out = mqtt_packet(0x82, topic);
                    ok = write(fd, out.data(), out.size()) == ssize_t(out.size());
                }
            } else if (type == 9) {
                ok = len == 3 && (unsigned char)body[2] != 0x80;
                if (ok && !up) {
                    up = true;
                    logf_("live feed connected");
                    std::lock_guard lock(S.mu);
                    S.feed_up = true;
                    S.feed_since = time(nullptr);
                    note_minute_locked();
                }
            } else if (type == 3 && len >= 2) {
                std::size_t skip = 2 + ((unsigned char)body[0] << 8 | (unsigned char)body[1]) + (qos ? 2 : 0);
                if (skip <= len) feed_message(body.substr(skip), call);
            }
            if (!ok) break;
        }
        in.erase(0, used);
        if (ok && mono() - pinged > 30) {
            pinged = mono();
            ok = write(fd, "\xc0\x00", 2) == 2;
        }
        if (mono() - heard > 90) break;
    }
    close(fd);
    if (up) {
        std::lock_guard lock(S.mu);
        S.feed_up = false;
        logf_("live feed disconnected");
    }
    return up;
}

void feed_thread(string host, int port)
{
    double wait = 5;
    while (!g_stop) {
        string call;
        int generation = S.generation;
        {
            std::lock_guard lock(S.mu);
            if (S.cfg.collect) call = call_locked();
        }
        // Report times are checked against the clock, so it must be right first.
        if (call.empty() || !clock_synced()) {
            nap(1);
            continue;
        }
        double began = mono();
        feed_session(host.c_str(), port, call, generation);
        if (S.generation != generation) {
            wait = 5;
            continue;
        }
        if (mono() - began > 120) wait = 5;
        nap(wait * (1 + (rand() % 100) / 200.0));
        wait = std::min(wait * 2, 300.0);
    }
}

// ---------------------------------------------------------------- web server

struct Request {
    int fd = -1;
    string method, path, query, head, body;

    // A header's value; names in any case.
    string header(const char *name) const
    {
        string want = string("\r\n") + name + ":";
        const char *at = strcasestr(head.c_str(), want.c_str());
        if (!at) return {};
        at += want.size();
        while (*at == ' ') at++;
        return {at, strcspn(at, "\r")};
    }
};

bool send_all(int fd, string_view s)
{
    while (!s.empty()) {
        ssize_t n = write(fd, s.data(), s.size());
        if (n <= 0) return false;
        s.remove_prefix(std::size_t(n));
    }
    return true;
}

void reply(const Request &r, int code, string_view body, const char *type = "application/json")
{
    const char *word = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 401 ? "Unauthorized"
        : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 413 ? "Payload Too Large"
        : code == 415 ? "Unsupported Media Type" : code == 503 ? "Service Unavailable" : "Error";
    char head[640];
    snprintf(head, sizeof head,
             "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
             "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
             "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
             "connect-src 'self'; img-src data: blob:; base-uri 'none'; form-action 'none'\r\n"
             "Connection: close\r\n\r\n",
             code, word, type, body.size());
    if (send_all(r.fd, head)) send_all(r.fd, body);
}

void fail(const Request &r, int code, const char *why) { reply(r, code, string("{\"error\":") + quoted(why) + "}"); }

bool same_secret(const string &a, const string &b)
{
    unsigned char diff = a.size() != b.size();
    for (std::size_t i = 0; i < a.size() && i < b.size(); i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return !diff;
}

// True if the caller may change things or read the history; else it was told no.
bool allowed(const Request &r)
{
    string auth = r.header("Authorization");
    std::lock_guard lock(S.mu);
    if (!S.token.empty() && auth.starts_with("Bearer ") && same_secret(auth.substr(7), S.token)) return true;
    return false;
}

// Another site in the same browser must not be able to change anything.
bool from_elsewhere(const Request &r)
{
    string origin = r.header("Origin");
    return !origin.empty() && origin != "http://" + r.header("Host");
}

// Before a token exists the caller must have used an address: a name could be
// another site's, pointed at the radio.
bool host_is_address(const Request &r)
{
    string host = r.header("Host");
    if (host.starts_with('[')) return true;
    host = host.substr(0, host.find(':'));
    struct in_addr a;
    return host == "localhost" || inet_pton(AF_INET, host.c_str(), &a) == 1;
}

// A site can point its own name at the radio, and its page could then read the
// answers. Such a name is a public one, which these are not.
bool host_is_local(const Request &r)
{
    string host = r.header("Host");
    if (host.empty() || host_is_address(r)) return true;
    host = host.substr(0, host.find(':'));
    if (host.ends_with('.')) host.pop_back();
    for (char &c : host) c = char(tolower((unsigned char)c));
    if (host.find('.') == string::npos) return true;
    for (string_view end : {".local", ".lan", ".internal", ".home.arpa", ".ts.net"})
        if (host.ends_with(end)) return true;
    return false;
}

long rss_kb()
{
    long pages = 0;
    if (FILE *f = fopen("/proc/self/statm", "re")) {
        if (fscanf(f, "%*d %ld", &pages) != 1) pages = 0;
        fclose(f);
    }
    return pages * (sysconf(_SC_PAGESIZE) / 1024);
}

// The whole radio's load, for the last few seconds. -1: not known.
std::atomic<int> g_busy_pct{-1};

void note_load()
{
    static long long last_busy = 0, last_total = 0;
    long long v[8] = {}, total = 0;
    FILE *f = fopen("/proc/stat", "re");
    if (!f) return;
    int n = fscanf(f, "cpu %lld %lld %lld %lld %lld %lld %lld %lld", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7);
    fclose(f);
    if (n != 8) return;
    for (long long x : v) total += x;
    long long busy = total - v[3] - v[4];
    if (last_total && total > last_total) g_busy_pct = int(100 * (busy - last_busy) / (total - last_total));
    last_busy = busy;
    last_total = total;
}

long available_kb()
{
    char line[128];
    long kb = -1;
    if (FILE *f = fopen("/proc/meminfo", "re")) {
        while (fgets(line, sizeof line, f) && sscanf(line, "MemAvailable: %ld", &kb) != 1) {}
        fclose(f);
    }
    return kb;
}

// The history of the present callsign. Counting a full one takes a while on a
// radio, so new reports show up to five seconds late.
struct Totals {
    string call;
    bool loaded = false;
    int edits = -1;
    unsigned long long changes = 0;
    double made = 0;
    std::size_t reports = 0, stations = 0;
    long long first_hour = 0, last_hour = 0, last_report = 0;
};

const Totals &totals_locked()
{
    static Totals t;
    string call = call_locked();
    if (t.call == call && t.loaded == S.loaded && t.edits == S.history_edits
        && (t.changes == S.history.changes() || mono() - t.made < 5))
        return t;
    t = {call, S.loaded, S.history_edits, S.history.changes(), mono()};
    std::unordered_set<string_view> far;
    for (const auto &[k, v] : S.history.reports()) {
        if (k.own != call) continue;
        if (!t.reports++) t.first_hour = k.hour;
        t.last_hour = k.hour;
        t.last_report = std::max(t.last_report, k.hour * 3600 + 60LL * (63 - __builtin_clzll(v.minutes)));
        far.insert(k.far);
    }
    t.stations = far.size();
    return t;
}

string status_json()
{
    struct rusage ru {}, kids {};
    getrusage(RUSAGE_SELF, &ru);
    getrusage(RUSAGE_CHILDREN, &kids);
    double cpu = 0;
    for (const auto &u : {ru, kids})
        cpu += double(u.ru_utime.tv_sec + u.ru_stime.tv_sec) + double(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
    bool synced = clock_synced();
    SolarValues solar = g_solar.values();
    char seconds[32];
    std::lock_guard lock(S.mu);
    const Totals &own = totals_locked();
    TxNow tx = tx_now_locked();
    char load[160];
    snprintf(load, sizeof load, "{\"rss_kb\":%ld,\"cpu_s\":%.2f,\"radio_busy_pct\":%d,\"radio_available_kb\":%ld}", rss_kb(),
             cpu, g_busy_pct.load(), available_kb());
    string o = "{\"agent\":\"AetherForecast\",\"version\":\"" AGENT_VERSION "\"";
    o += ",\"uptime_s\":" + std::to_string((long long)(mono() - S.started));
    o += string(",\"clock_synced\":") + truth(synced);
    o += ",\"callsign\":" + quoted(call_locked()) + ",\"grid\":" + quoted(grid_locked());
    o += string(",\"collect\":") + truth(S.cfg.collect);
    o += string(",\"radio\":{\"connected\":") + truth(S.radio_up) + ",\"transmitting\":" + truth(S.transmitting)
        + ",\"band\":" + std::to_string(tx.band) + ",\"mode\":" + quoted(tx.mode) + "}";
    o += string(",\"feed\":{\"connected\":") + truth(S.feed_up) + ",\"since\":"
        + std::to_string(S.feed_up ? S.feed_since : 0) + ",\"reports\":" + std::to_string(S.feed_reports)
        + ",\"last_report\":" + std::to_string(own.last_report) + "}";
    o += ",\"history\":{\"reports\":" + std::to_string(own.reports) + ",\"stations\":" + std::to_string(own.stations)
        + ",\"first_hour\":" + std::to_string(own.first_hour)
        + ",\"last_hour\":" + std::to_string(own.last_hour)
        + ",\"saved\":" + std::to_string(S.history.reports().size())
        + ",\"damaged_lines\":" + std::to_string(S.history.damaged_lines())
        + ",\"save_failed\":" + truth(S.history.save_failed() || S.dir_is_ram) + "}";
    auto value = [](const SolarValue &v) {
        char t[32];
        snprintf(t, sizeof t, "%.4g", v.value);
        return string(v.known ? t : "null");
    };
    o += ",\"solar\":{\"f107\":" + value(solar.f107) + ",\"ap\":" + value(solar.ap) + ",\"k\":" + value(solar.k)
        + ",\"fetched\":" + std::to_string(std::max({solar.f107.fetched, solar.ap.fetched, solar.k.fetched}))
        + ",\"problem\":" + quoted(solar.problem) + "}";
    snprintf(seconds, sizeof seconds, "%.1f", S.forecast_seconds);
    o += ",\"forecast\":{\"state\":" + quoted(S.forecast_state) + ",\"id\":" + std::to_string(S.forecast ? S.forecast_id : 0)
        + ",\"issue_hour\":" + std::to_string(S.forecast ? S.forecast->issueHour() : 0) + ",\"seconds\":" + seconds + ",\"receivers\":"
        + std::to_string(S.forecast ? S.forecast->receivers() : 0) + ",\"reports\":" + std::to_string(S.forecast ? S.forecast_reports : 0)
        + ",\"stations\":" + std::to_string(S.forecast ? S.forecast_stations : 0) + ",\"problem\":" + quoted(S.forecast_problem)
        + ",\"weights\":" + quoted(kWeightsId) + "}";
    return o + ",\"load\":" + load + "}";
}

string activity_json(long long hours)
{
    long long now = time(nullptr);
    long long first = now / 3600 - std::clamp(hours, 1LL, 672LL) + 1;
    struct Cell { int stations = 0, transmitted = 0; };
    std::map<std::pair<long long, int>, Cell> cells;
    std::lock_guard lock(S.mu);
    string call = call_locked(), last_far;
    std::pair<long long, int> last{};
    // A station's modes in one hour are neighbors.
    for (auto it = S.history.reports().lower_bound({first, 0, "", "", ""}); it != S.history.reports().end(); ++it) {
        const ReportKey &k = it->first;
        if (k.own != call) continue;
        std::pair<long long, int> at{k.hour, k.band};
        if (at != last || k.far != last_far) cells[at].stations++;
        last = at;
        last_far = k.far;
    }
    std::map<std::pair<long long, int>, std::uint64_t> sent;
    for (auto it = S.history.coverage().lower_bound({first, 0, 0, "", ""}); it != S.history.coverage().end(); ++it)
        if (it->first.kind == Transmitted && it->first.own == call) sent[{it->first.hour, it->first.band}] |= it->second;
    for (const auto &[at, minutes] : sent) cells[at].transmitted = __builtin_popcountll(minutes);
    string o = "{\"hours\":[";
    for (const auto &[at, c] : cells) {
        if (o.back() == '}') o += ',';
        o += "{\"hour\":" + std::to_string(at.first) + ",\"band\":" + std::to_string(at.second) + ",\"stations\":"
            + std::to_string(c.stations) + ",\"transmitted\":" + std::to_string(c.transmitted) + "}";
    }
    return o + "]}";
}

void post_config(const Request &r)
{
    bool may = allowed(r);
    std::unique_lock lock(S.mu);
    bool fresh = S.token.empty();
    if (!may && !fresh) {
        lock.unlock();
        return fail(r, 401, "admin token required");
    }
    if (fresh && !host_is_address(r)) {
        lock.unlock();
        return fail(r, 403, "open the page by the radio's IP address the first time");
    }
    Config c = S.cfg;
    if (const char *wrong = config_parse(r.body, c)) {
        lock.unlock();
        return fail(r, 400, wrong);
    }
    string token = S.token;
    if (fresh) {
        unsigned char b[16];
        if (getentropy(b, sizeof b)) {
            lock.unlock();
            return fail(r, 500, "no random bytes for a token");
        }
        char h[3];
        for (unsigned char x : b) {
            snprintf(h, sizeof h, "%02x", x);
            token += h;
        }
    }
    if (!save_config(c, token)) {
        lock.unlock();
        return fail(r, 500, "the settings could not be stored");
    }
    bool restart = c.callsign != S.cfg.callsign || c.collect != S.cfg.collect;
    if (restart) note_minute_locked();
    if (c.callsign != S.cfg.callsign) S.feed_reports = 0;
    S.cfg = c;
    S.token = token;
    if (restart) S.generation++;
    string out = "{\"config\":" + config_json(c) + (fresh ? ",\"admin_token\":" + quoted(token) : string()) + "}";
    lock.unlock();
    reply(r, 200, out);
}

void import_history(const Request &r)
{
    long long now = time(nullptr);
    int bad = 0;
    std::unique_lock lock(S.mu);
    if (!S.loaded) {
        lock.unlock();
        return fail(r, 503, "the clock is not set yet");
    }
    string_view rest = r.body;
    for (int lines = 1; !rest.empty(); lines++) {
        if (lines % 500 == 0) {  // the others need not wait for all of it
            lock.unlock();
            usleep(200);
            lock.lock();
        }
        std::size_t nl = rest.find('\n');
        string_view line = rest.substr(0, nl);
        if (!line.empty() && !S.history.add_line(line, now)) bad++;
        if (nl == string_view::npos) break;
        rest.remove_prefix(nl + 1);
    }
    S.history_edits++;
    bool saved = S.history.save(now);
    std::size_t have = S.history.reports().size();
    lock.unlock();
    if (!saved) return fail(r, 500, "the history could not be saved");
    reply(r, 200, "{\"reports\":" + std::to_string(have) + ",\"damaged_lines\":" + std::to_string(bad) + "}");
}

// ------------------------------------------------------------- the forecast

std::shared_ptr<const forecast::Forecast> forecast_or_fail(const Request &r)
{
    std::unique_lock lock(S.mu);
    auto f = S.forecast;
    string why = S.forecast_state == "none" ? "this version has no forecast"
        : S.forecast_state == "no_station"  ? "the station's grid and callsign are not known yet"
        : S.forecast_state == "failed"      ? S.forecast_problem
                                            : "the forecast is being calculated";
    lock.unlock();
    if (!f) fail(r, 503, why.c_str());
    return f;
}

// A number of the query, which must be there.
bool query_number(const Request &r, const char *name, double &out)
{
    string q = "&" + r.query, want = string("&") + name + "=";
    std::size_t at = q.find(want);
    if (at == string::npos) return false;
    const char *from = q.c_str() + at + want.size();
    char *end;
    out = strtod(from, &end);
    return end != from && (!*end || *end == '&') && std::isfinite(out) && std::abs(out) < 1e9;
}

void get_map(const Request &r)
{
    double band, hour;
    if (!query_number(r, "band", band) || !query_number(r, "hour", hour)) return fail(r, 400, "band and hour are needed");
    auto f = forecast_or_fail(r);
    if (!f) return;
    std::pair<int, long long> key{int(band), (long long)hour};
    std::unique_lock one(g_compute);
    {
        std::unique_lock lock(S.mu);
        auto kept = S.maps.find(key);
        if (f == S.forecast && kept != S.maps.end()) {
            string out = kept->second;
            lock.unlock();
            one.unlock();
            return reply(r, 200, out);
        }
    }
    std::vector<float> cells = f->map(key.first, key.second);
    one.unlock();
    if (cells.empty()) return fail(r, 400, "no such band or hour in this forecast");
    string out = "{\"issue_hour\":" + std::to_string(f->issueHour()) + ",\"hour\":" + std::to_string(key.second)
        + ",\"band\":" + std::to_string(key.first) + ",\"columns\":" + std::to_string(forecast::kColumns)
        + ",\"rows\":" + std::to_string(forecast::kRows) + ",\"chance\":[";
    for (std::size_t i = 0; i < cells.size(); i++) out += (i ? "," : "") + std::to_string(forecast::wholePercent(cells[i]));
    out += "]}";
    {
        std::lock_guard lock(S.mu);
        if (f == S.forecast) S.maps[key] = out;
    }
    reply(r, 200, out);
}

void get_place(const Request &r)
{
    double lat, lon;
    if (!query_number(r, "lat", lat) || !query_number(r, "lon", lon)) return fail(r, 400, "lat and lon are needed");
    auto f = forecast_or_fail(r);
    if (!f) return;
    std::unique_lock one(g_compute);
    forecast::Place p = f->place(lat, lon);
    one.unlock();
    if (!p.valid) return fail(r, 400, "no such place");
    char head[240];
    snprintf(head, sizeof head,
             "{\"issue_hour\":%lld,\"first_hour\":%lld,\"lat\":%.4f,\"lon\":%.4f,\"receivers\":%d,\"distance_km\":%.0f,",
             f->issueHour(), f->firstHour(), lat, lon, p.receivers, p.distanceKm);
    string out = string(head) + "\"bands\":[";
    for (std::size_t b = 0; b < forecast::kBands.size(); b++) out += (b ? "," : "") + std::to_string(forecast::kBands[b]);
    out += "],\"chance\":";
    if (p.tooClose) return reply(r, 200, out + "null}");
    char cell[16];
    for (std::size_t b = 0; b < forecast::kBands.size(); b++) {
        out += b ? "],[" : "[[";
        for (int h = 0; h < forecast::kPlaceHours; h++) {
            snprintf(cell, sizeof cell, h ? ",%.1f" : "%.1f", forecast::tenthPercent(p.chance[b][std::size_t(h)]));
            out += cell;
        }
    }
    reply(r, 200, out + "]]}");
}

void solar_thread()
{
    while (!g_stop) {
        // Certificates have dates, so the clock must be right first.
        if (clock_synced()) g_solar.poll();
        nap(5);
    }
}

// Everything a forecast is made from. A new one is needed when it changes.
struct Inputs {
    string call, grid;
    int power = 0;
    long long hour = 0;
    int edits = 0;
    bool late = false;  // the last hour's reports, which come minutes late, are in
    double f107 = 0, ap = 0, ap3h = 0;
    bool operator==(const Inputs &) const = default;
};

void forecast_thread(bool offline)
{
    setpriority(PRIO_PROCESS, 0, 19);  // of this thread alone, on Linux
    string error;
    auto weights = forecast::readWeights(kWeights, kWeightsSize, &error);
    if (!weights) {
        std::lock_guard lock(S.mu);
        S.forecast_state = "failed";
        S.forecast_problem = "the trained weights are damaged: " + error;
        return;
    }
    Inputs last;
    double began = mono();
    for (; !g_stop; nap(2)) {
        {
            std::lock_guard lock(S.mu);
            if (!S.loaded) {  // the clock is not set, so nothing was fetched either
                began = mono();
                continue;
            }
        }
        SolarValues v = g_solar.values();
        // Right after a start the solar values are about to come.
        if (!offline && !v.asked && mono() - began < 60) continue;
        forecast::Solar solar = forecast::solarFrom(v.f107.known ? int(std::lround(v.f107.value)) : -1, -1,
                                                    v.ap.known ? int(std::lround(v.ap.value)) : -1,
                                                    v.k.known ? v.k.value : -1.0);
        long long now = time(nullptr);
        forecast::Station station;
        std::vector<forecast::Rec> records;
        Inputs in;
        {
            std::lock_guard lock(S.mu);
            in = {call_locked(), grid_locked(), S.cfg.power_dbm, now / 3600, S.history_edits, now % 3600 >= 420,
                  solar.f107, solar.dailyAp, solar.ap3h};
            if (in == last) continue;
            if (in.call.empty() || !forecast::locate(in.grid, station.lat, station.lon)) {
                S.forecast.reset();
                S.maps.clear();
                S.forecast_state = "no_station";
                last = in;
                continue;
            }
            bool other = in.call != last.call || in.grid != last.grid || in.edits != last.edits;
            if (other) {
                S.forecast.reset();  // it was about something else
                S.maps.clear();
            }
            if (!S.forecast) S.forecast_state = "calculating";
            for (const auto &[k, r] : S.history.reports())
                if (k.own == in.call && k.hour < in.hour && k.hour >= in.hour - forecast::kHistoryHours
                    && std::ranges::find(forecast::kBands, k.band) != forecast::kBands.end())
                    records.push_back({k.hour, k.band, k.far, r.locator, r.snr.value_or(0), r.snr.has_value()});
        }
        station.powerDbm = in.power;
        std::unordered_set<string_view> far;
        for (const forecast::Rec &rec : records) far.insert(rec.far);
        double start = mono();
        auto made = forecast::Forecast::prepare(weights, station, records, in.hour, solar, &g_stop, &error);
        if (g_stop) return;
        last = in;
        std::lock_guard lock(S.mu);
        S.forecast_seconds = mono() - start;
        S.forecast = made;
        S.forecast_reports = records.size();
        S.forecast_stations = far.size();
        S.forecast_id = std::max(S.forecast_id + 1, (long long)time(nullptr) * 1000);
        S.maps.clear();
        S.forecast_state = made ? "ready" : "failed";
        S.forecast_problem = made ? "" : error;
        logf_(made ? "forecast from %zu reports in %.1f s" : "no forecast from %zu reports after %.1f s", records.size(),
              S.forecast_seconds);
    }
}

void handle(const Request &r)
{
    if (r.path.starts_with("/v1/") && !host_is_local(r)) return fail(r, 403, "open the page by the radio's IP address");
    if (r.method == "GET") {
        if (r.path == "/" || r.path == "/index.html") return reply(r, 200, {kPage, kPageSize}, "text/html; charset=utf-8");
        if (r.path == "/v1/status") return reply(r, 200, status_json());
        if (r.path == "/v1/activity") {  // of the history, so as private
            if (!allowed(r)) return fail(r, 401, "admin token required");
            long long hours = r.query.starts_with("hours=") ? atoll(r.query.c_str() + 6) : 168;
            return reply(r, 200, activity_json(hours));
        }
        if (r.path == "/v1/config") {
            std::unique_lock lock(S.mu);
            string out = "{\"config\":" + config_json(S.cfg) + ",\"claimed\":" + truth(!S.token.empty()) + "}";
            lock.unlock();
            return reply(r, 200, out);
        }
        if (r.path == "/v1/map") return get_map(r);
        if (r.path == "/v1/place") return get_place(r);
        if (r.path == "/v1/history") {
            if (!allowed(r)) return fail(r, 401, "admin token required");
            std::unique_lock lock(S.mu);
            if (!S.loaded) {
                lock.unlock();
                return fail(r, 503, "the clock is not set yet");
            }
            string text = S.history.text();
            lock.unlock();
            return reply(r, 200, text, "text/plain; charset=utf-8");
        }
        return fail(r, 404, "not found");
    }
    if (r.method != "POST") return fail(r, 404, "not found");
    if (from_elsewhere(r)) return fail(r, 403, "this request came from another site");
    bool import = r.path == "/v1/history";
    // Neither type can be sent by a plain form with this body, and JSON makes a
    // browser ask first.
    if (!r.header("Content-Type").starts_with(import ? "text/plain" : "application/json"))
        return fail(r, 415, "wrong content type");
    if (r.path == "/v1/config") return post_config(r);
    if (!allowed(r)) return fail(r, 401, "admin token required");
    if (import) return import_history(r);
    if (r.path == "/v1/history/delete") {
        std::unique_lock lock(S.mu);
        bool ok = S.history.clear();
        S.history_edits++;
        S.feed_reports = 0;
        lock.unlock();
        return ok ? reply(r, 200, "{\"deleted\":true}") : fail(r, 500, "the history could not be deleted");
    }
    fail(r, 404, "not found");
}

// Like read(), but 0 once it is `deadline`, or nothing came for five seconds.
ssize_t read_until(int fd, char *buf, std::size_t size, double deadline)
{
    struct pollfd p = {fd, POLLIN, 0};
    int ms = int(std::clamp(deadline - mono(), 0.0, 5.0) * 1000);
    return ms > 0 && poll(&p, 1, ms) == 1 ? read(fd, buf, size) : 0;
}

void serve(int fd)
{
    Request r;
    r.fd = fd;
    struct timeval tv = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    string in;
    double deadline = mono() + 10;
    std::size_t end;
    char buf[16384];
    while ((end = in.find("\r\n\r\n")) == string::npos) {
        ssize_t n = read_until(fd, buf, sizeof buf, deadline);
        if (n <= 0 || in.size() > 16384) return;
        in.append(buf, std::size_t(n));
    }
    r.head = in.substr(0, end + 2);
    r.body = in.substr(end + 4);
    char method[8] = "", path[256] = "";
    sscanf(r.head.c_str(), "%7s %255s", method, path);
    r.method = method;
    r.path = path;
    if (std::size_t q = r.path.find('?'); q != string::npos) {
        r.query = r.path.substr(q + 1);
        r.path.resize(q);
    }
    std::size_t length = strtoul(r.header("Content-Length").c_str(), nullptr, 10);
    bool import = r.method == "POST" && r.path == "/v1/history";
    if (length > kMaxBody && !(import && length <= kMaxImport && allowed(r))) return fail(r, 413, "too large");
    if (import) deadline = mono() + 120;
    while (r.body.size() < length) {
        ssize_t n = read_until(fd, buf, sizeof buf, deadline);
        if (n <= 0) return;
        r.body.append(buf, std::size_t(n));
    }
    r.body.resize(length);
    handle(r);
}

bool lan_caller(const sockaddr_in &a)
{
    unsigned long ip = ntohl(a.sin_addr.s_addr);
    return ip >> 24 == 10 || ip >> 24 == 127 || ip >> 20 == (172ul << 4 | 1) || ip >> 16 == (192ul << 8 | 168)
        || ip >> 16 == (169ul << 8 | 254);
}

void web_thread(int listener)
{
    static std::atomic<int> callers{0};
    while (!g_stop) {
        sockaddr_in peer{};
        socklen_t n = sizeof peer;
        int fd = accept4(listener, reinterpret_cast<sockaddr *>(&peer), &n, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno != EINTR) usleep(100'000);
            continue;
        }
        if (!lan_caller(peer) || callers >= kMaxCallers) {
            close(fd);
            continue;
        }
        callers++;
        std::thread([fd] {
            setpriority(PRIO_PROCESS, 0, 19);  // of this thread alone: a place or a map is work
            serve(fd);
            close(fd);
            callers--;
        }).detach();
    }
}

// When the tailnet shim runs on this radio, it makes the page reachable on the
// operator's own tailnet. The lease is 10 minutes.
void publish_thread()
{
    int said = -1;
    while (!g_stop) {
        int ok = 0;
        int fd = connect_to("127.0.0.1", 48992, 3000);
        if (fd >= 0) {
            struct timeval tv = {10, 0};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            string body = "{\"port\":" + std::to_string(kPort) + ",\"name\":\"AetherForecast\"}";
            send_all(fd, "POST /v1/local/expose HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                         "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
            char answer[256] = "";
            if (read(fd, answer, sizeof answer - 1) > 0) ok = strstr(answer, " 200 ") != nullptr;
            close(fd);
        }
        if (ok != said) logf_(ok ? "page published on the tailnet" : "no tailnet shim");
        said = ok;
        nap(ok ? 300 : 60);
    }
}

} // namespace

int main(int argc, char *argv[])
{
    (void)argc;
    signal(SIGPIPE, SIG_IGN);
    // PID 1 in a container: the kernel drops SIGTERM unless it is handled.
    struct sigaction stop {};
    stop.sa_handler = [](int) { g_stop = true; };
    sigaction(SIGTERM, &stop, nullptr);
    sigaction(SIGINT, &stop, nullptr);

    auto env = [](const char *name, const char *otherwise) {
        const char *v = getenv(name);
        return string(v && *v ? v : otherwise);
    };
    // The radio tells a container its API address. The others are for tests.
    string radio = env("AETHER_FORECAST_RADIO", env("SSDR_RADIO_ADDRESS", "127.0.0.1").c_str());
    string feed = env("AETHER_FORECAST_FEED", "mqtt.pskreporter.info");
    int feed_port = atoi(env("AETHER_FORECAST_FEED_PORT", "1883").c_str());
    int port = atoi(env("AETHER_FORECAST_PORT", std::to_string(kPort).c_str()).c_str());

    double save_every = atof(env("AETHER_FORECAST_SAVE_EVERY", "300").c_str());

    string self = argv[0];
    std::size_t slash = self.rfind('/');
    pick_dir(slash == string::npos ? "." : self.substr(0, slash));
    if (S.dir.empty()) {
        logf_("no place to keep the history");
        return 1;
    }
    setpriority(PRIO_PROCESS, 0, 10);  // the radio's own work comes first
    S.started = mono();
    srand(unsigned(getpid()) ^ unsigned(time(nullptr)));
    load_config();
    S.history = History(S.dir + "/history.tsv");
    logf_("AetherForecast %s, history in %s", AGENT_VERSION, S.dir.c_str());

    int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(std::uint16_t(port));
    at.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listener, reinterpret_cast<sockaddr *>(&at), sizeof at) || listen(listener, 16)) {
        logf_("cannot listen on %d: %s", port, strerror(errno));
        return 1;
    }
    if (kWeightsSize) S.forecast_state = "calculating";  // before any thread can read it
    std::thread(web_thread, listener).detach();
    std::thread(radio_thread, radio).detach();
    if (kWeightsSize) {
        bool offline = !env("AETHER_FORECAST_OFFLINE", "").empty();
        if (!offline) std::thread(solar_thread).detach();
        std::thread(forecast_thread, offline).detach();
    }
    if (port == kPort) std::thread(publish_thread).detach();

    // The history is read once the clock is right: what is too old depends on it.
    while (!g_stop && !clock_synced()) nap(1);
    if (!g_stop) {
        std::lock_guard lock(S.mu);
        S.history.load(time(nullptr));
        S.loaded = true;
        logf_("%zu reports in the history", S.history.reports().size());
        std::thread(feed_thread, feed, feed_port).detach();
    }
    double saved = mono();
    while (!g_stop) {
        nap(5);
        note_load();
        std::lock_guard lock(S.mu);
        note_minute_locked();
        if (S.loaded && (g_stop || mono() - saved > save_every)) {
            saved = mono();
            if (!S.history.save(time(nullptr))) logf_("the history could not be saved");
        }
    }
    logf_("stopped");
    _exit(0);
}
