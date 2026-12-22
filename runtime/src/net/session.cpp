// Play Link session layer: see session.h and docs/notes/31-link-multiplayer.md (the wire format).
#include "session.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <atomic>
#include <cstdlib>
#include <mutex>

#ifdef __3DS__
#include <3ds.h>
#else
#include <thread>
#endif

#include "link.h"
#include "runtime.h"

namespace net {
namespace {

// ---------- wire format ----------
// Every datagram: 'L', version, type, flags (bit 0: reliable, seq valid; bit 1: ack valid), seq, ack
// (u16 little-endian: the last reliable seq received in order from the peer), then the body.
constexpr uint8_t MAGIC = 'L', VERSION = 1;
constexpr size_t HDR = 8;
enum : uint8_t {
    T_ACK = 1, T_JOIN, T_WELCOME, T_REFUSE, T_LEAVE, T_PLAYER_REQ, T_PLAYER_ADD, T_PLAYER_DEL_REQ,
    T_PLAYER_DEL, T_DATA, T_PING, T_PONG
};
constexpr uint8_t F_RELIABLE = 1, F_ACK = 2;

constexpr uint32_t RESEND_MS = 150, PING_MS = 500, TIMEOUT_MS = 10000, JOIN_MS = 6000, CREATE_MS = 5000;
constexpr size_t MAX_UNACKED = 256, MAX_INBOX = 4096;
// EnumSessions: scans run on the worker thread; the game (which asks every frame on its session
// page) gets the last results at once, the first time after a pause it waits for a fresh scan
constexpr uint32_t SEEN_MS = 4000, RESCAN_MS = 1000, ENUM_IDLE_MS = 3000;

struct Writer {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { u8(static_cast<uint8_t>(v)); u8(static_cast<uint8_t>(v >> 8)); }
    void u32(uint32_t v) { u16(static_cast<uint16_t>(v)); u16(static_cast<uint16_t>(v >> 16)); }
    void bytes(const void *p, size_t n) { b.insert(b.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n); }
    void str(const std::string &s, size_t max) {
        const size_t n = std::min(s.size(), max);
        u8(static_cast<uint8_t>(n));
        bytes(s.data(), n);
    }
};

struct Reader {
    const uint8_t *p, *e;
    bool ok = true;
    Reader(const uint8_t *d, size_t n) : p(d), e(d + n) {}
    bool need(size_t n) { if (static_cast<size_t>(e - p) < n) ok = false; return ok; }
    uint8_t u8() { return need(1) ? *p++ : 0; }
    uint16_t u16() { uint16_t v = u8(); return static_cast<uint16_t>(v | u8() << 8); }
    uint32_t u32() { uint32_t v = u16(); return v | static_cast<uint32_t>(u16()) << 16; }
    void bytes(void *d, size_t n) { if (need(n)) { memcpy(d, p, n); p += n; } }
    std::string str() {
        size_t n = u8();
        if (!need(n)) return {};
        std::string s(reinterpret_cast<const char *>(p), n);
        p += n;
        return s;
    }
    size_t left() const { return static_cast<size_t>(e - p); }
};

// Session blob: in the host's advert (compact: names cut, no nodes; fits a UDS beacon) and in WELCOME.
std::vector<uint8_t> encode_session(const SessionInfo &s, bool advert) {
    Writer w;
    w.bytes(s.instance.data(), 16);
    w.bytes(s.app.data(), 16);
    w.u32(s.flags);
    w.u8(s.max_players);
    w.str(s.name, advert ? 23 : 63);
    w.u8(static_cast<uint8_t>(std::min<size_t>(s.players.size(), 16)));
    for (size_t i = 0; i < s.players.size() && i < 16; i++) {
        w.u32(s.players[i].id);
        if (!advert) w.u16(s.players[i].node);
        w.str(s.players[i].name, advert ? 11 : 31);
    }
    return w.b;
}

bool decode_session(Reader &r, SessionInfo &s, bool advert) {
    r.bytes(s.instance.data(), 16);
    r.bytes(s.app.data(), 16);
    s.flags = r.u32();
    s.max_players = r.u8();
    s.name = r.str();
    const int n = r.u8();
    s.players.clear();
    for (int i = 0; i < n && r.ok; i++) {
        PlayerInfo p;
        p.id = r.u32();
        if (!advert) p.node = r.u16();
        p.name = r.str();
        s.players.push_back(p);
    }
    return r.ok;
}

// ---------- per-peer delivery state ----------
struct Pending { uint16_t seq; std::vector<uint8_t> pkt; uint32_t sent; };

struct Peer {
    uint16_t node = 0;
    uint16_t tx_seq = 0;           // next reliable seq to send
    uint16_t rx_next = 0;          // next reliable seq expected
    bool rx_any = false;           // received a reliable one (ack valid)
    bool need_ack = false;
    std::deque<Pending> unacked;
    uint32_t last_heard = 0, last_ping = 0;
    uint32_t rtt = 20;             // ms, smoothed
};

bool seq_le(uint16_t a, uint16_t b) { return static_cast<int16_t>(a - b) <= 0; }

uint32_t now() { return static_cast<uint32_t>(SDL_GetTicks()); }

enum class Role { None, Host, Joining, Client };

struct State {
    std::recursive_mutex mu;
    std::unique_ptr<Link> link;
    bool link_tried = false;
    Role role = Role::None;
    SessionInfo session;                 // the current one (players kept up to date)
    // sessions seen by the background scans (kept SEEN_MS after their last sighting)
    std::vector<SessionInfo> found;
    std::vector<Found> found_links;
    std::vector<uint32_t> found_seen;
    Guid scan_app{};
    bool scanning = false, scan_requested = false;
    bool refresh_requested = false;      // refresh_sessions: the next scan replaces the list (no 4 s grace)
    uint32_t scan_ms = 0, scans_done = 0, scan_done_at = 0, last_enum = 0;
    std::map<uint16_t, Peer> peers;      // host: clients; client: the host (node 1)
    uint16_t my_node = 0;
    std::vector<uint32_t> local;         // local player ids
    std::deque<Message> inbox;
    uint32_t next_id = 0;
    uint32_t next_req = 1;
    std::map<uint32_t, uint32_t> created;   // client: request -> id (0 while waiting)
    bool refused = false, welcomed = false;
    bool worker_on = false;
} st;

void log_hex(const char *what, uint16_t node, size_t n) {
    static const bool on = [] { const char *e = getenv("MOTORACER_NET_LOG"); return e && *e == '1'; }();
    if (on) rt::log_queued("net: %s node %u (%zu bytes)\n", what, node, n);
}

Link *link() {
    if (!st.link_tried) {
        st.link_tried = true;
        st.link = make_link();
    }
    return st.link.get();
}

// Sends one packet to a peer (reliable: queued for resending until acknowledged).
void send_pkt(Peer &p, uint8_t type, const std::vector<uint8_t> &body, bool reliable) {
    std::vector<uint8_t> pkt(HDR);
    pkt[0] = MAGIC;
    pkt[1] = VERSION;
    pkt[2] = type;
    uint8_t flags = 0;
    uint16_t seq = 0;
    if (reliable) {
        flags |= F_RELIABLE;
        seq = p.tx_seq++;
    }
    pkt[4] = static_cast<uint8_t>(seq);
    pkt[5] = static_cast<uint8_t>(seq >> 8);
    pkt.insert(pkt.end(), body.begin(), body.end());
    if (pkt.size() > MAX_DATAGRAM) {
        rt::log_queued("net: packet of %zu bytes dropped (over %zu)\n", pkt.size(), MAX_DATAGRAM);
        return;
    }
    auto stamp_ack = [&](std::vector<uint8_t> &q) {
        q[3] = static_cast<uint8_t>((q[3] & F_RELIABLE) | (p.rx_any ? F_ACK : 0));
        const uint16_t a = static_cast<uint16_t>(p.rx_next - 1);
        q[6] = static_cast<uint8_t>(a);
        q[7] = static_cast<uint8_t>(a >> 8);
    };
    pkt[3] = flags;
    stamp_ack(pkt);
    p.need_ack = false;
    if (reliable) {
        if (p.unacked.size() >= MAX_UNACKED) p.unacked.pop_front();   // peer gone quiet: timeout soon
        p.unacked.push_back({seq, pkt, now()});
    }
    log_hex("send", p.node, pkt.size());
    st.link->send(p.node, pkt.data(), pkt.size());
}

void send_raw(uint16_t node, uint8_t type, const std::vector<uint8_t> &body) {   // before a peer exists
    std::vector<uint8_t> pkt(HDR, 0);
    pkt[0] = MAGIC;
    pkt[1] = VERSION;
    pkt[2] = type;
    pkt.insert(pkt.end(), body.begin(), body.end());
    st.link->send(node, pkt.data(), pkt.size());
}

bool is_local(uint32_t id) { return std::find(st.local.begin(), st.local.end(), id) != st.local.end(); }

PlayerInfo *find_player(uint32_t id) {
    for (auto &p : st.session.players)
        if (p.id == id) return &p;
    return nullptr;
}

void sys_message(uint32_t type, const PlayerInfo &p) {
    Message m;
    m.system = true;
    m.sys_type = type;
    m.player = p;
    m.to = st.local.empty() ? 0 : st.local.front();
    st.inbox.push_back(std::move(m));
}

void deliver_data(uint32_t from, uint32_t to, const uint8_t *d, size_t n) {
    for (uint32_t id : st.local) {
        if (id == from || (to && to != id)) continue;
        Message m;
        m.from = from;
        m.to = id;
        m.data.assign(d, d + n);
        st.inbox.push_back(std::move(m));
    }
    // the game not reading (the HOME Menu, a long load): keep the newest; the race state is sent 30
    // times a second and the game's own protocol resends what it waits for
    if (st.inbox.size() > MAX_INBOX) {
        auto it = std::find_if(st.inbox.begin(), st.inbox.end(), [](const Message &q) { return !q.system; });
        if (it != st.inbox.end()) st.inbox.erase(it);
        static bool logged = false;
        if (!logged) { logged = true; rt::log_queued("net: the game is not reading its messages: the oldest are dropped\n"); }
    }
}

void update_advert() {
    if (st.role == Role::Host) st.link->set_advert(encode_session(st.session, true));
}

std::vector<uint8_t> player_body(uint32_t req, const PlayerInfo &p) {
    Writer w;
    w.u32(req);
    w.u32(p.id);
    w.u16(p.node);
    w.str(p.name, 31);
    return w.b;
}

void host_add_player(const PlayerInfo &p, uint32_t req, uint16_t from_node) {
    st.session.players.push_back(p);
    for (auto &[node, peer] : st.peers)
        send_pkt(peer, T_PLAYER_ADD, player_body(node == from_node ? req : 0, p), true);
    if (p.node != st.my_node) sys_message(SYS_CREATEPLAYER, p);
    update_advert();
}

void host_remove_player(uint32_t id) {
    auto it = std::find_if(st.session.players.begin(), st.session.players.end(), [&](const PlayerInfo &p) { return p.id == id; });
    if (it == st.session.players.end()) return;
    PlayerInfo p = *it;
    st.session.players.erase(it);
    Writer w;
    w.u32(id);
    for (auto &[node, peer] : st.peers) send_pkt(peer, T_PLAYER_DEL, w.b, true);
    if (!is_local(id)) sys_message(SYS_DESTROYPLAYER, p);
    update_advert();
}

void host_drop_node(uint16_t node, const char *why) {
    rt::log_queued("net: node %u left (%s)\n", node, why);
    st.peers.erase(node);
    std::vector<uint32_t> gone;
    for (auto &p : st.session.players)
        if (p.node == node) gone.push_back(p.id);
    for (uint32_t id : gone) host_remove_player(id);
}

// Client: the host is gone. DirectPlay with host migration would make a remaining peer the host;
// here (a star around the host) the remote players leave and this machine is told it is the host
// of what is left, which the game reports.
void client_lost_host(const char *why) {
    rt::log_queued("net: lost the host (%s)\n", why);
    st.peers.clear();
    std::vector<PlayerInfo> gone;
    for (auto &p : st.session.players)
        if (!is_local(p.id)) gone.push_back(p);
    for (auto &p : gone) {
        st.session.players.erase(std::remove_if(st.session.players.begin(), st.session.players.end(),
                                                [&](const PlayerInfo &q) { return q.id == p.id; }),
                                 st.session.players.end());
        sys_message(SYS_DESTROYPLAYER, p);
    }
    Message m;
    m.system = true;
    m.sys_type = SYS_HOST;
    m.to = st.local.empty() ? 0 : st.local.front();
    st.inbox.push_back(m);
    st.role = Role::Host;   // of nobody: no network any more
    st.link->close();
}

// Data relayed by the host keeps the sender's reliability (set by receive() for handle()).
bool g_rx_reliable = false;

// One received packet from `node` (body after the header), past delivery checks.
void handle(uint16_t node, uint8_t type, Reader r) {
    const bool host = st.role == Role::Host;
    switch (type) {
    case T_PING: {
        auto it = st.peers.find(node);
        if (it == st.peers.end()) break;
        Writer w;
        w.u32(r.u32());
        send_pkt(it->second, T_PONG, w.b, false);
        break;
    }
    case T_PONG: {
        auto it = st.peers.find(node);
        if (it == st.peers.end()) break;
        const uint32_t rtt = now() - r.u32();
        if (rtt < 5000) it->second.rtt = (it->second.rtt * 3 + rtt) / 4;
        break;
    }
    case T_DATA: {
        const uint32_t from = r.u32(), to = r.u32();
        if (!r.ok) break;
        const uint8_t *d = r.p;
        const size_t n = r.left();
        if (host) {
            // forward to the clients the message is for (not back to the sender)
            for (auto &[pn, peer] : st.peers) {
                if (pn == node) continue;
                bool wanted = !to;
                if (to)
                    if (PlayerInfo *p = find_player(to)) wanted = p->node == pn;
                if (!wanted) continue;
                Writer w;
                w.u32(from);
                w.u32(to);
                w.bytes(d, n);
                send_pkt(peer, T_DATA, w.b, g_rx_reliable);
            }
        }
        deliver_data(from, to, d, n);
        break;
    }
    case T_PLAYER_REQ:
        if (host) {
            const uint32_t req = r.u32();
            PlayerInfo p;
            p.name = r.str();
            p.node = node;
            p.id = ++st.next_id;
            if (r.ok) host_add_player(p, req, node);
        }
        break;
    case T_PLAYER_ADD:
        if (!host) {
            const uint32_t req = r.u32();
            PlayerInfo p;
            p.id = r.u32();
            p.node = r.u16();
            p.name = r.str();
            if (!r.ok || find_player(p.id)) break;
            st.session.players.push_back(p);
            if (req && st.created.count(req)) {
                st.created[req] = p.id;
                st.local.push_back(p.id);
            } else if (!is_local(p.id)) {
                sys_message(SYS_CREATEPLAYER, p);
            }
        }
        break;
    case T_PLAYER_DEL_REQ:
        if (host) {
            const uint32_t id = r.u32();
            if (PlayerInfo *p = find_player(id); p && p->node == node) host_remove_player(id);
        }
        break;
    case T_PLAYER_DEL:
        if (!host) {
            const uint32_t id = r.u32();
            PlayerInfo *p = find_player(id);
            if (!p) break;
            PlayerInfo copy = *p;
            st.session.players.erase(std::remove_if(st.session.players.begin(), st.session.players.end(),
                                                    [&](const PlayerInfo &q) { return q.id == id; }),
                                     st.session.players.end());
            if (!is_local(id)) sys_message(SYS_DESTROYPLAYER, copy);
            st.local.erase(std::remove(st.local.begin(), st.local.end(), id), st.local.end());
        }
        break;
    case T_LEAVE:
        if (host) host_drop_node(node, "left");
        else if (node == HOST_NODE) client_lost_host("the host closed the session");
        break;
    default: break;
    }
}

void receive(uint16_t node, std::vector<uint8_t> &pkt) {
    if (pkt.size() < HDR || pkt[0] != MAGIC || pkt[1] != VERSION) return;
    const uint8_t type = pkt[2], flags = pkt[3];
    const uint16_t seq = static_cast<uint16_t>(pkt[4] | pkt[5] << 8), ack = static_cast<uint16_t>(pkt[6] | pkt[7] << 8);
    Reader r(pkt.data() + HDR, pkt.size() - HDR);
    log_hex("recv", node, pkt.size());

    // handshake (no peer state yet)
    if (st.role == Role::Host && type == T_JOIN) {
        Guid inst{};
        r.bytes(inst.data(), 16);
        if (!r.ok || inst != st.session.instance) return;
        if (!st.peers.count(node)) {
            const int players = static_cast<int>(st.session.players.size());
            if (static_cast<int>(st.peers.size()) + 1 >= st.session.max_players || players >= st.session.max_players) {
                Writer w;
                w.u8(1);
                send_raw(node, T_REFUSE, w.b);
                return;
            }
            Peer p;
            p.node = node;
            p.last_heard = now();
            st.peers[node] = p;
            rt::log_queued("net: node %u joined\n", node);
        }
        Writer w;
        w.u16(node);
        auto blob = encode_session(st.session, false);
        w.bytes(blob.data(), blob.size());
        send_raw(node, T_WELCOME, w.b);
        return;
    }
    if (st.role == Role::Joining) {
        if (node != HOST_NODE) return;
        if (type == T_WELCOME) {
            const uint16_t mine = r.u16();
            SessionInfo s;
            if (!decode_session(r, s, false)) return;
            st.my_node = mine;
            st.session = s;
            Peer p;
            p.node = HOST_NODE;
            p.last_heard = now();
            st.peers[HOST_NODE] = p;
            st.role = Role::Client;
            st.welcomed = true;
        } else if (type == T_REFUSE) {
            st.refused = true;
        }
        return;
    }
    auto it = st.peers.find(node);
    if (it == st.peers.end()) return;
    Peer &p = it->second;
    p.last_heard = now();
    if (flags & F_ACK)
        while (!p.unacked.empty() && seq_le(p.unacked.front().seq, ack)) p.unacked.pop_front();
    if (type == T_ACK || type == T_WELCOME || type == T_JOIN) return;
    if (flags & F_RELIABLE) {
        if (seq != p.rx_next) {   // a resend we have, or one past a gap (the sender resends in order)
            p.need_ack = true;
            return;
        }
        p.rx_next++;
        p.rx_any = true;
        p.need_ack = true;
    }
    g_rx_reliable = (flags & F_RELIABLE) != 0;
    handle(node, type, r);
}

void pump() {
    Link *l = st.link.get();
    if (!l || st.role == Role::None) return;
    uint16_t node;
    std::vector<uint8_t> pkt;
    for (int i = 0; i < 256 && l->poll(node, pkt); i++) receive(node, pkt);
    if (st.role == Role::Host) {
        while (uint16_t lost = l->lost_node())
            if (st.peers.count(lost)) host_drop_node(lost, "disconnected");
    } else if (st.role == Role::Client && l->lost_node() == HOST_NODE) {
        client_lost_host("disconnected");
        return;
    } else if (st.role == Role::Joining && l->lost_node() == HOST_NODE) {
        st.refused = true;   // join_session gives up
        return;
    }
    const uint32_t t = now();
    std::vector<uint16_t> dead;
    for (auto &[n, p] : st.peers) {
        if (t - p.last_heard > TIMEOUT_MS) { dead.push_back(n); continue; }
        for (auto &u : p.unacked)
            if (t - u.sent >= std::max<uint32_t>(RESEND_MS, p.rtt * 2)) {
                u.sent = t;
                const uint16_t a = static_cast<uint16_t>(p.rx_next - 1);
                u.pkt[3] = static_cast<uint8_t>(F_RELIABLE | (p.rx_any ? F_ACK : 0));
                u.pkt[6] = static_cast<uint8_t>(a);
                u.pkt[7] = static_cast<uint8_t>(a >> 8);
                l->send(n, u.pkt.data(), u.pkt.size());
            }
        if (t - p.last_ping >= PING_MS) {
            p.last_ping = t;
            Writer w;
            w.u32(t);
            send_pkt(p, T_PING, w.b, false);
        }
        if (p.need_ack) send_pkt(p, T_ACK, {}, false);
    }
    for (uint16_t n : dead) {
        if (st.role == Role::Host) host_drop_node(n, "timed out");
        else client_lost_host("timed out");
    }
}

// Merges a scan's results (lock held). purge (an explicit refresh): sessions this scan did not see go now.
void scan_results(const std::vector<Found> &got, bool purge) {
    const uint32_t t = now();
    for (const auto &f : got) {
        Reader r(f.advert.data(), f.advert.size());
        SessionInfo s;
        if (!decode_session(r, s, true) || s.app != st.scan_app) continue;
        size_t i = 0;
        while (i < st.found.size() && st.found[i].instance != s.instance) i++;
        if (i == st.found.size()) {
            st.found.push_back(s);
            st.found_links.push_back(f);
            st.found_seen.push_back(t);
        } else {
            st.found[i] = s;
            st.found_links[i] = f;
            st.found_seen[i] = t;
        }
    }
    for (size_t i = st.found.size(); i-- > 0;)
        if (t - st.found_seen[i] > SEEN_MS || (purge && st.found_seen[i] != t)) {
            st.found.erase(st.found.begin() + static_cast<long>(i));
            st.found_links.erase(st.found_links.begin() + static_cast<long>(i));
            st.found_seen.erase(st.found_seen.begin() + static_cast<long>(i));
        }
}

// Stop request for the worker (exit): set by stop_worker, the worker leaves its loop at the next turn.
std::atomic<bool> worker_stop{false};
#ifdef __3DS__
Thread worker_thread = nullptr;
#endif

#ifdef __3DS__
void worker_main(void *) {
#else
void worker_main() {
#endif
    while (!worker_stop.load(std::memory_order_acquire)) {
        bool scan = false, purge = false;
        uint32_t ms = 0;
        {
            std::lock_guard<std::recursive_mutex> lock(st.mu);
            pump();
            if (st.scan_requested && st.role == Role::None && st.link) {
                st.scan_requested = false;
                st.scanning = scan = true;
                purge = st.refresh_requested;
                st.refresh_requested = false;
                ms = st.scan_ms;
            }
        }
        if (scan) {
            // outside the lock: the link is not used by anything else while no session is open
            // (host_session / join_session wait for the scan to end)
            const auto got = st.link->scan(ms);
            std::lock_guard<std::recursive_mutex> lock(st.mu);
            scan_results(got, purge);
            st.scanning = false;
            st.scan_done_at = now();
            st.scans_done++;
            continue;
        }
        SDL_Delay(4);
    }
}

void start_worker() {
    if (st.worker_on) return;
    st.worker_on = true;
#ifdef __3DS__
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    // New 3DS: the third core; old 3DS: the application core, above the game thread (it mostly sleeps).
    // Joinable: at exit it must be gone before libctru frees the heap its stack is in (stop_worker).
    worker_thread = threadCreate(worker_main, nullptr, 16 * 1024, 0x28, n3ds ? 2 : 0, false);
    if (!worker_thread) worker_thread = threadCreate(worker_main, nullptr, 16 * 1024, 0x28, -2, false);
    atexit([] { stop_worker(); });
#else
    std::thread(worker_main).detach();
#endif
}

void reset_session() {
    st.role = Role::None;
    st.session = SessionInfo{};
    st.peers.clear();
    st.local.clear();
    st.inbox.clear();
    st.created.clear();
    st.my_node = 0;
}

Guid random_guid() {
    Guid g;
    uint64_t x = SDL_GetPerformanceCounter() ^ (static_cast<uint64_t>(now()) << 32) ^ reinterpret_cast<uintptr_t>(&g);
    for (auto &b : g) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        b = static_cast<uint8_t>(x);
    }
    return g;
}

// Waits (pumping) until `done` or `ms` passed; the lock is held by the caller.
template <class F> bool wait_for(F done, uint32_t ms) {
    const uint32_t t0 = now();
    while (!done()) {
        if (now() - t0 > ms) return false;
        pump();
        st.mu.unlock();
        SDL_Delay(5);
        st.mu.lock();
    }
    return true;
}

}  // namespace

// At exit (atexit; also first thing in the local-wireless exit handler, before udsExit): the worker must
// not outlive the program. libctru frees the heap its stack lives in and returns to the Homebrew
// Launcher; a worker still waking every 4 ms then faults on its own stack (owner's crash dump: data abort
// on core 2 in pthread_mutex_lock from worker_main, the fault address just below its stack pointer).
void stop_worker() {
    if (!st.worker_on || worker_stop.exchange(true)) return;
#ifdef __3DS__
    if (worker_thread) {
        // a scan in progress returns within its scan time (~0.7 s)
        if (R_SUCCEEDED(threadJoin(worker_thread, 3000000000ULL))) threadFree(worker_thread);
        else rt::log("net: the worker thread did not stop in 3 s\n");
        worker_thread = nullptr;
    }
#endif
}

bool available() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    return link() != nullptr;
}

