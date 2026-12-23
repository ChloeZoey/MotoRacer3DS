# Play Link multiplayer: DirectPlay on our own session layer (started 2026-12-19)

Owner request (low priority): local wireless multiplayer on the 3DS, starting from the game's own
multiplayer mode (Play Link). Status: works on desktop over UDP (two instances on one PC raced each
other), with the mouse or only a controller / the keyboard. The 3DS build has a local-wireless (UDS)
transport and controller navigation; two Azahar instances in a local room host, join and race each other
(`scripts/3ds/link_test.sh`, 2026-12-22); still untested on two consoles.
CMake `MOTORACER_LINK`: on by default for the 3DS, off elsewhere (`-DMOTORACER_LINK=ON`).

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
    The game calls it every SESSIONS REFRESH RATE seconds (Options, `[0x4dc044]`, 0-30; next time in
    `[0x53f550]`), and with the rate at 0 only when its Refresh button (`[0x504bc0]`, shown only then)
    is clicked (corrected 2026-12-22: not every frame). A failed EnumSessions goes back to page 2. The callback `0x448fb0` copies up to 64 sessions.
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
    nothing. The page keeps running (46 fps reported). New game: see "Tested (navigation and chat)"
    below (the page was mouse-only then).

## Controller navigation and chat (2026-12-19)
- How the menus take keys: the menu object `[0x4dc0c4]` holds the page's items (count +0x40, 0x58 bytes
  each from +0x44: shortcut key +0x54, type +0x58 (2 = sprite button, 1 = text), sprite +0x64, x / y
  +0x78 / +0x7c (-1: the sprite's own position), nav mask +0x84). Cursor +0x10, activated item +0x18,
  mouse mode +4 (the hover hit test 0x40c0c0 sets the cursor; any key but Shift / Ctrl clears it, a
  WM_MOUSEMOVE sets it). Key handler 0x40a0f0: a shortcut match activates that item at once; arrows
  follow the cursor item's mask (0xff = stay; with no cursor, any arrow picks item 0); Enter / Space
  activate the cursor item; Tab steps through all items. Pages re-register every item on every frame.
- Session page 7 (per frame 0x449680), items: 0 Back (Esc), 1 New game, 2 Join (with a game listed),
  then with 2+ games the list's scroll arrows (shortcuts Up / Down: they select the next / previous
  game), the scroll bar (8+ games), the 8 rows of the Games list (shortcuts VK_NUMPAD1-8; a click on a
  row selects game `[0x5409b8]` + row into `[0x4e9104]`), and Refresh (`[0x504bc0]`) when
  `[0x4dc044]` = 0. The game's masks: Back ↔ New game, Join and the rows → Back / Join only, so the
  arrows never reached Join or the list (and with 2+ games Up / Down were taken by the scroll arrows).
- Lobby page 8 (per frame 0x44aee0): 0 Disconnect (Esc), client: 1 Validate / Unvalidate
  (`[0x5049cc]` / `[0x5049d0]`), the 8 rider rows (a click on the own row switches its ready light, the
  host's click on an empty / computer slot cycles it), the mode bar, A-T, the Features / laps / track
  arrows, Reverse / Pocket toggles when unlocked, and the host's Start (`[0x5049b0]`, once every rider
  is ready). Every mask was 0xffffffff.
- Chat (0x44c4fc): the last WM_CHAR (`0x51be90`) goes to the player's line only while the pointer
  (`0x519fe8` / `0x519fea`, int16) is over the Messages panel (x 47-606, y 41-225) and the menu is in
  keyboard mode. It is a live line per rider, shown in that rider's row on every machine as it is typed
  (each character is sent, 0x456ef0); Backspace deletes, Enter clears the line.
