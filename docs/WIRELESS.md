# Wireless and Wi-Fi: staged plan (Black 2 / White 2)

Written 2026-12-02. Goal: Union Room, trades, GTS and Mystery Gift, at the
SoulSilver port's level (`unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds`,
`docs/WIRELESS.md`: local trade between two 3DS consoles, online GTS and
Mystery Gift via WFC, all on hardware). 3DS only. New online gameplay stages default
to OFF. The existing W1 startup check and W1b radio stand-in default to ON.

## Where Black 2 stands

- The game's whole network stack is linked and real (Wi-Fi Stage 1,
  `docs/wifi-stage1.md`): DWC (login, matchmaking, Nintendo Download),
  NitroWiFi (WCM access-point manager, CPS TCP/IP, SOC sockets, SSL), DPW
  (GTS) and the game's `src/wifi/` device layer, Union Room and trade code.
- The bottom is missing. NitroWiFi's CPS is a full TCP/IP stack that sends
  raw 802.11/Ethernet frames through WCM and the DS radio (`NWM_*`, `WM_*`).
  The 3DS cannot send raw frames, and `net_bottom.c` answers those calls
  with honest failures. Local wireless (`WM_*`, used by `src/wifi/device/wih.c`)
  is void stubs in `link_stubs.c`.
- The GameSpy SDK in the link defines the BSD socket names (`socket`,
  `connect`, `send`, `recv`, `sendto`, `recvfrom`, ... in
  `lib/dwc/src/gscommon/gsPlatformSocket.c`) as wrappers over the DS stack.
  So libctru's socket functions cannot be linked: they would collide with
  those names or be replaced by them. The port talks to soc:U through its own
  layer, `n3ds/source/net_soc.c`, with names of its own.
- Both CIA service lists already have `ac:u`, `soc:U`, `ssl:C`, `nwm::UDS`
  and `ir:USER`.

## What is possible