const char *provider_name() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    return link() ? link()->name() : "";
}

std::vector<SessionInfo> find_sessions(const Guid &app, uint32_t ms) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (!link() || st.role != Role::None) return {};
    start_worker();
    const uint32_t t = now();
    const bool fresh = st.scan_app != app || !st.scans_done || t - st.last_enum > ENUM_IDLE_MS;
    st.last_enum = t;
    if (st.scan_app != app) {
        st.found.clear();
        st.found_links.clear();
        st.found_seen.clear();
        st.scan_app = app;
    }
    st.scan_ms = ms;
    if (fresh) {
        const uint32_t before = st.scans_done + (st.scanning ? 1 : 0);
        st.scan_requested = true;
        wait_for([&] { return st.scans_done > before; }, ms + 3000);
    } else if (!st.scanning && !st.scan_requested && t - st.scan_done_at >= RESCAN_MS) {
        st.scan_requested = true;
    }
    return st.found;
}

void refresh_sessions() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (!link() || st.role != Role::None || !st.scans_done) return;   // (no scan yet: the first one is under way)
    st.refresh_requested = true;
    st.scan_requested = true;   // at once if the worker is idle, else right after the scan running now
    rt::log("net: session list refresh requested\n");
}

bool found_session(const Guid &instance, SessionInfo &out) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    for (auto &s : st.found)
        if (s.instance == instance) { out = s; return true; }
    return false;
}

