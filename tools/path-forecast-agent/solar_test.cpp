// Tests of solar.cpp and https.zig. Needs openssl, no network and no NOAA:
//
//     zig test -cflags -std=c++20 -- https.zig solar.cpp solar_test.cpp -lc++
//
// The certificates are made for the run, and the servers listen on 127.0.0.1.
#include "solar.h"

#include <arpa/inet.h>
#include <csignal>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// Only in a test build of https.zig. `now` is 0 for the system clock.
extern "C" int aether_https_get_test(const char* url, const char* rootsPem, int64_t now, char* out,
                                     size_t cap, int timeout_ms);

namespace {

int g_failed = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "solar_test.cpp:%d: %s\n", __LINE__, #condition); \
            ++g_failed; \
        } \
    } while (0)

#define CHECK_CODE(expression, wanted) \
    do { \
        const int got = (expression); \
        if (got != (wanted)) { \
            std::fprintf(stderr, "solar_test.cpp:%d: %s is %d\n", __LINE__, #expression, got); \
            ++g_failed; \
        } \
    } while (0)

// NOAA, 2026-12-31, shortened.
constexpr std::string_view kWwv =
    ":Product: Geophysical Alert Message wwv.txt\n"
    ":Issued: 2026 Dec 31 1810 UTC\n"
    "# Prepared by the US Dept. of Commerce, NOAA, Space Weather Prediction Center\n"
    "#\n"
    "Solar-terrestrial indices for 30 December follow.\n"
    "Solar flux 111 and estimated planetary A-index 20.\n"
    "The estimated planetary K-index at 1800 UTC on 31 December was 3.67.\n"
    "\n"
    "No space weather storms were observed for the past 24 hours.\n";

constexpr std::string_view kDaily =
    ":Product: Daily Solar Data            DSD.txt\n"
    ":Issued: 2025 UT 31 Dec 2026\n"
    "#  Date     10.7cm Number  Hemis. Regions Field  Flux   C  M  X  S  1  2  3\n"
    "#--------------------------------------------------------------------------- \n"
    "2026 12 01  108     57      200      0    -999      *   3  0  0  0  0  0  0\n"
    "2026 12 02  114     80      310      2    -999      *  13  1  0  0  1  0  0\n";

std::string replaced(std::string_view text, std::string_view from, std::string_view to)
{
    std::string changed(text);
    changed.replace(changed.find(from), from.size(), to);
    return changed;
}

void testParsers()
{
    WwvBulletin found;
    CHECK(parseWwv(kWwv, found) && found.flux == 111 && found.a == 20 && found.k == 3.67);
    CHECK(parseWwv(replaced(kWwv, "3.67", "2"), found) && found.k == 2.0);
    // The number may be wrapped onto the next line; "was" may not be.
    CHECK(parseWwv(replaced(kWwv, "was 3.67", "was\r\n3.67"), found));
    CHECK(!parseWwv(replaced(kWwv, "was 3.67", "\nwas 3.67"), found));
    CHECK(!parseWwv(replaced(kWwv, "3.67", "missing"), found));
    CHECK(!parseWwv(replaced(kWwv, "was 3", "Xwas 3"), found));
    CHECK(!parseWwv(replaced(kWwv, "flux 111", "flux -1"), found));
    CHECK(!parseWwv(replaced(kWwv, "flux 111", "flux 0"), found));
    CHECK(!parseWwv(replaced(kWwv, "flux 111", "flux 99999999999999999999"), found));
    CHECK(!parseWwv(replaced(kWwv, "A-index 20", "A-index"), found));
    // Cut anywhere, it must not read past the end. The last cuts only lose text
    // behind the values.
    for (size_t size = 0; size < kWwv.size(); ++size) {
        const std::vector<char> exact(kWwv.begin(), kWwv.begin() + static_cast<ptrdiff_t>(size));
        const bool whole = size > kWwv.find("was 3") + 4;
        CHECK(parseWwv({exact.data(), exact.size()}, found) == whole);
        parseDailyFlux({exact.data(), exact.size()});
    }

    CHECK(parseDailyFlux(kDaily) == 114);
    CHECK(parseDailyFlux(replaced(kDaily, "  114 ", " -999 ")) == 0);
    CHECK(parseDailyFlux(replaced(kDaily, "  114 ", "  1x4 ")) == 0);
    CHECK(parseDailyFlux(std::string(kDaily) + "2026 12 03\n\n") == 114);
    CHECK(parseDailyFlux("") == 0);
    CHECK(parseDailyFlux("<html><body>Not here, try again later</body></html>") == 0);
}

void testClient()
{
    constexpr int64_t hour = 3600 * 1000;
    int64_t now = 1000;
    int code = 0;
    std::string wwv(kWwv);
    std::string daily(kDaily);
    std::vector<std::string> asked;
    SolarClient client(
        [&](const char* url, char* out, size_t cap, int) {
            asked.emplace_back(url);
            if (code < 0) { return code; }
            const std::string& body = asked.back().ends_with("/wwv.txt") ? wwv : daily;
            return static_cast<int>(body.copy(out, cap));
        },
        [&] { return now; }, [&] { return 1798750000 + now / 1000; });

    CHECK(!client.values().f107.known && !client.values().ap.known && !client.values().k.known);
    CHECK(!client.values().problem.empty() && !client.values().asked);
    client.poll();
    SolarValues got = client.values();
    CHECK(got.asked);
    CHECK(got.f107.known && got.f107.value == 111.0 && got.ap.value == 20.0 && got.k.value == 3.67);
    CHECK(got.k.fetched == 1798750001 && got.problem.empty() && asked.size() == 1);
    client.poll();
    CHECK(asked.size() == 1 && client.msUntilDue() == hour);

    // Failures: 1, 2, 4 ... 60 minutes apart, and each value for its own time.
    now += hour;
    code = kHttpsDns;
    const int64_t lost = now;
    for (const int minutes : {1, 2, 4, 8, 16, 32, 60, 60}) {
        client.poll();
        CHECK(client.msUntilDue() == minutes * 60 * 1000);
        now += client.msUntilDue();
    }
    got = client.values();
    CHECK(got.k.known && got.ap.known && got.f107.known && !got.problem.empty());
    CHECK(asked.back().ends_with("/wwv.txt"));
    now = lost + 5 * hour;
    CHECK(!client.values().k.known && client.values().ap.known);
    now = lost + 23 * hour;
    CHECK(!client.values().ap.known && client.values().f107.known);
    now = lost + 71 * hour;
    CHECK(!client.values().f107.known);

    // Without a bulletin the flux comes from the other file, and nothing else.
    code = 0;
    wwv = "maintenance";
    client.poll();
    got = client.values();
    CHECK(got.f107.value == 114.0 && !got.ap.known && !got.k.known && !got.problem.empty());

    // Out of range: only that value is unknown.
    wwv = replaced(replaced(kWwv, "3.67", "9.33"), "A-index 20", "A-index 401");
    now += hour;
    client.poll();
    got = client.values();
    CHECK(got.f107.value == 111.0 && !got.ap.known && !got.k.known && !got.problem.empty());
    wwv = replaced(kWwv, "flux 111", "flux 1001");
    now += hour;
    client.poll();
    got = client.values();
    CHECK(!got.f107.known && got.ap.value == 20.0 && got.k.value == 3.67 && !got.problem.empty());
}

// -- HTTPS against servers of our own ----------------------------------------

std::string readFile(const std::string& name)
{
    std::ifstream in(name);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

int listenLocal(int& port)
{
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    if (bind(fd, reinterpret_cast<sockaddr*>(&address), size) || listen(fd, 8)
        || getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size)) {
        std::perror("listen");
        std::exit(1);
    }
    port = ntohs(address.sin_port);
    return fd;
}

// openssl s_server -HTTP: sends a file of the folder as the whole answer.
class Server {
public:
    explicit Server(std::vector<const char*> extra)
    {
        close(listenLocal(m_port));
        const std::string port = "127.0.0.1:" + std::to_string(m_port);
        std::vector<const char*> args{"openssl", "s_server", "-quiet", "-HTTP", "-accept", port.c_str()};
        args.insert(args.end(), extra.begin(), extra.end());
        args.push_back(nullptr);
        m_pid = fork();
        if (m_pid == 0) {
            std::freopen("/dev/null", "w", stderr);
            std::freopen("/dev/null", "w", stdout);
            execvp("openssl", const_cast<char**>(args.data()));
            _exit(127);
        }
        for (int i = 0; i < 100 && !listening(); ++i) { usleep(50 * 1000); }
    }
    ~Server()
    {
        kill(m_pid, SIGKILL);
        waitpid(m_pid, nullptr, 0);
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    std::string url(const std::string& path = "good") const
    {
        return "https://localhost:" + std::to_string(m_port) + "/" + path;
    }

private:
    bool listening() const
    {
        const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<uint16_t>(m_port));
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const bool up = connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0;
        close(fd);
        return up;
    }

    int m_port = 0;
    pid_t m_pid = -1;
};

std::string g_roots;
std::string g_body;

int get(const std::string& url, int64_t now = 0, size_t cap = 4096, int timeoutMs = 5000)
{
    g_body.assign(cap, '\0');
    const int size =
        aether_https_get_test(url.c_str(), g_roots.c_str(), now, g_body.data(), cap, timeoutMs);
    g_body.resize(size > 0 ? static_cast<size_t>(size) : 0);
    return size;
}

const char* const kMakeCertificates = R"sh(
set -e
key() { openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out $1.key; }
root() { key $1; openssl req -x509 -new -key $1.key -subj "/CN=$2" -days 30 -out $1.pem \
    -addext keyUsage=critical,keyCertSign; }
# sign <name> <issuer> <first day> <last day> <extensions>
sign() {
    key $1
    openssl req -new -key $1.key -subj "/CN=$1" -out $1.csr
    printf "$5" > $1.ext
    openssl x509 -req -in $1.csr -CA $2.pem -CAkey $2.key -not_before $3 -not_after $4 \
        -extfile $1.ext -out $1.pem
}
day() { date -u -d "@$(($(date +%s) + $1 * 86400))" +%Y%m%d%H%M%SZ; }
from=$(day -2) to=$(day 9)
name='subjectAltName=DNS:localhost\n'
ca='basicConstraints=critical,CA:TRUE'
root root "Test root"
root other "Another root"
sign middle root $from $to "$ca,pathlen:0\nkeyUsage=critical,keyCertSign\n"
sign good middle $from $to "${name}extendedKeyUsage=serverAuth\nkeyUsage=critical,digitalSignature\n"
sign expired middle $from $(day -1) "$name"
sign future middle $(day 1) $to "$name"
sign wronghost middle $from $to 'subjectAltName=DNS:other.example,DNS:*.localhost\n'
sign untrusted other $from $to "$name"
sign client middle $from $to "${name}extendedKeyUsage=clientAuth\n"
# Issued by a certificate that may not issue: by a server's, and by an authority
# below one that allows none below it.
sign server root $from $to "basicConstraints=CA:FALSE\n$name"
sign forged server $from $to "$name"
sign plain root $from $to "$name"
sign forged2 plain $from $to "$name"
sign deep middle $from $to "$ca\n"
sign toodeep deep $from $to "$name"
sign narrow root $from $to "$ca\nnameConstraints=critical,permitted;DNS:other.example\n"
sign outside narrow $from $to "$name"
cat deep.pem middle.pem > deepchain.pem
# The name of the trusted root, another key.
root fake "Test root"
sign faked fake $from $to "$name"
)sh";

