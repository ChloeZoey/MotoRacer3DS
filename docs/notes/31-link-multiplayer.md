# Play Link multiplayer: DirectPlay on our own session layer (started 2026-12-19)

Owner request (low priority): local wireless multiplayer on the 3DS, starting from the game's own
multiplayer mode (Play Link). Status: works on desktop over UDP (two instances on one PC raced each
other). Builds for the 3DS with a local-wireless (UDS) transport, but the 3DS transport has not been
tested yet. Off by default: CMake `-DMOTORACER_LINK=ON`.

## How the game does multiplayer (game.EXE, DirectPlay 2)
- Imports: `DPLAYX` ordinal 1 `DirectPlayCreate` (thunk `0x4b1b52`, called from `0x4542e1`) and
  ordinal 2 `DirectPlayEnumerateA` (`0x4b1b58`, from `0x48689a`). There is no wsock32 and no IPX /
  serial code of its own: everything goes through DirectPlay. Until now the runtime stubbed both
  imports (decision D3 in 04-strategy.md), so Play Link listed no connection on every platform.
- Connection list (page 2, `menu/pageProtocol.cpp`): the enumeration callback `0x486750` keeps up to
  8 service providers (GUID + name, 0x110-byte entries at `0x5f5ac8`) and strips the " for DirectPlay"
  suffix. It skips the modem service provider `44EAA760-CB68-11CF-…` unless the game is started with `-Modem`.
- `DirectPlayCreate(sp guid)`, then `QueryInterface(IID_IDirectPlay2A 9D460580-A822-11CF-960C-0080C7534E82)`
  (`0x4542c0`). The interface is kept in `[0x4dc104]`.
