// Play Link session layer (docs/notes/31-link-multiplayer.md): what DirectPlay did for the game, on a
// net::Link — sessions (host / find / join), players with names and ids, messages between players
// (acknowledged and in order when asked, else best effort), and the system messages DirectPlay sends
// (a player joined / left, the host left). Host-side data only: runtime/src/net/dplay.cpp turns it
// into the game's IDirectPlay2A.
//
// The host is the hub: clients talk to the host only, the host forwards what is for other clients.
// A worker thread keeps the links alive (acknowledgements, resends, keep-alives) while the game is
// busy (loading a track takes seconds); the game thread's calls take the same lock.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace net {

using Guid = std::array<uint8_t, 16>;

struct PlayerInfo {
    uint32_t id = 0;
    uint16_t node = 0;   // where the player lives
    std::string name;
};

struct SessionInfo {
    Guid instance{}, app{};
    uint32_t flags = 0;   // DPSESSION_* as the game gave them
    uint8_t max_players = 8;
    std::string name;
    std::vector<PlayerInfo> players;
};

// DirectPlay system message types the game reads (DPSYS_*)
constexpr uint32_t SYS_CREATEPLAYER = 0x0003, SYS_DESTROYPLAYER = 0x0005, SYS_SESSIONLOST = 0x0031,
                   SYS_HOST = 0x0101;

struct Message {
    bool system = false;
    uint32_t from = 0, to = 0;     // player ids (to: the local player it is for)
    std::vector<uint8_t> data;     // application data
    uint32_t sys_type = 0;         // system: SYS_*
    PlayerInfo player;             // system: the player created / destroyed
};

bool available();            // the build has a transport
void stop_worker();          // at exit: the background worker thread ends (and is joined on the 3DS)
const char *provider_name(); // its name for the game's connection list

// Sessions of `app` seen lately: scans run in the background; a first call (or one after a pause)
// waits for a scan of about `ms`.
std::vector<SessionInfo> find_sessions(const Guid &app, uint32_t ms);
// An explicit refresh (the session page's X): a scan starts now, and sessions it does not see leave the list
// at once instead of after SEEN_MS.
void refresh_sessions();
bool found_session(const Guid &instance, SessionInfo &out);   // one find_sessions returned

bool host_session(const SessionInfo &desc);   // this machine becomes the host
bool join_session(const Guid &instance);      // one of the last find_sessions (blocks up to ~5 s)
void close_session();
bool in_session();
bool is_host();
SessionInfo current_session();

bool create_player(const std::string &name, uint32_t &id);   // a local player (blocks on a client)
bool destroy_player(uint32_t id);
std::vector<PlayerInfo> players();
bool player_exists(uint32_t id);
uint32_t latency_ms(uint32_t id);   // one way, estimated

// to = 0: every player but `from`. reliable: acknowledged, in order.
bool send(uint32_t from, uint32_t to, bool reliable, const void *data, size_t size);
bool peek(Message &m);   // the next message for a local player (or a system message), kept
void pop();              // drops it
size_t pending();

}  // namespace net