void testHttps()
{
    std::string folder = std::filesystem::temp_directory_path() / "solar-test-XXXXXX";
    if (!mkdtemp(folder.data()) || chdir(folder.c_str())) { std::perror("mkdtemp"); std::exit(1); }
    std::ofstream("make.sh") << kMakeCertificates;
    if (std::system("sh make.sh >make.log 2>&1")) {
        std::fprintf(stderr, "certificates: %s\n", readFile("make.log").c_str());
        ++g_failed;
        return;
    }
    g_roots = "comment\n" + readFile("root.pem");

    const std::string ok = "HTTP/1.1 200 OK\r\n";
    const std::string big(40000, 'x');
    std::ofstream("good") << ok << "Content-Length: 5\r\n\r\nhello";
    std::ofstream("long") << ok << "Content-Length: 40000\r\n\r\n" << big;
    std::ofstream("endless") << ok << "\r\n" << big;
    std::ofstream("cut") << ok << "Content-Length: 9\r\n\r\nhello";
    std::ofstream("chunked") << ok << "Transfer-Encoding: chunked\r\n\r\n3\r\nhel\r\n2;x=y\r\nlo\r\n0\r\n\r\n";
    std::ofstream("badchunk") << ok << "Transfer-Encoding: chunked\r\n\r\nfffffffff\r\nhello";
    std::ofstream("bigchunk") << ok << "Transfer-Encoding: chunked\r\n\r\n9C40\r\n" << big << "\r\n0\r\n\r\n";
    std::ofstream("zipped") << ok << "Content-Encoding: gzip\r\nContent-Length: 5\r\n\r\nhello";
    std::ofstream("missing") << "HTTP/1.1 404 Not Found\r\nContent-Length: 5\r\n\r\nhello";
    std::ofstream("junk") << "hello\r\n\r\n";
    std::ofstream("header") << ok << "X: " << big << "\r\n\r\n";
    const auto redirect = [](const char* name, const std::string& to) {
        std::ofstream(name) << "HTTP/1.1 302 Found\r\nLocation: " << to << "\r\nContent-Length: 0\r\n\r\n";
    };

    const std::vector<const char*> good{"-cert", "good.pem", "-key", "good.key", "-cert_chain", "middle.pem"};
    {
        const Server server(good);
        CHECK_CODE(get(server.url()), 5);
        CHECK(g_body == "hello");
        // As the program calls it, from a thread with the default stack.
        int threaded = 0;
        std::thread([&] { threaded = get(server.url()); }).join();
        CHECK_CODE(threaded, 5);

        CHECK_CODE(get(server.url("chunked")), 5);
        CHECK(g_body == "hello");
        CHECK_CODE(get(server.url("long"), 0, 40000), 40000);
        CHECK(g_body == big);
        CHECK_CODE(get(server.url("bigchunk"), 0, 40000), 40000);
        CHECK(g_body == big);
        CHECK_CODE(get(server.url(), 0, 5), 5);
        CHECK_CODE(get(server.url(), 0, 4), kHttpsTooLarge);
        CHECK_CODE(get(server.url("long")), kHttpsTooLarge);
        CHECK_CODE(get(server.url("endless")), kHttpsTooLarge);
        CHECK_CODE(get(server.url("bigchunk")), kHttpsTooLarge);
        CHECK(get(server.url("cut")) < 0 && g_body.empty());
        CHECK_CODE(get(server.url("badchunk")), kHttpsHttp);
        CHECK_CODE(get(server.url("zipped")), kHttpsHttp);
        CHECK_CODE(get(server.url("missing")), kHttpsHttp);
        CHECK_CODE(get(server.url("junk")), kHttpsHttp);
        CHECK_CODE(get(server.url("header")), kHttpsHttp);

        redirect("once", "/good");
        redirect("onceurl", server.url());
        redirect("twice", "/once");
        redirect("plain", replaced(server.url(), "https", "http"));
        redirect("elsewhere", replaced(server.url(), "localhost", "127.0.0.1"));
        redirect("elsewhere2", "//127.0.0.1/good");
        redirect("port", "https://localhost/good");
        CHECK_CODE(get(server.url("once")), 5);
        CHECK_CODE(get(server.url("onceurl")), 5);
        for (const char* name : {"twice", "plain", "elsewhere", "elsewhere2", "port"}) {
            CHECK_CODE(get(server.url(name)), kHttpsRedirect);
        }

        CHECK_CODE(get(replaced(server.url(), "https", "http")), kHttpsBadUrl);
        CHECK_CODE(get(server.url("a b")), kHttpsBadUrl);
        CHECK_CODE(get("https://user@localhost/"), kHttpsBadUrl);
        CHECK_CODE(get(server.url(), std::time(nullptr) + 20 * 86400), kHttpsCertDates);
        CHECK_CODE(get(server.url(), std::time(nullptr) + 40 * 86400), kHttpsRootsExpired);
        // The function the program uses does not know the test's root.
        char out[64];
        CHECK_CODE(aether_https_get(server.url().c_str(), out, sizeof out, 5000), kHttpsCertUntrusted);
    }

    struct Refused {
        const char* name;
        const char* chain;
        int code;
    };
    for (const Refused& test : {Refused{"expired", "middle.pem", kHttpsCertDates},
                                {"future", "middle.pem", kHttpsCertDates},
                                {"wronghost", "middle.pem", kHttpsCertHost},
                                {"untrusted", "other.pem", kHttpsCertUntrusted},
                                {"faked", "fake.pem", kHttpsCertUntrusted},
                                {"good", nullptr, kHttpsCertUntrusted},
                                {"client", "middle.pem", kHttpsCertUntrusted},
                                {"forged", "server.pem", kHttpsCertUntrusted},
                                {"forged2", "plain.pem", kHttpsCertUntrusted},
                                {"toodeep", "deepchain.pem", kHttpsCertUntrusted},
                                {"outside", "narrow.pem", kHttpsCertUntrusted}}) {
        const std::string cert = std::string(test.name) + ".pem";
        const std::string key = std::string(test.name) + ".key";
        std::vector<const char*> args{"-cert", cert.c_str(), "-key", key.c_str()};
        if (test.chain) { args.insert(args.end(), {"-cert_chain", test.chain}); }
        const Server server(args);
        const int code = get(server.url());
        std::fprintf(stderr, "  %-10s refused with %d\n", test.name, code);
        CHECK_CODE(code, test.code);
    }
    {
        std::vector<const char*> old = good;
        old.push_back("-tls1_2");
        const Server server(old);
        CHECK_CODE(get(server.url()), kHttpsTls);
    }

    // The time limit, with a server that says nothing and one that sends a
    // byte now and then.
    for (const bool drip : {false, true}) {
        int port = 0;
        const int listener = listenLocal(port);
        std::thread server([listener, drip] {
            const int fd = accept(listener, nullptr, nullptr);
            const char record[] = {22, 3, 3, 0x40, 0};
            for (int i = 0; i < 30; ++i) {
                if (drip && send(fd, i < 5 ? record + i : "x", 1, MSG_NOSIGNAL) < 0) { break; }
                usleep(100 * 1000);
            }
            close(fd);
        });
        const auto start = std::chrono::steady_clock::now();
        CHECK_CODE(get("https://localhost:" + std::to_string(port) + "/", 0, 64, 700), kHttpsTimeout);
        const auto took = std::chrono::steady_clock::now() - start;
        CHECK(took >= std::chrono::milliseconds(690) && took < std::chrono::milliseconds(1200));
        server.join();
        close(listener);
        CHECK_CODE(get("https://localhost:" + std::to_string(port) + "/"), kHttpsConnect);
    }
    // Every child was waited for.
    CHECK(waitpid(-1, nullptr, WNOHANG) == -1);

    if (g_failed == 0) {
        std::error_code ignored;
        std::filesystem::current_path("/", ignored);
        std::filesystem::remove_all(folder, ignored);
    } else {
        std::fprintf(stderr, "files left in %s\n", folder.c_str());
    }
}

} // namespace

extern "C" int solar_test_main()
{
    testParsers();
    testClient();
    testHttps();
    return g_failed;
}