- What the runtime does (`runtime/src/game/menu_nav.cpp`, `game_hook_link_menu_nav` at 0x449bba and
  0x44b796, after the registrations, before the hit test):
  - Each item's mask becomes its nearest neighbour on screen per direction (centres clearly that way,
    score = gap that way + 3x the gap across + a little of the centre offset). Works with every input
    that sends arrows: D-pad / stick on desktop pads, the 3DS and the PSP, and the keyboard.
  - Session page: empty rows are skipped; Up / Down are no longer the scroll arrows' shortcuts; the
    cursor on a row selects that game (its riders show on the right), as a click does.
  - Both pages open in keyboard mode with a cursor: Join, else New game; in the lobby Start, Validate,
    else the player's own row (A = ready light). Never Back / Disconnect (A would leave). When Start
    appears and the host's cursor is on its own row, the cursor moves to Start. Moving the mouse gives
    the mouse back its hover.
  - Lobby chat (3DS): Y opens the system keyboard ("Message to the other riders", 48 characters);
    printable ASCII is fed one character per frame from the hook (Enter first, so it replaces the
    line), with the pointer parked over the Messages panel and put back after. Desktop: type with the
    pointer over the panel (the game's own way); `MOTORACER_SWKBD_TEXT` (dev) stands in for the 3DS
    keyboard on Y there too.
  - `MOTORACER_MENU_DUMP=1` (dev) logs the items (box, shortcut, mask) and every cursor change.
- Touch: since 2026-12-22 the bottom screen shows the page in the menus (MIRROR, the default) or its
  items as tiles (TOUCH PANEL), and a tap is a mouse click; a tap on the lobby's Messages panel opens the
  keyboard as Y does (docs/notes/30-3ds-port.md, "Menus: every page by button, the bottom screen and
  touch"). The D-pad still covers every item.

## Tested (navigation and chat)
- Desktop, two instances (UDP), pad buttons only (autokeys `PAD:`) from the intro to the race: A hosts
  (cursor on New game), B's session page lists the game with the cursor on Join, A joins; B's lobby
  opens on Validate, A validates; on A Start appears and takes the cursor, A starts; both race Speed
  Bay (POS 1/2 and 2/2, each sees the other). Chat: Y with the dev text on each, each line shows in
  its rider's row on both screens. D-pad moves checked in the cursor log (New game ↔ Back, Join up /
  down / left / right, rider rows, lobby arrows).
- 3DS, one Azahar (no room), `MOTORACER_FAKE_HID` only: Play Link → Local wireless → session page
  (cursor on New game; RIGHT → Back, LEFT → New game), A: `net: local wireless network up (8 nodes)`,
  hosting, lobby. Y with `MOTORACER_SWKBD_TEXT`: "3DS here" in the host's row; D-pad moves the
  highlight over the rows and the mode bar. Joining needs a second console (or two Azahars in a room).

## Handheld fixes (2026-12-19)
- The connection page put the game in its windowed mode after `DirectPlayCreate` for any provider but
  IPX, and the session pages while waiting for DirectPlay; saved to CONFIG.BPT, every later 3DS start was
  a small letterboxed race with menus shifted down. The handhelds keep fullscreen (docs/notes/30-3ds-port.md,
  "The game's windowed mode").
- The session worker thread is joined at exit (it faulted on its freed stack after the game quit: the
  owner's crash dump); the UDS atexit handler stops it before `udsExit`.

## 3DS: straight to the games page, refresh (2026-12-22)
Owner: "Play Link does not have a refresh or search button", "Play Link should go directly to the
session menu".
- Direct (3DS only, `menu_nav.cpp`): the 3DS lists one provider, so the main menu's Link (its page
  change at 0x442e4c, `game_hook_main_menu_page`) does what the connection page does when its entry is
  chosen — the page's set-up 0x486860 (releases an old DirectPlay object, DirectPlayEnumerateA once),
  DirectPlayCreate for entry 0 (0x4542c0(0x5f5ac8, &[0x4dc104])), `[0x4dbcf8]` = 1 — and opens page 7
  instead of 2 (log `play link: one provider (Local wireless) -> straight to the session page`). With
  another provider count or a failure the connection page opens as before. The session page's ways back
  to page 2 (Back 0x449db8, failed EnumSessions 0x4497a3 / 0x449f5f; `game_hook_session_back`) release
  the DirectPlay object and go to the main menu (3).
- Refresh: while the session page is open the game asks at least every second (`[0x53f550]` clamped to
  now + 1 s; a PC's CONFIG.BPT has 5+ s), so with the background scans (`RESCAN_MS` 1 s, `SEEN_MS` 4 s)
  a new host shows within ~1-2 s and a closed one goes within ~2-5 s. X (`game::menu_button`, every
  pad) refreshes at once: `net::refresh_sessions()` requests a scan whose result replaces the list
  (sessions it did not see go now, no 4 s grace) and the game asks again 0.8 s later; with the rate at
  0 X clicks the game's Refresh button instead. The 3DS shows "X : REFRESH" in the page header.
  `session page: N game(s) listed (at T ms)` is logged when the count changes. A game that shows up
  while the cursor still rests on New game (where an empty list puts it) moves the cursor to Join, as
  when the page opens with a game listed (before, the cursor stayed on New game and A hosted a second
  game).
- Desktop test (two instances over UDP, pad autokeys; each instance's game folder needs the CD tracks
  (*.wav, symlinks do), else the game's CD check 0x442740 sends New game through the select-mode pages
  and no session is created): B waits on the games page; A hosts at B's ~66 s -> B lists it at 66.97 s;
  A disconnects at ~86.8 s and B presses X right after -> 0 games at 87.66 s; A hosts again -> B lists
  it at 99.7 s. Without X: hosted ~66 s -> listed 67.0 s; disconnected ~86.8 s -> gone at 89.1 s.
  End to end after these changes: B waits on the games page, A hosts (listed on B 68.5 s), B's cursor
  goes to Join, A on B joins (`joined "DSI" ... as node 2`), A on B validates, A on the host starts:
  both run the race (`race setup 1`, 1801 logic steps on B).

## Local wireless: two emulators, a mock, and a review against libctru (2026-12-22)
### Two Azahar instances in one room (`scripts/3ds/link_test.sh`)
- Azahar emulates UDS only between instances in a multiplayer room. The script starts a private room
  (`azahar-room` from the flatpak, 127.0.0.1:24873, stdin held open: it quits on "Q") and two instances,
  "host" and "join", each with its own folders under `~/.cache/motoracer-linktest/<who>`:
  - `flatpak run --env=XDG_CONFIG_HOME=…` does not work: flatpak sets the XDG variables itself (that
    first try ran with the player's config). What works: `--filesystem=<dir> --command=sh … -c "export
    XDG_CONFIG_HOME=… XDG_DATA_HOME=… XDG_CACHE_HOME=… XDG_STATE_HOME=…; exec azahar -w <3dsx>"`.
  - qt-config.ini: a copy of the player's (no first-start questions) with `Multiplayer\nickname` /
    `ip` / `port` in [UI]; the SD card: a reflinked copy of the staged game (saves included), the
    dspfirm, the 3dsx and an env.txt with the instance's `MOTORACER_FAKE_HID` script.
- Joining the room is GUI-only (no command-line option, no join-at-start setting), and there is no
  xdotool / ydotool (Wayland). `scripts/3ds/azahar_ctl.py` drives the instance through the accessibility
  bus instead: Qt exports its widgets over AT-SPI with `QT_LINUX_ACCESSIBILITY_ALWAYS_ON=1`, so it presses
  Multiplayer > Direct Connect to Room, fills address / port / nickname and presses Connect, with no key
  or mouse injection and no focus needed. Each step runs in a fresh process: a running pyatspi client
  keeps its first view of the application list and of each window's children. Instances are told apart
  by the a11y id that appeared after each start (the flatpak D-Bus proxy's pid). Both are in the room
  about 11 s after the first start.
- Screenshots: `SHOTS="sec …"` becomes `MOTORACER_3DS_SHOT` (exact top / bottom dumps, converted to
  PNG); spectacle only catches the focused window, and Azahar's own Capture Screenshot saved nothing.
- `EVENTS="sec:who:action"`: `leave` (Leave Room: the console's wireless switched off), `pause` /
  `resume` (the console stops), `kill` (switched off). The shared emulator lock is held throughout.
- Menu path (Azahar timings in the script header). Before the straight-to-the-session-page change the
  connection page opened in mouse mode with nothing selected, so A alone did nothing there (a D-pad
  press selected "Local wireless" first); the script now follows the direct path.
- Result (build 934058a): host "DSI" and client "DSIB". Session page: the client lists the host's game
  and its rider within the first scan; Join: `net: joined "DSI" at 58:bd:a3:86:69:a8 as node 2`, host
  `net: node 2 joined`; both lobbies list both riders; Validate lights the client's rider; Start
  appears on the host and starts a 2-player Speed Bay race on both (each draws the other bike with its
  name tag, the client ahead after holding the throttle 5 s earlier). No timeouts, no resends logged.
- One console gone mid-race (the race about 30 s in, both holding the throttle):
  - host killed (switched off): the client logs `net: lost the host (timed out)` 10 s later; the game
    shows "YOU ARE THE NEW SERVER / PLAYER DSI HAS LEFT GAME" and the race goes on alone (POS 1/1).
  - client's wireless off (Leave Room on it): host `net: node 2 left (timed out)`, client `net: lost the
    host (timed out)`; both race on alone.
  - client paused 20 s (a console that stops; the closest Azahar has to sleep): the host drops it after
    10 s; on resume the client reports the host lost at once; both race on, nothing hangs.
  - In all three the 10 s keep-alive did it: Azahar's NWM keeps reporting the connection (status 6 / 9,
    same bitmask) when a room member vanishes or leaves the room, so the new status checks are not
    exercised in Azahar; the mock below covers them, and on a console they should end it within 0.25 s.
- Again after rebasing on the straight-to-the-session-page / refresh change (build bce443b + 3ef8324):
  `play link: one provider (Local wireless) -> straight to the session page` on both, the client lists the
  host's game 12 s after the host reached the page (it hosted 3-4 s before), its cursor goes to Join, join,
  validate, start, 2-player race; the client killed 30 s into the race: host `net: node 2 left (timed
  out)`, "PLAYER ABCB HAS LEFT GAME", POS 1/1, the race goes on.

### Mock UDS loopback (`scripts/3ds/uds_mock/run.sh`, desktop, seconds)
- `link_uds.cpp` and `session.cpp` compiled unchanged for the desktop against `fake/3ds.h` (libctru's
  UDS structs and constants) and `mock_uds.cpp`: beacons, connect with passphrase, node ids 2.., data
  frames with channel and source node, `udsGetConnectionStatus` (host 6 + bitmask of clients heard in
  the last second; client 9, else 3 for good), SIGUSR1 = the wireless switch off. Two processes
  (`link_loopback host|join`) send a 60-byte state every 33 ms and a numbered reliable message every
  200 ms and check order.
- Every scenario passes: clean leave (host: `node 2 left (left)` + DESTROYPLAYER at once); client
  killed (host: `node 2 left (disconnected)` 1.5 s later); client wireless off (client: `lost the host
  (disconnected)` + DESTROYPLAYER + DPSYS_HOST within 0.25 s, host drops it 1.5 s later); host wireless
  off and host killed (client: lost the host about 1 s later). Reliable messages: all, in order.

### Review against libctru's uds.h, and what changed
- Fixed: the client never looked at its connection, so a host that left without LEAVE (switched off,
  out of range, its wireless switched off) and the client's own wireless switch were only noticed by the
  10 s keep-alive timeout. Both sides now poll `udsGetConnectionStatus` every 250 ms (status 6 host /
  9 client; 3 = not connected): a client returns HOST_NODE from `lost_node()` and the session reports
  the host lost at once; a host whose network ends (its wireless switched off) drops every client once
  (`net: local wireless network gone (status …)`). The mock found a log line repeated every 250 ms after
  that: now once.
- Fixed: sleep. NWM ends the network when the console sleeps. Sleep is now not allowed while a network
  is up (`aptSetSleepAllowed(false)` at create / connect, back on at close), as DS / 3DS games do in local
  play: closing the lid keeps the session. If the system sleeps anyway (battery), the status poll ends
  the session on wake-up.
- HOME Menu: the network stays up while the application is suspended; the worker thread keeps acks and
  pings going. The game thread is stopped, so its inbox grows: it is now capped (4096 messages, the
  oldest non-system ones dropped, logged once). Not testable in Azahar (no HOME Menu for a 3dsx without
  system files); `pause` / `resume` is the closest (everything stops, see above).
- Exit (also HOME > Close): the exit handler now leaves the session (LEAVE to the peers) before
  `udsExit`, so the others hear it at once.
- Scans: the scan loop called `udsScanBeacons` back to back for its 700 ms; it now waits up to 100 ms
  between calls (for an implementation that returns at once). Scan errors are logged (4 times), and so are
  the first 3 calls' durations and each host's first beacon (`net: udsScanBeacons took N ms`, `net: first
  beacon from <mac> (scan call N, M ms since the first)`), for the Games list's delay on consoles. Azahar:
  a call blocks 300 ms. There the client listed the host 12 s (game time) after its own page opened, but
  the host had only just created its network: its Azahar log shows the create (`SetProbeResponseParam`)
  15 s (wall) after its page opened, for a New game press 3 s (game time) after it, so the emulators ran
  slowly there; the beacon came in the first scan after the create, as far as the two clocks can be
  matched.
- Connect: the 5 tries now wait 100 ms between them.
- Checked and kept: data channel 1 (non-zero), `UDS_DEFAULT_RECVBUFSIZE` 0x2E30 in a 0x3000 shared block,
  datagrams ≤ 1400 < `UDS_DATAFRAME_MAXSIZE` (0x5C6; the game's largest message 0x400 + 16 bytes of
  headers), advert ≤ 190 < 0xC8, `connected=false` for scans outside a network, the bind with
  `UDS_BROADCAST_NETWORKNODEID` (receives from every node), node ids (bitmask bit n = node n+1),
  `udsDestroyNetwork` / `udsDisconnectNetwork` before `udsUnbind`, and `UDS_CHECK_SENDTO_FATALERROR`
  (0xC86113F0 is not fatal: the frame is just not sent).
- Wireless off before Play Link: a failing `udsInit`, `udsCreateNetwork` or `udsScanBeacons` is logged;
  the session page then stays empty and New game fails (Open returns an error to the game). What the
  game shows for that, and which of the calls fails on a console, is untested.

## Race speed in the two-emulator test (QA R8, 2026-12-22)
QA: in `link_test.sh` races with "ZR held on both" the bikes crept at 2-3 units per fixed step in 2nd
gear (a single race with A / ZR: ~150 with the warp), the map dot barely moved in 55 s.
- Cause: the test, not the game or the port. The default `HOST_HID` / `JOIN_HID` scripts ended with
  `+ZR`, and `MOTORACER_FAKE_HID` gave the real HID state back as soon as its script ended, so ZR was
  let go in the same poll (`input: fake HID +ZR` and `script done` on consecutive lines). The host's two
  A taps in the race (its Start presses) were all the throttle it got, hence the slow roll; the client
  had none. The single-race test holds ZR with `+ZR 45000 -ZR`, so it never showed.
- Ruled out with a per-step dump of the race state (dev patch, not kept): the game's network race
  simulates the own bike from the pad like a single race. `0x47e12a` (the bike loop in a network race,
  `[0x4dbffc]` = 0) steps the bike whose slot holds the own DPID (`0x457050`) with its inputs
  (`0x45d540`, player step since its +8 flag is set at `0x47c094`), the host also its computer bikes, and
  every other bike from the received states (`0x45e940`). Host: own slot 1, `[0x4ea4c0]` = `[0x4dc0fc]` =
  `[0x508834]` = 1, bike 1 controller type 2 (JOYSTICK) and joystick 0, so `0x4116f0` reads the pad for it
  (`0x411b30`); client: the same with slot 2. Bike count `[0x509bac]` = 3. The 30 Hz step gate runs as in
  single races (one input read and one state message 0x66 per step): there is no lockstep wait. The
  joystick state (`0x51bd04`) stayed 0 after `+ZR`: no button reached `joyGetPosEx`.
- Fix (`sdl_3ds.cpp`): a fake-HID script that ends with buttons (or the Circle Pad) held keeps holding
  them (`input: MOTORACER_FAKE_HID script done, buttons held to the end`). No game or session change.
- Verified (build of this change, two Azahar instances, Speed Bay):
  - no warp, `MOTORACER_LAPS=1`, ZR held, no steering: median 87 (host) / 99 (client) units per step once
    moving over ~4100 steps; speedometers 81-150 km/h in 2nd-3rd gear, both bikes around the map
    (they graze the walls without steering, so a lap took over 2 minutes);
  - with `MOTORACER_WARP=12 MOTORACER_LAPS=1` on both: carried 95 / 110 steps after ZR, the host's race
    ended 416 steps after ZR (single race with the same warp: 376 from the start), and both screens
    showed the podium page.
- `qa.sh link_uds` now wants `buttons held to the end` and a median of at least 40 units per step.
- Console: a two-console race with real throttle and steering is still to be played (UDS timing,
  "What remains" 1).

## What remains
1. **Two consoles.** What only hardware shows: UDS timing (how long a real `udsScanBeacons` blocks, so
   how fast the Games list fills), range, the wireless switch / sleep / HOME behaviour above, and the
   swkbd applet over a running session (the worker keeps the session; the game thread waits).
2. Windows desktop backend (winsock); macOS uses the POSIX file (untested).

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
- Azahar testing: see "Two Azahar instances in one room" above (`scripts/3ds/link_test.sh`).
