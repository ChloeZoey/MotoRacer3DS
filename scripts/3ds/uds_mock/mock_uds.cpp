// Local wireless simulated over UDP on 127.0.0.1, for the desktop loopback test of link_uds.cpp
// (scripts/3ds/uds_mock/run.sh). Behaves as libctru's UDS calls do for what Play Link uses:
//   - a host on MOCK_UDS_PORT answers beacon scans with its application data;
//   - clients connect with the passphrase and get node ids 2, 3, ...; data frames carry a channel and
//     the source / destination node; the host relays nothing (a star, as UDS between clients and host);
//   - udsGetConnectionStatus: host 6 with the bitmask of the clients heard in the last second,
//     client 9 while the host is heard, else 3 (not connected) for good, as the console does;
//   - SIGUSR1: the wireless switch off (every call fails / the status is 3 from then on).
#include <3ds.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace {
std::recursive_mutex mu;
int sock = -1;
uint16_t host_port = 47710;
volatile sig_atomic_t radio_off = 0;
enum { NONE, HOST, CLIENT } mode = NONE;
bool client_lost = false;
u16 my_node = 0;
u8 channel_ = 0;
std::vector<u8> appdata;
std::string passphrase;
struct Cl { sockaddr_in addr; uint64_t heard; };
std::map<u16, Cl> clients;
sockaddr_in host_addr{};
uint64_t host_heard = 0, last_hb = 0;
struct Frame { u16 src; std::vector<u8> data; };
std::deque<Frame> rx;
const Result ERR = static_cast<Result>(0xC8A14C1B);

uint64_t ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void tx(const sockaddr_in &to, const std::vector<u8> &b) {
    if (radio_off) return;
    sendto(sock, b.data(), b.size(), 0, reinterpret_cast<const sockaddr *>(&to), sizeof to);
}

sockaddr_in local(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    return a;
}

void pump() {
    u8 buf[2048];
    for (;;) {
        sockaddr_in from{};
        socklen_t fl = sizeof from;
        const ssize_t n = recvfrom(sock, buf, sizeof buf, MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &fl);
        if (n <= 0) break;
        if (radio_off) continue;
        const u8 t = buf[0];
        if (mode == HOST) {
            u16 node = 0;
            for (auto &[id, c] : clients)
                if (c.addr.sin_port == from.sin_port) node = id;
            if (t == 'S') {
                std::vector<u8> b{'B', static_cast<u8>(1 + clients.size()), static_cast<u8>(appdata.size())};
                b.insert(b.end(), appdata.begin(), appdata.end());
                tx(from, b);
            } else if (t == 'C') {
                if (std::string(reinterpret_cast<char *>(buf + 1), static_cast<size_t>(n - 1)) != passphrase) { tx(from, {'R'}); continue; }
                if (!node) {
                    node = 2;
                    while (clients.count(node)) node++;
                    clients[node] = {from, ms()};
                    fprintf(stderr, "mock: node %u connected\n", node);
                }
                tx(from, {'A', static_cast<u8>(node), static_cast<u8>(node >> 8)});
            } else if (node && t == 'H') {
                clients[node].heard = ms();
            } else if (node && t == 'X') {
                clients.erase(node);
            } else if (node && t == 'D' && n >= 6) {
                clients[node].heard = ms();
                if (buf[5] == channel_) rx.push_back({node, std::vector<u8>(buf + 6, buf + n)});
            }
        } else if (mode == CLIENT && !client_lost && from.sin_port == host_addr.sin_port) {
            host_heard = ms();
            if (t == 'X') client_lost = true;
            else if (t == 'D' && n >= 6 && buf[5] == channel_) rx.push_back({1, std::vector<u8>(buf + 6, buf + n)});
        }
    }
    const uint64_t t = ms();
    if (mode == HOST) {
        for (auto it = clients.begin(); it != clients.end();)
            if (t - it->second.heard > 1000) { fprintf(stderr, "mock: node %u gone\n", it->first); it = clients.erase(it); }
            else ++it;
    } else if (mode == CLIENT && (t - host_heard > 1000 || radio_off)) {
        client_lost = true;
    }
    if (t - last_hb >= 100) {
        last_hb = t;
        if (mode == HOST) for (auto &[id, c] : clients) tx(c.addr, {'H'});
        if (mode == CLIENT && !client_lost) tx(host_addr, {'H'});
    }
}
}  // namespace