bool host_session(const SessionInfo &desc) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (!link() || st.role != Role::None) return false;
    st.scan_requested = false;
    wait_for([] { return !st.scanning; }, 5000);
    reset_session();
    st.session = desc;
    st.session.instance = random_guid();
    st.session.players.clear();
    if (st.session.max_players < 2 || st.session.max_players > 8) st.session.max_players = 8;
    if (!st.link->host(encode_session(st.session, true), st.session.max_players)) return false;
    st.role = Role::Host;
    st.my_node = HOST_NODE;
    st.next_id = 0x4D520000u | (static_cast<uint32_t>(st.session.instance[0]) << 8);
    rt::log("net: hosting \"%s\" (%s, up to %d players)\n", st.session.name.c_str(), st.link->name(), st.session.max_players);
    start_worker();
    return true;
}

bool join_session(const Guid &instance) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (!link() || st.role != Role::None) return false;
    st.scan_requested = false;
    wait_for([] { return !st.scanning; }, 5000);
    size_t i = 0;
    while (i < st.found.size() && st.found[i].instance != instance) i++;
    if (i == st.found.size()) return false;
    reset_session();
    if (!st.link->join(st.found_links[i])) {
        rt::log("net: cannot connect to %s\n", st.found_links[i].where.c_str());
        return false;
    }
    st.role = Role::Joining;
    st.refused = st.welcomed = false;
    start_worker();
    Writer w;
    w.bytes(instance.data(), 16);
    uint32_t last = 0;
    const bool ok = wait_for([&] {
        if (st.welcomed || st.refused) return true;
        if (now() - last > 300) { last = now(); send_raw(HOST_NODE, T_JOIN, w.b); }
        return false;
    }, JOIN_MS);
    if (!ok || !st.welcomed) {
        rt::log("net: joining %s failed (%s)\n", st.found_links[i].where.c_str(), st.refused ? "refused (full) or disconnected" : "no answer");
        st.link->close();
        reset_session();
        return false;
    }
    rt::log("net: joined \"%s\" at %s as node %u\n", st.session.name.c_str(), st.found_links[i].where.c_str(), st.my_node);
    return true;
}

