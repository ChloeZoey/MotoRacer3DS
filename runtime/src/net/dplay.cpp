// DPLAYX for Play Link (MOTORACER_LINK; docs/notes/31-link-multiplayer.md): the DirectPlay 2 the game
// uses — DirectPlayEnumerateA lists one connection (the build's transport: local network on desktop,
// local wireless on the 3DS), DirectPlayCreate makes an IDirectPlay the game turns into IDirectPlay2A
// and uses for sessions (EnumSessions / Open), players (CreatePlayer / EnumPlayers / DestroyPlayer /
// GetPlayerCaps) and messages (Send / Receive). The work is net::Session's (session.cpp); this file
// only reads and writes the game's DirectPlay structures in guest memory.
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "com.h"
#include "net/session.h"

using namespace rt;
using namespace dx;

namespace {

constexpr uint32_t DP_OK = 0;
constexpr uint32_t DPERR_ALREADYINITIALIZED = 0x88770005, DPERR_BUFFERTOOSMALL = 0x8877001E,
                   DPERR_CANTCREATEPLAYER = 0x88770046, DPERR_CANTCREATESESSION = 0x8877003C,
                   DPERR_INVALIDPLAYER = 0x88770096, DPERR_NOCONNECTION = 0x887700AA,
                   DPERR_NOMESSAGES = 0x887700BE, DPERR_NOSESSIONS = 0x887700DC, DPERR_UNSUPPORTED = E_NOTIMPL;
constexpr uint32_t DPOPEN_JOIN = 1, DPOPEN_CREATE = 2;
constexpr uint32_t DPSEND_GUARANTEED = 1, DPSEND_HIGHPRIORITY = 2;
constexpr uint32_t DPRECEIVE_PEEK = 8;
constexpr uint32_t DPENUMPLAYERS_LOCAL = 0x8, DPENUMPLAYERS_REMOTE = 0x10, DPENUMPLAYERS_SESSION = 0x80;
constexpr uint32_t DPENUMSESSIONS_AVAILABLE = 1;
constexpr uint32_t DPESC_TIMEDOUT = 1;
constexpr uint32_t DPPLAYERTYPE_PLAYER = 1;
constexpr uint32_t SCAN_MS = 700;   // EnumSessions' default wait (the game passes 0: the provider's)

// The connection's GUID in DirectPlayEnumerate (our own; the game skips only the modem's).
const uint8_t SP_GUID[16] = {0x4c, 0x54, 0x52, 0x4d, 0x44, 0x33, 0x00, 0x53, 0x80, 0x00, 0x4c, 0x49, 0x4e, 0x4b, 0x30, 0x31};
const char *IID_IDirectPlay = "5454E9A0-DB65-11CE-921C-00AA006C4972";
const char *IID_IDirectPlay2A = "9D460580-A822-11CF-960C-0080C7534E82";

struct DPlay : ComObj {
    ~DPlay() override {
        net::close_session();
    }
};

uint32_t vt_dp1 = 0, vt_dp2a = 0;

net::Guid read_raw_guid(uint32_t va) {
    net::Guid g{};
    for (int i = 0; i < 16; i++) g[static_cast<size_t>(i)] = RD8(va + static_cast<uint32_t>(i));
    return g;
}
void write_raw_guid(uint32_t va, const net::Guid &g) {
    for (int i = 0; i < 16; i++) WR8(va + static_cast<uint32_t>(i), g[static_cast<size_t>(i)]);
}

// DPSESSIONDESC2 (0x50 bytes): name at +0x30 points at `name_va`
void write_session_desc(uint32_t va, const net::SessionInfo &s, uint32_t name_va) {
    for (uint32_t i = 0; i < 0x50; i += 4) WR32(va + i, 0);
    WR32(va + 0x00, 0x50);
    WR32(va + 0x04, s.flags);
    write_raw_guid(va + 0x08, s.instance);
    write_raw_guid(va + 0x18, s.app);
    WR32(va + 0x28, s.max_players);
    WR32(va + 0x2c, static_cast<uint32_t>(s.players.size()));
    WR32(va + 0x30, name_va);
}

uint32_t QueryInterface_any(uint32_t self) {
    const Guid iid = read_guid(arg(1));
    const uint32_t out = arg(2);
    ComObj *o = lookup(self);
    if (guid_eq(iid, IID_IDirectPlay2A)) {
        o->refs++;
        WR32(out, expose(o, "IDirectPlay2A", vt_dp2a));
        return S_OK;
    }
    if (guid_eq(iid, IID_IDirectPlay)) {
        o->refs++;
        WR32(out, expose(o, "IDirectPlay", vt_dp1));
        return S_OK;
    }
    log("DirectPlay: QueryInterface %s -> E_NOINTERFACE\n", guid_str(iid).c_str());
    WR32(out, 0);
    return E_NOINTERFACE;
}

COM_METHOD(DP_QueryInterface, 2) { return QueryInterface_any(self); }
COM_METHOD(DP_AddRef, 0) { return add_ref(self); }
COM_METHOD(DP_Release, 0) { return release(self); }

COM_METHOD(DP_Close, 0) {
    log("DirectPlay: Close\n");
    net::close_session();
    return DP_OK;
}

COM_METHOD(DP_CreatePlayer, 6) {
    const uint32_t lpid = arg(1), lpname = arg(2);
    std::string name;
    if (lpname && RD32(lpname + 8)) name = read_cstr(RD32(lpname + 8), 64);
    if (arg(3)) log("DirectPlay: CreatePlayer with an event handle: not signalled\n");
    uint32_t id = 0;
    if (!net::create_player(name, id)) {
        log("DirectPlay: CreatePlayer \"%s\" failed\n", name.c_str());
        return DPERR_CANTCREATEPLAYER;
    }
    WR32(lpid, id);
    log("DirectPlay: CreatePlayer \"%s\" -> 0x%08x\n", name.c_str(), id);
    return DP_OK;
}

COM_METHOD(DP_DestroyPlayer, 1) {
    log("DirectPlay: DestroyPlayer 0x%08x\n", arg(1));
    return net::destroy_player(arg(1)) ? DP_OK : DPERR_INVALIDPLAYER;
}

// EnumPlayersCallback2(DPID, dwPlayerType, LPCDPNAME, dwFlags, lpContext)
uint32_t enum_players(const std::vector<net::PlayerInfo> &list, uint32_t cb, uint32_t ctx, bool session_list) {
    for (const auto &p : list) {
        const uint32_t name = alloc_cstr(p.name);
        const uint32_t dpname = heap_alloc(16, true);
        WR32(dpname, 16);
        WR32(dpname + 8, name);
        WR32(dpname + 12, name);
        const bool local = !session_list && net::latency_ms(p.id) == 0;
        const uint32_t r = guest_call_stdcall(cb, {p.id, DPPLAYERTYPE_PLAYER, dpname,
                                                   local ? DPENUMPLAYERS_LOCAL : DPENUMPLAYERS_REMOTE, ctx});
        heap_free(dpname);
        heap_free(name);
        if (!r) break;
    }
    return DP_OK;
}

COM_METHOD(DP_EnumPlayers, 4) {
    const uint32_t lpguid = arg(1), cb = arg(2), ctx = arg(3), flags = arg(4);
    if (flags & DPENUMPLAYERS_SESSION) {
        net::SessionInfo s;
        if (!lpguid || !net::found_session(read_raw_guid(lpguid), s)) return DPERR_NOSESSIONS;
        return enum_players(s.players, cb, ctx, true);
    }
    if (!net::in_session()) return DPERR_NOCONNECTION;
    return enum_players(net::players(), cb, ctx, false);
}

// EnumSessionsCallback2(LPCDPSESSIONDESC2, LPDWORD lpdwTimeOut, DWORD dwFlags, LPVOID lpContext)
COM_METHOD(DP_EnumSessions, 5) {
    const uint32_t lpsd = arg(1), timeout = arg(2), cb = arg(3), ctx = arg(4), flags = arg(5);
    const net::Guid app = read_raw_guid(lpsd + 0x18);
    const auto found = net::find_sessions(app, timeout ? std::min<uint32_t>(timeout, 3000) : SCAN_MS);
    const uint32_t desc = heap_alloc(0x50, true), lpto = heap_alloc(4, true);
    WR32(lpto, timeout ? timeout : SCAN_MS);
    int shown = 0;
    bool more = true;
    for (const auto &s : found) {
        if ((flags & DPENUMSESSIONS_AVAILABLE) && s.players.size() >= s.max_players) continue;
        const uint32_t name = alloc_cstr(s.name);
        write_session_desc(desc, s, name);
        more = guest_call_stdcall(cb, {desc, lpto, 0, ctx}) != 0;
        heap_free(name);
        shown++;
        if (!more) break;
    }
    if (more) guest_call_stdcall(cb, {0, lpto, DPESC_TIMEDOUT, ctx});
    heap_free(desc);
    heap_free(lpto);
    static int last = -1;
    if (shown != last) log("DirectPlay: EnumSessions -> %d session(s)\n", shown);
    last = shown;
    return DP_OK;
}

void write_caps(uint32_t caps, uint32_t latency) {
    if (!caps) return;
    const uint32_t size = RD32(caps) ? RD32(caps) : 0x28;
    for (uint32_t i = 4; i < size && i < 0x28; i += 4) WR32(caps + i, 0);
    WR32(caps + 0x04, 0);          // dwFlags
    WR32(caps + 0x08, 1024);       // dwMaxBufferSize
    WR32(caps + 0x10, 8);          // dwMaxPlayers
    WR32(caps + 0x14, 20000);      // dwHundredBaud (2 Mbit/s)
    WR32(caps + 0x18, latency);    // dwLatency (ms)
    WR32(caps + 0x1c, 1);          // dwMaxLocalPlayers
    WR32(caps + 0x20, 8);          // dwHeaderLength
    WR32(caps + 0x24, 10000);      // dwTimeout
}

COM_METHOD(DP_GetCaps, 2) {
    write_caps(arg(1), 10);
    return DP_OK;
}

COM_METHOD(DP_GetPlayerCaps, 3) {
    if (!net::player_exists(arg(1))) return DPERR_INVALIDPLAYER;
    write_caps(arg(2), net::latency_ms(arg(1)));
    return DP_OK;
}

COM_METHOD(DP_GetMessageCount, 2) {
    WR32(arg(2), static_cast<uint32_t>(net::pending()));
    return DP_OK;
}

COM_METHOD(DP_GetPlayerName, 3) {
    const uint32_t id = arg(1), data = arg(2), lpsize = arg(3);
    for (const auto &p : net::players()) {
        if (p.id != id) continue;
        const uint32_t need = 16 + 2 * (static_cast<uint32_t>(p.name.size()) + 1);
        if (!data || RD32(lpsize) < need) { WR32(lpsize, need); return DPERR_BUFFERTOOSMALL; }
        const uint32_t s1 = data + 16, s2 = s1 + static_cast<uint32_t>(p.name.size()) + 1;
        WR32(data, 16);
        WR32(data + 4, 0);
        WR32(data + 8, s1);
        WR32(data + 12, s2);
        write_cstr(s1, p.name, static_cast<uint32_t>(p.name.size()) + 1);
        write_cstr(s2, p.name, static_cast<uint32_t>(p.name.size()) + 1);
        WR32(lpsize, need);
        return DP_OK;
    }
    return DPERR_INVALIDPLAYER;
}

COM_METHOD(DP_GetSessionDesc, 2) {
    const uint32_t data = arg(1), lpsize = arg(2);
    if (!net::in_session()) return DPERR_NOCONNECTION;
    const net::SessionInfo s = net::current_session();
    const uint32_t need = 0x50 + static_cast<uint32_t>(s.name.size()) + 1;
    if (!data || RD32(lpsize) < need) { WR32(lpsize, need); return DPERR_BUFFERTOOSMALL; }
    write_session_desc(data, s, data + 0x50);
    write_cstr(data + 0x50, s.name, static_cast<uint32_t>(s.name.size()) + 1);
    WR32(lpsize, need);
    return DP_OK;
}

COM_METHOD(DP_Initialize, 1) { return DPERR_ALREADYINITIALIZED; }

COM_METHOD(DP_Open, 2) {
    const uint32_t lpsd = arg(1), flags = arg(2);
    if (flags & DPOPEN_CREATE) {
        net::SessionInfo s;
        s.flags = RD32(lpsd + 4);
        s.app = read_raw_guid(lpsd + 0x18);
        s.max_players = static_cast<uint8_t>(std::min<uint32_t>(RD32(lpsd + 0x28) ? RD32(lpsd + 0x28) : 8, 8));
        if (RD32(lpsd + 0x30)) s.name = read_cstr(RD32(lpsd + 0x30), 64);
        const bool ok = net::host_session(s);
        log("DirectPlay: Open (create \"%s\", flags 0x%x, max %u) -> %s\n", s.name.c_str(), s.flags, s.max_players, ok ? "ok" : "failed");
        return ok ? DP_OK : DPERR_CANTCREATESESSION;
    }
    if (flags & DPOPEN_JOIN) {
        const bool ok = net::join_session(read_raw_guid(lpsd + 8));
        log("DirectPlay: Open (join) -> %s\n", ok ? "ok" : "failed");
        return ok ? DP_OK : DPERR_NOSESSIONS;
    }
    return E_INVALIDARG;
}

// The system messages the game reads (DPMSG_CREATEPLAYERORGROUP / DESTROYPLAYERORGROUP / HOST),
// packed with their name strings into the caller's buffer as DirectPlay does. Returns the size.
uint32_t system_message(const net::Message &m, uint32_t buf, uint32_t cap, bool write) {
    const std::string &name = m.player.name;
    const uint32_t nlen = static_cast<uint32_t>(name.size()) + 1;
    uint32_t size = 4;
    if (m.sys_type == net::SYS_CREATEPLAYER) size = 0x30 + nlen;
    else if (m.sys_type == net::SYS_DESTROYPLAYER) size = 0x34 + nlen;
    if (!write || cap < size) return size;
    for (uint32_t i = 0; i < size; i++) WR8(buf + i, 0);
    WR32(buf, m.sys_type);
    if (m.sys_type == net::SYS_CREATEPLAYER) {
        WR32(buf + 0x04, DPPLAYERTYPE_PLAYER);
        WR32(buf + 0x08, m.player.id);
        WR32(buf + 0x0c, static_cast<uint32_t>(net::players().size()));
        WR32(buf + 0x18, 16);              // DPNAME
        WR32(buf + 0x20, buf + 0x30);      // short name
        WR32(buf + 0x24, buf + 0x30);      // long name
        write_cstr(buf + 0x30, name, nlen);
    } else if (m.sys_type == net::SYS_DESTROYPLAYER) {
        WR32(buf + 0x04, DPPLAYERTYPE_PLAYER);
        WR32(buf + 0x08, m.player.id);
        WR32(buf + 0x1c, 16);              // DPNAME (DirectPlay 3's fields)
        WR32(buf + 0x24, buf + 0x34);
        WR32(buf + 0x28, buf + 0x34);
        write_cstr(buf + 0x34, name, nlen);
    }
    return size;
}

COM_METHOD(DP_Receive, 5) {
    const uint32_t lpfrom = arg(1), lpto = arg(2), flags = arg(3), data = arg(4), lpsize = arg(5);
    net::Message m;
    if (!net::peek(m)) return DPERR_NOMESSAGES;
    const uint32_t cap = lpsize ? RD32(lpsize) : 0;
    const uint32_t size = m.system ? system_message(m, data, cap, false) : static_cast<uint32_t>(m.data.size());
    if (!data || cap < size) {
        if (lpsize) WR32(lpsize, size);
        return DPERR_BUFFERTOOSMALL;
    }
    if (m.system) system_message(m, data, cap, true);
    else if (size) memcpy(host_ptr(data), m.data.data(), size);
    if (lpfrom) WR32(lpfrom, m.system ? 0 : m.from);
    if (lpto) WR32(lpto, m.to);
    WR32(lpsize, size);
    if (!(flags & DPRECEIVE_PEEK)) net::pop();
    return DP_OK;
}

COM_METHOD(DP_Send, 5) {
    const uint32_t from = arg(1), to = arg(2), flags = arg(3), data = arg(4), size = arg(5);
    if (!net::in_session()) return DPERR_NOCONNECTION;
    // The game's "important" sends use DPSEND_HIGHPRIORITY (2) and it resends some itself: both
    // that and DPSEND_GUARANTEED are delivered acknowledged and in order; the race state (0) is
    // best effort, as the game meant it.
    const bool reliable = flags & (DPSEND_GUARANTEED | DPSEND_HIGHPRIORITY);
    std::vector<uint8_t> buf(size);
    if (size) memcpy(buf.data(), host_ptr(data), size);
    return net::send(from, to, reliable, buf.data(), buf.size()) ? DP_OK : DPERR_INVALIDPLAYER;
}

COM_METHOD(DP_Unsupported0, 0) { log("DirectPlay: unsupported method\n"); return DPERR_UNSUPPORTED; }
COM_METHOD(DP_Unsupported1, 1) { log("DirectPlay: unsupported method\n"); return DPERR_UNSUPPORTED; }
COM_METHOD(DP_Unsupported2, 2) { log("DirectPlay: unsupported method\n"); return DPERR_UNSUPPORTED; }
COM_METHOD(DP_Unsupported3, 3) { log("DirectPlay: unsupported method\n"); return DPERR_UNSUPPORTED; }
COM_METHOD(DP_Unsupported4, 4) { log("DirectPlay: unsupported method\n"); return DPERR_UNSUPPORTED; }
COM_METHOD(DP_Unsupported5, 5) { log("DirectPlay: unsupported method\n"); return DPERR_UNSUPPORTED; }
COM_METHOD(DP_SetOk2, 2) { return DP_OK; }
COM_METHOD(DP_SetOk3, 3) { return DP_OK; }
COM_METHOD(DP_SetOk4, 4) { return DP_OK; }

void init_vtables() {
    if (vt_dp1) return;
    // IDirectPlay (DirectX 3): the game only asks it for IDirectPlay2A
    vt_dp1 = make_vtable("IDirectPlay", {DP_QueryInterface, DP_AddRef, DP_Release}, 32);
    vt_dp2a = make_vtable("IDirectPlay2A",
                          {DP_QueryInterface, DP_AddRef, DP_Release,
                           DP_Unsupported2,     // AddPlayerToGroup
                           DP_Close,
                           DP_Unsupported5,     // CreateGroup
                           DP_CreatePlayer,
                           DP_Unsupported2,     // DeletePlayerFromGroup
                           DP_Unsupported1,     // DestroyGroup
                           DP_DestroyPlayer,
                           DP_Unsupported5,     // EnumGroupPlayers
                           DP_Unsupported4,     // EnumGroups
                           DP_EnumPlayers, DP_EnumSessions, DP_GetCaps,
                           DP_Unsupported4,     // GetGroupData
                           DP_Unsupported3,     // GetGroupName
                           DP_GetMessageCount,
                           DP_Unsupported3,     // GetPlayerAddress
                           DP_GetPlayerCaps,
                           DP_Unsupported4,     // GetPlayerData
                           DP_GetPlayerName, DP_GetSessionDesc, DP_Initialize, DP_Open, DP_Receive, DP_Send,
                           DP_SetOk4,           // SetGroupData
                           DP_SetOk3,           // SetGroupName
                           DP_SetOk4,           // SetPlayerData
                           DP_SetOk3,           // SetPlayerName
                           DP_SetOk2},          // SetSessionDesc
                          32);
    (void)DP_Unsupported0;
}

}  // namespace