Result udsInit(size_t, const char *) {
    std::lock_guard<std::recursive_mutex> l(mu);
    if (radio_off) return ERR;
    if (const char *p = getenv("MOCK_UDS_PORT")) host_port = static_cast<uint16_t>(atoi(p));
    signal(SIGUSR1, [](int) { radio_off = 1; });
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    return sock < 0 ? ERR : 0;
}
void udsExit() {
    std::lock_guard<std::recursive_mutex> l(mu);
    if (sock >= 0) close(sock);
    sock = -1;
}
void udsGenerateDefaultNetworkStruct(udsNetworkStruct *n, u32 id, u8 id8, u8 max) {
    memset(n, 0, sizeof *n);
    n->initialized_flag = 1;
    n->wlancommID = id;
    n->id8 = id8;
    n->max_nodes = max;
}
Result udsCreateNetwork(const udsNetworkStruct *, const void *pass, size_t ps, udsBindContext *ctx, u8 ch, u32) {
    std::lock_guard<std::recursive_mutex> l(mu);
    if (radio_off) return ERR;
    sockaddr_in a = local(host_port);
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(sock, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) { perror("mock: bind"); return ERR; }
    mode = HOST;
    my_node = 1;
    channel_ = ch;
    passphrase.assign(static_cast<const char *>(pass), ps);
    if (ctx) ctx->BindNodeID = UDS_BROADCAST_NETWORKNODEID;
    return 0;
}
Result udsSetApplicationData(const void *buf, size_t size) {
    std::lock_guard<std::recursive_mutex> l(mu);
    if (mode != HOST || size > 0xC8) return ERR;
    appdata.assign(static_cast<const u8 *>(buf), static_cast<const u8 *>(buf) + size);
    return 0;
}
Result udsScanBeacons(void *, size_t, udsNetworkScanInfo **networks, size_t *total, u32 id, u8, const u8 *, bool connected) {
    *networks = nullptr;
    *total = 0;
    if (radio_off || connected) return ERR;
    u8 buf[512];
    {
        std::lock_guard<std::recursive_mutex> l(mu);
        tx(local(host_port), {'S'});
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(30));   // a scan takes time on the console
    std::lock_guard<std::recursive_mutex> l(mu);
    sockaddr_in from{};
    socklen_t fl = sizeof from;
    const ssize_t n = recvfrom(sock, buf, sizeof buf, MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &fl);
    if (n < 3 || buf[0] != 'B') return 0;
    auto *out = static_cast<udsNetworkScanInfo *>(calloc(1, sizeof(udsNetworkScanInfo)));
    udsNetworkStruct &ns = out->network;
    ns.initialized_flag = 1;
    ns.wlancommID = id;
    memcpy(ns.host_macaddress, "\x40\xd2\x8a\x00\x00\x01", 6);
    ns.total_nodes = buf[1];
    ns.appdata_size = buf[2];
    memcpy(ns.appdata, buf + 3, buf[2]);
    *networks = out;
    *total = 1;
    return 0;
}
Result udsGetNetworkStructApplicationData(const udsNetworkStruct *n, void *buf, size_t size, size_t *actual) {
    const size_t s = n->appdata_size < size ? n->appdata_size : size;
    memcpy(buf, n->appdata, s);
    if (actual) *actual = s;
    return 0;
}
Result udsConnectNetwork(const udsNetworkStruct *, const void *pass, size_t ps, udsBindContext *ctx, u16, udsConnectionType, u8 ch, u32) {
    std::lock_guard<std::recursive_mutex> l(mu);
    if (radio_off) return ERR;
    host_addr = local(host_port);
    std::vector<u8> b{'C'};
    b.insert(b.end(), static_cast<const u8 *>(pass), static_cast<const u8 *>(pass) + ps);
    tx(host_addr, b);
    for (int i = 0; i < 50; i++) {
        u8 r[16];
        sockaddr_in from{};
        socklen_t fl = sizeof from;
        const ssize_t n = recvfrom(sock, r, sizeof r, MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &fl);
        if (n >= 3 && r[0] == 'A') {
            mode = CLIENT;
            my_node = static_cast<u16>(r[1] | r[2] << 8);
            channel_ = ch;
            client_lost = false;
            host_heard = ms();
            if (ctx) ctx->BindNodeID = UDS_BROADCAST_NETWORKNODEID;
            return 0;
        }
        if (n >= 1 && r[0] == 'R') return ERR;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return ERR;
}
Result udsDestroyNetwork() {
    std::lock_guard<std::recursive_mutex> l(mu);
    for (auto &[id, c] : clients) tx(c.addr, {'X'});
    clients.clear();
    mode = NONE;
    return 0;
}
Result udsDisconnectNetwork() {
    std::lock_guard<std::recursive_mutex> l(mu);
    if (mode == CLIENT && !client_lost) tx(host_addr, {'X'});
    mode = NONE;
    return 0;
}
Result udsUnbind(udsBindContext *) { return 0; }
Result udsSendTo(u16 dst, u8 ch, u8, const void *buf, size_t size) {
    std::lock_guard<std::recursive_mutex> l(mu);
    pump();
    if (radio_off || mode == NONE || (mode == CLIENT && client_lost)) return ERR;
    if (size > UDS_DATAFRAME_MAXSIZE) return ERR;
    std::vector<u8> b{'D', static_cast<u8>(my_node), static_cast<u8>(my_node >> 8), static_cast<u8>(dst), static_cast<u8>(dst >> 8), ch};
    b.insert(b.end(), static_cast<const u8 *>(buf), static_cast<const u8 *>(buf) + size);
    if (mode == CLIENT) tx(host_addr, b);
    else for (auto &[id, c] : clients) if (dst == UDS_BROADCAST_NETWORKNODEID || dst == id) tx(c.addr, b);
    return 0;
}
Result udsPullPacket(const udsBindContext *, void *buf, size_t size, size_t *actual, u16 *src) {
    std::lock_guard<std::recursive_mutex> l(mu);
    pump();
    *actual = 0;
    if (src) *src = 0;
    if (rx.empty()) return 0;
    Frame f = std::move(rx.front());
    rx.pop_front();
    const size_t n = f.data.size() < size ? f.data.size() : size;
    memcpy(buf, f.data.data(), n);
    *actual = n;
    if (src) *src = f.src;
    return 0;
}
Result udsGetConnectionStatus(udsConnectionStatus *o) {
    std::lock_guard<std::recursive_mutex> l(mu);
    pump();
    memset(o, 0, sizeof *o);
    if (radio_off) { o->status = 3; return 0; }
    if (mode == HOST) {
        o->status = 6;
        o->cur_NetworkNodeID = 1;
        o->node_bitmask = 1;
        for (auto &[id, c] : clients) o->node_bitmask = static_cast<u16>(o->node_bitmask | 1u << (id - 1));
    } else if (mode == CLIENT) {
        o->status = client_lost ? 3 : 9;
        o->cur_NetworkNodeID = client_lost ? 0 : my_node;
        o->node_bitmask = client_lost ? 0 : static_cast<u16>(1u | 1u << (my_node - 1));
    } else {
        o->status = 3;
    }
    return 0;
}

void aptSetSleepAllowed(bool allowed) { fprintf(stderr, "mock: sleep %s\n", allowed ? "allowed" : "not allowed"); }
Result APT_CheckNew3DS(bool *out) { *out = true; return 0; }
struct MockThread { std::thread t; };
Thread threadCreate(ThreadFunc f, void *arg, size_t, int, int, bool) { return new MockThread{std::thread(f, arg)}; }
Result threadJoin(Thread t, u64) { t->t.join(); return 0; }
void threadFree(Thread t) { delete t; }