- Methods used (vtable offset): Close 0x10, CreatePlayer 0x18, DestroyPlayer 0x24, EnumPlayers 0x30,
  EnumSessions 0x34, GetPlayerCaps 0x4c, Open 0x60, Receive 0x64, Send 0x68, Release. No groups, no
  session or player data, and no lobby.
  - Session page 7 (Games / Players lists, New game / Join / Back): EnumSessions
    (DPSESSIONDESC2 with the game's application GUID at `0x4dbfb8`, timeout 0, flags AVAILABLE).
    The game calls it on every frame of the page. The callback `0x448fb0` copies up to 64 sessions.
    EnumPlayers(DPENUMPLAYERS_SESSION) on the selected session lists its riders before joining.
  - New game: Open(DPOPEN_CREATE, flags KEEPALIVE | MIGRATEHOST, max 8 players, the session named
    after the player). Join: Open(DPOPEN_JOIN, guidInstance). Then CreatePlayer (DPNAME short name =
    the player's name `0x5161b0`).
  - Lobby page 8: riders, chat messages, track / laps / bike features, Validate (client) / Start
    (host), Disconnect.
- Per-player table at `0x508030` (0x24 bytes per player, 8 entries, DPID at +0x24 from the base
  `0x508054`), `[0x50dbd8]` = player count, `[0x4dbff8]` = this machine hosts, network object
  `[0x50dbdc]` (own DPID at +0x400, receive buffer of 0x400 bytes at +0).
- Messages: `{int16 type, int16 size, …}`.
  - Two send wrappers: `0x454330` sends with flags 0 and `0x454680` with flags 2. In DirectPlay, 2 is
    DPSEND_HIGHPRIORITY, not GUARANTEED.
  - Types 200-214 run the game's own resend-and-acknowledge protocol: up to 5 tries and waits on
    `timeGetTime` (the SYNCHRONISATION… screens).
  - The 0x64-0x6c messages are built by `0x456380`.
  - Receive loop `0x454a10`: Receive(DPRECEIVE_ALL) until DPERR_NOMESSAGES. Application messages go to
    `0x455280`. System messages go to `0x454aa0`, which handles DPSYS_CREATEPLAYERORGROUP (reads
    dpId +8 and the name at +0x20), DESTROYPLAYERORGROUP and DPSYS_HOST. DPSYS_SESSIONLOST is ignored.
- The race (the logic part of the race frame `0x47d660`, so 30 Hz under the fixed step):
  - It is state-based, not lockstep. Each machine simulates its own bike and broadcasts its state in
    message 0x66 (`0x47d85b`), best effort (flags 0).
  - Message 0x66 is 60 bytes (48 without the optional part): position, compressed orientation, speed
    and packed flags. The receive side applies it from `0x457050` (called at `0x47d7f2`).
  - The host also sends 0x66 for every computer-driven bike (slot type 3).
  - So it is about 60 bytes × (1 + computer bikes on the host) per tick at 30 Hz. With 2 players
    and no computer bikes that is about 1.8 KB/s each way. With 8 bikes from the host it is about
    15 KB/s, still small.
  - It tolerates latency: a late or lost state only makes a remote bike lag. The start "GO" is
    latency-compensated: the host reads every player's DPCAPS.dwLatency (GetPlayerCaps,
    `0x455e51` / `0x47dbcc`), sorts the players by it and busy-waits the difference before each
    start message.

## Design (what is implemented)
- `runtime/src/net/dplay.cpp`: the guest-facing DPLAYX. It replaces the stubs in `win32/misc_dlls.cpp`
  (`#ifndef MOTORACER_LINK`).
  - DirectPlayEnumerateA lists one connection: "Local network" (desktop) or "Local wireless" (3DS),
    with our own SP GUID.
  - IDirectPlay (QI only) and IDirectPlay2A implement every method above, plus GetCaps,
    GetMessageCount, GetPlayerName, GetSessionDesc and harmless Set* no-ops. Group methods return
    E_NOTIMPL.
  - System messages are packed the way DirectPlay packs them (name strings in the caller's buffer).
  - Send flags 1 or 2 are delivered reliably and in order. Flags 0 (the race state) are best effort.
  - EnumSessions returns at once from the scan cache (see below), then calls the callback once more
    with DPESC_TIMEDOUT.
- `runtime/src/net/session.{h,cpp}`: what DirectPlay did, on any transport. It is a star around the
  host: clients talk to the host only, and the host forwards and assigns player ids.
  - Packets: an 8-byte header (`'L'`, version 1, type, flags, seq u16, ack u16). Types: ACK, JOIN,
    WELCOME, REFUSE, LEAVE, PLAYER_REQ / ADD / DEL_REQ / DEL, DATA (from, to, payload), PING / PONG.
  - Reliable delivery: per-peer sequence numbers with a cumulative ack, resent after
    max(150 ms, 2×RTT), and only in-order packets are accepted (go-back-N).
  - Keep-alive: a ping every 500 ms (which also measures the latency for GetPlayerCaps), and a 10 s
    timeout. When the host is lost, the client gets DESTROYPLAYER for the remote players, then
    DPSYS_HOST.
  - Host advert (≤ 200 bytes, so it fits a UDS beacon): instance and application GUIDs, flags, max
    players, the session name and the riders (id + name, cut to 23 / 11 characters).
  - Worker thread (desktop: std::thread; 3DS: libctru thread, New 3DS core 2, else core 0, priority
    0x28) pumps the link every 4 ms. It keeps peers alive during multi-second track loads and runs the
    session scans. Scans run in the background: the first EnumSessions after a pause waits about
    700 ms, later ones return the cache, which is refreshed every second. A session is kept 4 s after
    it was last seen.
- `runtime/src/net/link.h`: the transport interface, a star of datagrams. The host is node 1, clients
  are 2 and up, at most 1400 bytes per datagram, and the host's advert is ≤ 200 bytes.
- `link_udp.cpp` (desktop POSIX):
  - The host listens on UDP 47625 (`MOTORACER_NET_PORT`) and answers 'D' discovery packets with its
    advert.
  - Clients send discovery to 255.255.255.255, to 127.0.0.1 and to the hosts in
    `MOTORACER_NET_HOSTS` (`host[:port],…`), from a port of their own.
  - Windows has no backend yet (it would need a winsock version of this file).
- `link_uds.cpp` (3DS):
  - udsInit is called at the first use and udsExit at exit. The wlancommID is `0x4D523937` and there
    is a passphrase. udsCreateNetwork uses data channel 1 and the default receive buffer, and the
    advert goes in udsSetApplicationData.
  - Clients scan with udsScanBeacons in a loop for the scan time, connect as UDSCONTYPE_Client, and
    use udsSendTo / udsPullPacket.
  - The host polls udsGetConnectionStatus every 250 ms for nodes that left.
- `MOTORACER_NET_LOG=1` logs every datagram.

## Tested
- Desktop: two instances on one PC (build/desk, `-DMOTORACER_LINK=ON`, bundled SDL built in a Debian
  container because the host has no X11/Wayland headers). Each instance had its own game folder copy,
  `XDG_STATE_HOME` and `XDG_DATA_HOME`. Driven by MOTORACER_AUTOKEYS; the session and lobby buttons
  were reached with `MOUSE:` plus ENTER. Results:
  - Play Link lists "Local network". The session page of the second instance lists the first one's
    game and rider.
  - Join works. Both lobbies show 2 riders. Validate on the client lights the rider and shows Start
    on the host.
  - Start leads to a 2-player race on Speed Bay. Each screen shows the other rider (POS 1/2 and 2/2,
    the opponent marker). It is still racing 40 s later with no timeouts.
- 3DS: the build with `-DMOTORACER_LINK=ON` compiles cleanly
  (`scripts/3ds/build.sh build/3ds-link -DMOTORACER_LINK=ON`). Azahar, one instance, not in a room,
  keyboard autokeys:
  - Play Link lists "Local wireless", and DirectPlayCreate works.
  - On the session page, udsInit and the background udsScanBeacons run without errors and find
    nothing. The page keeps running (46 fps reported). New game was not tried: the page is
    mouse-only, see 1 below.

## What remains
1. **Menu input on the 3DS.** The session page (7) and the lobby (8) are mouse-driven: the arrow keys
   do not reach New game / Join / the Games list / Validate / Start. The page-7 buttons are
   registered with `0x40bef0` around `0x4498d5`-`0x449ba2`. The lobby is in the `0x44b1c7`-`0x44b76e`
   and `0x44d172`-`0x44d4f7` registration runs.
   - Either give them nav masks, as `game_hook_main_menu_button_nav` does for the main menu
     (18-main-menu-modes.md),
   - or map bottom-screen touches to mouse clicks in the 640x480 menus (noted as an option in
     30-3ds-port.md).
   - Without one of them a 3DS player cannot create or join a game. The lobby's chat needs typed
     text: the swkbd path in host_window.cpp could serve it.
2. **UDS on hardware / two emulators.** It is unverified: UDS timing, how long a udsScanBeacons call
   blocks, and behaviour on sleep / HOME (UDS drops the network on sleep; the session layer then
   times out and the game gets DESTROYPLAYER / DPSYS_HOST).
3. Windows desktop backend (winsock); macOS uses the POSIX file (untested).
4. A 3DS build switch for players (package.sh / docs) once 1 and 2 are done; the default stays OFF
   until then.

## Risks / budget
- CPU: the game's own network work is one 60-byte message per tick plus a Receive loop.
  - Our side per call: a mutex, a non-blocking poll and small copies. The worker thread wakes every
    4 ms for microseconds; on a New 3DS it runs on core 2.
  - The real cost is that a second rider is drawn and simulated as an opponent. That costs less than
    a solo race with computer opponents, which already runs, and Link races can have 0 computer bikes.
  - A busy-wait of up to the latency difference (milliseconds) happens once, at the start.
  - Expect no measurable frame-time change; still to be confirmed on hardware.
- Each console renders only its own race (no split screen), so the 60 fps work applies unchanged.
- Latency: UDS round trips are a few ms to tens of ms. The game was built for LAN / modem latencies
  and only draws remote bikes from their last state, so this should be fine.
- Azahar testing: Azahar emulates local wireless (NWM_UDS) only through a multiplayer room.
  - Two instances must join one room (`azahar-room` dedicated server on localhost, in the flatpak:
    `flatpak run --command=azahar-room org.azahar_emu.Azahar --room-name … --port …`).
  - Each needs a different nickname, so a separate config directory (e.g. `--env=XDG_CONFIG_HOME=…`).
  - Joining a room is GUI-only (Multiplayer → Direct Connect); the Qt client has no command-line option.
  - Two emulators at once also conflicts with the shared one-emulator lock in `scripts/3ds/emu_run.sh`.
  - So a two-console Azahar test is a manual session. Hardware (two consoles) is the realistic test.