void close_session() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (st.role == Role::None) return;
    for (auto &[n, p] : st.peers) {
        // twice, best effort: the peer times out otherwise
        send_pkt(p, T_LEAVE, {}, false);
        send_pkt(p, T_LEAVE, {}, false);
    }
    if (st.link) st.link->close();
    rt::log("net: session closed\n");
    reset_session();
}

bool in_session() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    return st.role == Role::Host || st.role == Role::Client;
}

bool is_host() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    return st.role == Role::Host;
}

SessionInfo current_session() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    return st.session;
}

bool create_player(const std::string &name, uint32_t &id) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (st.role == Role::Host) {
        if (static_cast<int>(st.session.players.size()) >= st.session.max_players) return false;
        PlayerInfo p;
        p.id = ++st.next_id;
        p.node = HOST_NODE;
        p.name = name;
        st.local.push_back(p.id);
        host_add_player(p, 0, HOST_NODE);
        id = p.id;
        return true;
    }
    if (st.role != Role::Client) return false;
    const uint32_t req = st.next_req++;
    st.created[req] = 0;
    Writer w;
    w.u32(req);
    w.str(name, 31);
    send_pkt(st.peers[HOST_NODE], T_PLAYER_REQ, w.b, true);
    const bool ok = wait_for([&] { return st.created[req] != 0 || st.role != Role::Client; }, CREATE_MS);
    id = st.created[req];
    st.created.erase(req);
    return ok && id;
}