| Feature | With | Possible? | Stage |
|---|---|---|---|
| Mystery Gift, "via the Internet" | community WFC server | Yes | W3 |
| GTS (Global Trade Station) | community server, any DS or port | Yes | W4 |
| Union Room, C-Gear trade and battle | another 3DS running the port, nearby | Yes (two New 3DS needed to test) | W5 |
| Wi-Fi Club, Random Matchup (online battle and trade with a person) | community server | Maybe; GameSpy peer-to-peer and NAT negotiation are the hardest part | W6 |
| Anything local with a real DS or cart (local Mystery Gift, Entralink with a DS, trade with a cart in the same room) | | No: the 3DS cannot speak the DS's local wireless protocol | — |
| C-Gear infrared | | No: the DS cart's IR is not the 3DS's IR | — |
| Game Sync / Dream World | [Dream World Reawakened](https://pkmnclassic-gl.net/) | Candidate for testing after online transport. Currently unavailable in this port. | W4b |
| Voice chat, Download Play | | No (no mic path, no DS radio) | — |

For online play with real carts, both clients would need to reach the same compatible community server.

## Stages

### W1. Online check

Setting `net_check` (SYSTEM > "Online check (test)", default ON, takes
effect at next launch). When on, one low-priority worker runs once at
launch. Verbose mode writes a `[NET] online check:` block to log.txt.

1. Is the console on Wi-Fi (ac:u)? Does soc:U open for this build?
2. Does the console have an address?
3. What the console's own DNS answers for `conntest`, `nas`, `dls1`,
   `gamestats2.gs` and `gpcm.gs` `.nintendowifi.net`.
4. What the community WFC DNS answers for the same names. Default is the
   address the SoulSilver port uses; `wifi_dns=a.b.c.d` in config.txt picks
   another, `wifi_dns=off` skips it. This is the redirect W2 will use, so the
   player never has to change the console's DNS.
5. Whether conntest answers over HTTP (the DS's own first step), and
   whether the login server accepts a TCP connection on port 443.

It then closes everything and frees its memory. It never touches the save.
Off starts no thread, opens no service and takes no memory.

The check uses `NetSoc_ResolveWfc` in `n3ds/source/net_soc.c`. A connected
UDP socket limits replies to the configured server on port 53. The parser
in `net_dns.h` checks the transaction, question and answer names. It accepts
up to eight aliases in one response, with no extra requests. The worker
logs -13 for invalid replies, -14 for no matching address, -15 for no
answers, -16 for timeout, -17 for receive failure, -18 for a server error
and -19 for a truncated reply. Run `n3ds/tests/net_dns.c` offline to check
packet handling.

### W1b. C-Gear radio stand-in (done)

Setting `cgear_radio` (SYSTEM > "C-Gear wireless", default ON). The game's
`WM_*` calls (`src/wifi/device/wih.c`) used to land on void link stubs that
returned whatever was in r0, so turning the C-Gear on ended in the game's
wireless error on the bottom screen. `n3ds/nitro/wm_stub.c` now answers them
as a DS radio with nobody in range (the SoulSilver port's stand-in): the
radio starts, scans find no one, beacons go out, and the results arrive a
frame later from `PbW2_WmPump` (game thread, after the V-blank handler).
Off fails `WM_Initialize` at once, which shows the game's error as before.
W5 replaces the stand-in with 3DS local wireless and keeps it as the
"nobody in range" case. Log tag `[WIRELESS]`.

### W2. Online transport

Planned setting `wifi_online` (default OFF). Goal: the game's own "connect to
Nintendo WFC" reaches the server and logs in.

#### WFC socket test (implemented, default off)

Open L+R+Y, go to SYSTEM and enable both **Online check (test)** and
**WFC socket test**. Apply with B and launch again. Highlight **WFC socket
test** to read the result on the top screen. The setting is
`wfc_socket_test`. If Online check is off, no worker or socket starts.
A pass means the two required hostnames resolved, the connection test
returned HTTP 200 with the expected organization header, and the login
server accepted a TCP connection. It says nothing about signing in.

The test substitutes the game's CPS calls for the existing worker's DNS
lookups, HTTP request and port 443 check. It does not send an extra set
of requests, sign in, initiate TLS, or access a save. With a DNS override
the test reports failure if either required name fails there, even if
the console resolver has a different answer. The default startup probe
still allows that fallback. An immediate TCP error fails in either mode.

`n3ds/source/net_cps.c` binds a single TCP socket to the test worker's
own Nitro thread. Only this socket takes the 3DS hooks in `cps.c`.
The other threads retain the DS path. The transport handles partial
writes, buffering, consumption and close. It checks cancellation during
TCP and custom DNS waits. The console's own name lookup is synchronous.
Run `python n3ds/tests/wfc_transport.py <black2.elf> <white2.elf>` with
Unicorn and devkitARM to test the linked game against simulated services.

#### Remaining online work

- **Sockets:** extend the scoped transport to the game's concurrent SOCL
  send and receive workers. Handle nonblocking reads, polling, shared
  socket lifetime and cancellation before allowing gameplay connections.
  The startup worker currently closes its service after the test.
- **SSL:** the game's own SSL (`lib/nitrowifi/src/ssl`) keeps running on top
  of the host sockets, as in SoulSilver. The 3DS's `ssl:C` is the fallback
  if the community servers' certificates need it.
- **Link state:** WCM reports "connected" from the 3DS's own Wi-Fi (ac:u),
  so WPA2 networks work, unlike a real DS.
- **WFC settings:** DWC checks the DS's stored connection settings
  (NVRAM, `NCFG`). The host answers with one fabricated "connection 1"
  that says "use the 3DS's network". Nothing is written to the 3DS.
- **DNS redirect:** The W1 worker now has a shared resolver for
  `*.nintendowifi.net`. Other hosts and `wifi_dns=off` use console DNS.
  The socket test uses CPS_Resolve. Gameplay calls still need routing.
- **Message queues:** The 3DS link wraps send, front insert, peek and
  receive in `n3ds/nitro/os_message_host.c`. A lock and condition variables
  make waiting atomic with checking the queue, including SOCL's one-use
  reply queues. The original DS initializer and the separate ARM7 audio
  queues are unchanged. This runs without an online setting and never
  opens a socket. It does not implement the rest of the DS scheduler.
  With Unicorn and devkitARM installed, run
  `python n3ds/tests/message_queue.py <black2.elf> <white2.elf>` on
  unstripped game builds to exercise the command and reply paths offline.
- **Worker ownership:** On 3DS each Nitro worker has its own current thread.
  NHTTP checks the caller against that identity and CPS stores the active
  socket on that thread. Mutex waits use the same lock as the message
  queues, retain recursive ownership and release held mutexes at worker
  exit. Both polling and joining release completed handles. New starts
  also reclaim completed workers that were never polled or joined.
  The offline test above covers these paths with simulated kernel calls.
  Rebuild game objects after changing the Nitro OS header. The raw DS
  radio, direct thread wakeups and a live WFC login remain unimplemented.
- **Save:** the first successful login makes the game create its WFC user
  ID and write it into the save. That is the game's own code and the
  cart's format. **Back up black2.sav before the first online test.**

### W3. Mystery Gift via the Internet

Setting stays `wifi_online`. Mystery Gift > Receive > via the Internet:
DWC login, then the Nintendo Download library fetches the gift list from
the community server. The game saves the gift through its own code.
Work: whatever the server and the download path need on top of W2,
tested first with a gift the server offers to everyone.

### W4. GTS

Deposit, search, trade and receive. GTS writes the save on every step
(the deposited Pokemon leaves the party or box). Test on a copy of the
save, one Pokemon you can lose, with a backup made first. Before the
first deposit, check which community server runs Gen 5 GTS and read its
rules.

### W4b. Game Sync and Dream World Reawakened

The December 2026 [Global Link revival](https://pkmnclassic-gl.net/) makes
Game Sync worth testing. Its [Poké Classic Network](https://pkmnclassic.net/)
DNS matches the default in `n3ds/source/net_check.c`. The startup check
does not establish a session for the game's network stack. A successful
check alone does not demonstrate Game Sync compatibility.

The original login, upload, wake and download code is in `src/wifi/gsync/`.
The upload path sends 0x80000 bytes of save data. Keep online sync disabled
by default. Before any test with a server, explain the transfer and obtain
consent. Use a dedicated test save and keep a backup. Never log save bytes,
identifiers or session credentials.

1. Complete W2 and verify normal sign-in and cancellation before any tuck-in.
2. Confirm that the server recognizes a Game Sync ID with a test account.
3. Test one tuck-in, website registration, wake and receipt of an item or
   Pokémon. Verify the result in the Entralink and after a normal reload.
4. Check interrupted uploads and wake requests for clean recovery. Avoid
   automatic retries that could duplicate transfers.

### W5. Local wireless between two 3DS (Union Room, C-Gear trade and battle)

Setting `local_wireless` (default OFF). Port the SoulSilver port's
`wm_uds.c` and `uds_ctru.c`: the DS `WM_*` API that `wih.c` calls, on top of
the 3DS's local wireless (UDS), with SoulSilver's measured design rules
(unicast to each peer, numbered messages, resend until acknowledged).
Off keeps today's stubs. Risks: the C-Gear scans for players in the field
when wireless is on, so the scan must cost the field nothing (worker
thread); B2W2's Union Room protocol differs from HGSS's, so only port to
port, Black 2 with Black 2 or White 2. Needs two New 3DS consoles and two
save copies to test.

### W6. Wi-Fi Club and Random Matchup (maybe)

GameSpy matchmaking, NAT negotiation and UDP between players, over W2.
Only after W3 and W4 work, and only if a community server supports it for
Gen 5.

## Rules for every stage

- Default OFF. Off behaves exactly as before the stage.
- The save is only ever written by the game's own code, in the cart's
  format. Back up black2.sav before each online or trade test, and test
  trades on copies.
- No DS build work and nothing that rebuilds or matches Nintendo's ROM.
- Community servers are run by volunteers: no repeated hammering while
  debugging, and read their rules before GTS or battles.
- Each pull request says what it changes when its setting is off.
