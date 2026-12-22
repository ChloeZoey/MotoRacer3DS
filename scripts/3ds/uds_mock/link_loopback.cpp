// Desktop loopback test of the 3DS local-wireless transport (runtime/src/net/link_uds.cpp) and the
// session layer (session.cpp) against mock_uds.cpp. One process per console:
//   link_loopback host <seconds> | join <seconds>
// It hosts or finds + joins the session, creates its player, then sends a 60-byte race state every
// 33 ms (best effort, as message 0x66) and a numbered reliable message every 200 ms, and checks that
// the reliable ones from the other side arrive complete and in order. SIGTERM: leaves cleanly
// (exit, through the atexit handlers as the game's exit); SIGUSR1: the wireless switch off (mock).
#include <SDL3/SDL.h>

#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "session.h"
#include "runtime.h"

namespace rt {
void log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fprintf(stderr, "[%6.2f] ", (SDL_GetTicks() - 1000) / 1000.0);
    vfprintf(stderr, fmt, a);
    va_end(a);
}
void log_queued(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fprintf(stderr, "[%6.2f] ", (SDL_GetTicks() - 1000) / 1000.0);
    vfprintf(stderr, fmt, a);
    va_end(a);
}
}  // namespace rt

static std::atomic<bool> quit{false};

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: link_loopback host|join <seconds>\n"); return 2; }
    const bool host = !strcmp(argv[1], "host");
    const uint64_t secs = strtoull(argv[2], nullptr, 10);
    signal(SIGTERM, [](int) { quit = true; });
    const net::Guid app = {0x4d, 0x52, 0x39, 0x37, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    uint32_t me = 0;
    if (host) {
        net::SessionInfo d;
        d.app = app;
        d.name = "MockHost";
        d.max_players = 8;
        if (!net::host_session(d)) { rt::log("RESULT: host_session failed\n"); return 1; }
        if (!net::create_player("HOST", me)) { rt::log("RESULT: create_player failed\n"); return 1; }
    } else {
        std::vector<net::SessionInfo> s;
        for (int i = 0; i < 40 && s.empty(); i++) {
            s = net::find_sessions(app, 700);
            SDL_Delay(100);
        }
        if (s.empty()) { rt::log("RESULT: no session found\n"); return 1; }
        rt::log("found \"%s\" (%zu riders)\n", s[0].name.c_str(), s[0].players.size());
        if (!net::join_session(s[0].instance)) { rt::log("RESULT: join failed\n"); return 1; }
        if (!net::create_player("JOIN", me)) { rt::log("RESULT: create_player failed\n"); return 1; }
    }
    rt::log("player id %08x\n", me);
    const uint64_t end = SDL_GetTicks() + secs * 1000;
    uint64_t next_state = 0, next_rel = 0;
    uint32_t rel_sent = 0, rel_next = 0, states = 0, bad = 0;
    bool lost_host = false;
    while (!quit && SDL_GetTicks() < end) {
        const uint64_t t = SDL_GetTicks();
        if (t >= next_state && net::in_session()) {
            next_state = t + 33;
            uint8_t st[60] = {0x66, 0, 60, 0};
            net::send(me, 0, false, st, sizeof st);
        }
        if (t >= next_rel && net::in_session() && net::players().size() > 1) {
            next_rel = t + 200;
            uint8_t m[8] = {200, 0, 8, 0};
            memcpy(m + 4, &rel_sent, 4);
            if (net::send(me, 0, true, m, sizeof m)) rel_sent++;
        }
        net::Message m;
        while (net::peek(m)) {
            net::pop();
            if (m.system) {
                rt::log("system message 0x%x (player %08x \"%s\")\n", m.sys_type, m.player.id, m.player.name.c_str());
                if (m.sys_type == net::SYS_HOST) lost_host = true;
            } else if (m.data.size() == 60) {
                states++;
            } else if (m.data.size() == 8) {
                uint32_t n;
                memcpy(&n, m.data.data() + 4, 4);
                if (n != rel_next) bad++;
                rel_next = n + 1;
            }
        }
        SDL_Delay(16);
    }
    rt::log("RESULT: %s: states received %u, reliable received %u (%u out of order), reliable sent %u, players now %zu%s\n",
            host ? "host" : "join", states, rel_next, bad, rel_sent, net::players().size(), lost_host ? ", told it is the host" : "");
    return 0;   // exit: link_uds's atexit handler leaves the session (LEAVE to the peers) and ends UDS
}