// DirectPlayCreate(LPGUID lpGUIDSP, LPDIRECTPLAY *lplpDP, IUnknown *pUnk)
STDCALL(DPLAYX, ord1, 3) {
    const uint32_t lpguid = arg(0), out = arg(1);
    if (!net::available() || !lpguid) {
        log("DirectPlayCreate -> unavailable\n");
        return E_FAIL;
    }
    for (int i = 0; i < 16; i++)
        if (RD8(lpguid + static_cast<uint32_t>(i)) != SP_GUID[i]) {
            log("DirectPlayCreate: unknown connection %s\n", guid_str(read_guid(lpguid)).c_str());
            return E_FAIL;
        }
    init_vtables();
    auto *dp = new DPlay;
    WR32(out, expose(dp, "IDirectPlay", vt_dp1));
    log("DirectPlayCreate (%s) -> 0x%08x\n", net::provider_name(), RD32(out));
    return S_OK;
}

// DirectPlayEnumerateA(LPDPENUMDPCALLBACKA, LPVOID): callback(LPGUID, LPSTR, DWORD major, DWORD minor, LPVOID)
STDCALL(DPLAYX, ord2, 2) {
    const uint32_t cb = arg(0), ctx = arg(1);
    if (!net::available()) {
        log("DirectPlayEnumerate -> none (no transport)\n");
        return 0;
    }
    const uint32_t guid = heap_alloc(16);
    for (int i = 0; i < 16; i++) WR8(guid + static_cast<uint32_t>(i), SP_GUID[i]);
    const uint32_t name = alloc_cstr(net::provider_name());
    log("DirectPlayEnumerate -> \"%s\"\n", net::provider_name());
    guest_call_stdcall(cb, {guid, name, 5, 0, ctx});
    // the game keeps the GUID it copied; the name it copies too
    heap_free(name);
    heap_free(guid);
    return 0;
}