bool destroy_player(uint32_t id) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (!is_local(id)) return false;
    st.local.erase(std::remove(st.local.begin(), st.local.end(), id), st.local.end());
    if (st.role == Role::Host) {
        host_remove_player(id);
    } else if (st.role == Role::Client) {
        Writer w;
        w.u32(id);
        send_pkt(st.peers[HOST_NODE], T_PLAYER_DEL_REQ, w.b, true);
        st.session.players.erase(std::remove_if(st.session.players.begin(), st.session.players.end(),
                                                [&](const PlayerInfo &q) { return q.id == id; }),
                                 st.session.players.end());
    }
    return true;
}

std::vector<PlayerInfo> players() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    return st.session.players;
}

bool player_exists(uint32_t id) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    return find_player(id) != nullptr;
}

uint32_t latency_ms(uint32_t id) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    PlayerInfo *p = find_player(id);
    if (!p || p->node == st.my_node) return 0;
    // a client reaches every player through the host; the host, a client's own link
    const uint16_t via = st.role == Role::Host ? p->node : HOST_NODE;
    auto it = st.peers.find(via);
    uint32_t rtt = it == st.peers.end() ? 20 : it->second.rtt;
    if (st.role == Role::Client && p->node != HOST_NODE) rtt *= 2;   // relayed by the host
    return std::max<uint32_t>(1, rtt / 2);
}

bool send(uint32_t from, uint32_t to, bool reliable, const void *data, size_t size) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (st.role != Role::Host && st.role != Role::Client) return false;
    if (to && !find_player(to)) return false;
    Writer w;
    w.u32(from);
    w.u32(to);
    w.bytes(data, size);
    if (st.role == Role::Client) {
        send_pkt(st.peers[HOST_NODE], T_DATA, w.b, reliable);
    } else {
        for (auto &[n, p] : st.peers) {
            bool wanted = !to;
            if (to)
                if (PlayerInfo *pl = find_player(to)) wanted = pl->node == n;
            if (wanted) send_pkt(p, T_DATA, w.b, reliable);
        }
    }
    // other local players (one per machine in this game: none)
    deliver_data(from, to, static_cast<const uint8_t *>(data), size);
    return true;
}

bool peek(Message &m) {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    pump();
    if (st.inbox.empty()) return false;
    m = st.inbox.front();
    return true;
}

void pop() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    if (!st.inbox.empty()) st.inbox.pop_front();
}

size_t pending() {
    std::lock_guard<std::recursive_mutex> lock(st.mu);
    pump();
    return st.inbox.size();
}

}  // namespace net
