# Multiplayer

How it works, and the plan it was built from. Everything is built: the rules, the referee, the table, local wireless, and online play. **It has only run on emulated consoles so far, never on real ones.** It covers 2 to 4 players over the 3DS's local wireless and online, with the host's 3DS running the match in both, and bots on empty seats if the host wants them. The rules come from reading the original v2.2.0's multiplayer scripts. Points marked **check** are assumptions to test before relying on them.

## In short

1. **One referee.** One program holds the real game state, checks every request and tells everybody what happened. Players' consoles only ask and animate.
2. **The referee is portable C++**, like `src/game/rules.cpp`. It runs on the host's 3DS, both in local play and online.
3. **Local comes first.** It needs no internet, and it proves the rules, the four-seat table and the messages. Online then swaps the connection, not the game.
4. **The network is the easy part.** The turns are slow and the messages tiny. Most of the work is the four-seat table: its cameras, the other players' bodies, and animations seen from every seat.

## What the original does

### Match

- 2 to 4 players, seated 0 to 3 around the table, 90° apart. Seats are dealt at random; two players always sit opposite each other.
- 3 rounds. The last player alive wins the round and its cash: 70,000, 75,000, then 80,000. Everyone is revived for the next round, and items are cleared.
- The first turn goes to a random player. In later rounds it goes to the first player who died, if still there.
- The results screen names the most damage, most deaths, most cigarettes, most self-shots with a live shell, "most resourceful" and the wealthiest. "Most resourceful" goes to whoever used the *fewest* items.
- The host can change the number of rounds, starting health, the shells of each load, items per load and each item's limits.

| Players | Starting health | Items per load |
|---|---|---|
| 2 | 3–4 | 2–4 |
| 3 | 4–5 | 3–5 |
| 4 | 3–5 | 3–4 |

Every player gets the same number of items, up to 8 on their side. Everyone alive takes theirs at the same time.

Shells are drawn from a list for the number of players, without repeats until the list runs out. Live/blank:

- **2:** 1/2, 2/1, 2/2, 3/2, 1/1, 2/3, 3/3, 3/1, 4/2
- **3:** 2/3, 3/2, 3/3, 4/3, 2/2, 3/4, 4/4, 4/2, 3/1, 1/1
- **4:** 3/4, 3/2, 3/3, 4/3, 2/2, 3/4, 4/4, 4/2, 3/1, 2/1

### Differences from single player

- You choose whom to shoot: yourself, left, forward or right. A blank on yourself keeps your turn.
- **Jammer** replaces the handcuffs. It picks one living, unjammed opponent, who misses their next turn. Only one can be on the table.
- **Remote** is new: it flips the turn order. Left out with two players.
- **Expired medicine** is switched off.
- Adrenaline steals from any opponent, never another adrenaline.
- There is no wire cutting, no dealer, and healing stops at the round's starting health.

| Item | Most per player | Most on the table |
|---|---|---|
| Handsaw, magnifying glass | 2 | 32 |
| Cigarettes | 1 | 32 |
| Beer, burner phone | 8 | 32 |
| Adrenaline, inverter | 4 | 32 |
| Jammer | 1 | 1 |
| Remote | 1 | 2 |

### Network

- Players talk only to the host, over Steam. The host checks each request (your turn? holding the shotgun? do you own that item?) and sends the outcome to all.
- Turn timers exist (turn 20 s, taking items 30 s, choosing a target 21 s, jammer 12 s, adrenaline 8 s) but are off by default.
- If a player leaves, the match goes on and their turn passes. If the host leaves, it ends for everybody.
- One weakness not to copy: using any item sends the chambered shell to **every** player's machine, so a modified game could read it. Here a secret goes only to the player who earned it.

## Design

```
 3DS (player)            3DS (host)
 ┌──────────────┐ request ┌─────────────────┐
 │ TableFlow    │ ──────► │ net::Host       │
 │ net::Client  │ ◄────── │ seats, timers   │
 └──────────────┘ events  │ └ TableRules    │
                          └─────────────────┘
     Link: none │ local wireless │ direct │ relay
```

- **`TableRules`** (built, `src/game/table_rules.*`; see [rules.md](rules.md#multiplayer-rules)): the 2–4 player rules. Kept apart from `Rules`, which is built around exactly two sides and the dealer's AI. The two share `Item`, `Shell`, `Rng` and the event idea. Single player stays untouched.
- **`TableView`** (built, `src/game/table_view.*`): what everyone at the table can see. It is built only from events, so it can't hold a secret.
- **`net::Host`** (built, `src/net/host.*`): the referee. It handles the lobby, who sits where, whose request is allowed, timers, leaving and rejoining. It has no 3DS code, so it also runs in the PC tests.
- **`net::Client`** (built, `src/net/client.*`): a player's side. It keeps the connection, comes back after a drop, and hands the game one event at a time.
- **`net::Channel`** (built, `src/net/channel.*`): makes messages arrive once and in order over a network that loses packets.
- **`net::Link`** (built, `src/net/link.h`): what carries the packets. Local wireless is in `src/net/uds_link.*` (over `net::Wireless`, `uds.*`); direct and relay connections are in `src/net/tcp_link.*` (over `net::Tcp`, `tcp.*`).
- **`TableSession`** (built, `src/game/table_session.*`): a console's place at a table through lobby and matches: its client, and on the host the referee, the bots and the link.
- **`LobbyRoom`** (built, `src/game/lobby_room.*`): what the lobby's buttons do: host, look for tables, join, kick, start. `platform/table_main` gives it the console's real connections and keyboard.
- **`TableFlow`**: presents events from any seat. The host's player goes through the same path as everyone else, so there is only one version to debug.

### Messages

Small binary messages with fixed layouts, no compression, in `src/net/protocol.*`. Each packet starts with the protocol version and a number naming the connection. The first eight bytes never change, so different versions can tell each other apart.

| From player | From host |
|---|---|
| Hello (name, token if coming back) | Welcome (your place, your token), or a refusal with its reason |
| Ready, Arrived (its table has loaded) | Lobby (players, settings, paused) |
| Act (grab, place, use, steal, jam, take the shotgun, shoot) | Event, one per thing that happened, or Refused |
| Synced (shown up to event *n*) | Snapshot (the whole table) |
| Resync, Bye | Clock (time left), Results |
| *Host's player only:* Options, Start, ToLobby, Kick | |

How it behaves:

- **Secrets:** the shells' order is in no message. What the magnifier or phone told goes only to the player who used it.
- **Pace:** each action waits until every connected console has shown what came before. A console that takes over 20 seconds isn't waited for again until it catches up (45 between rounds and while taking items).
- **Start:** nothing is dealt until everybody's table has loaded, or a minute has passed. Consoles keep talking while they load.
- **End:** the host goes back to the lobby once everybody has seen the last event. A guest still watching the results finishes them.
- **Out-of-date requests:** a request names the moment it was chosen for. If the table has moved on, it is refused.
- **Dropped connection:** noticed after 5 seconds of silence. The seat is kept for 60 seconds, and that player's turns pass after 3. Coming back is automatic and brings a snapshot.
- **One console left:** the match pauses until somebody returns or their 60 seconds run out.
- **Unpredictable shells:** fresh system randomness goes in before every load, so the order can't be worked out from what players have seen.
- **Strangers:** every value is range-checked when read, and a console that floods the host is disconnected.
- **Turn timers:** off unless the host turns them on. Each choice gets its own full time, where the original's turn timer keeps running through an item.

## Local wireless

libctru's `uds` service (the consoles' own local play): the host opens a network, others scan for it and join. It allows 16 consoles; we use 4. The build's permissions already include `nwm::UDS`.

- **Joining:** the host's network advertises its name, players, protocol version and "in lobby / playing", so the list shows it before joining. Once a match starts, the host turns away anyone who isn't rejoining.
- **Size:** a frame carries up to 1,478 bytes. Every message should fit in one, snapshots included.
- **Reliability:** `net::Channel` handles lost frames. It passes PC tests with 40% loss; **check** the real rates on consoles.
- **Lid and HOME Menu:** closing the lid drops the wireless. Prevent sleep during a match, and treat HOME as "away".
- **Every console needs the game installed.** Download Play is out: the data is about 100 MB, and it would distribute the game's files.

## Online

**The host's 3DS is the referee**, as in local play. Only the connection differs.

Home routers normally block incoming connections, so the others usually can't reach the host's console directly. There are two ways round it:

| | Relay (default) | Direct |
|---|---|---|
| How | every console connects out to a small server, which passes messages to and from the host | players type the host's address |
| Setup for players | a room code | the host forwards a port on their router; none on the same network |
| Server | tiny; knows nothing of the game | none |
| Works when the provider shares addresses between homes | yes | often not |

Both are built and use the same messages: ONLINE is the relay, ONLINE, BY ADDRESS is direct. Direct play uses TCP port 29320.

What hosting on a console means, compared with a server running the match:

- **Good:** one referee to build and test, and game updates never touch the relay.
- **Host leaves:** the match ends for everybody, as in the original. Moving the match to another console is possible later, but would hand that console the hidden shells.
- **Cheating:** a modified host console can see the shells. Fine between friends, a risk at a public table, so tables are FRIENDS ONLY until the host unticks it.
- **Speed:** each action crosses the host's connection, and the relay's. Turn-based play doesn't notice a 200 ms delay.

Details:

- **Connection:** plain TCP through libctru's `soc` service, carrying the same packets as local play.
- **Public tables:** the original's lobby search. A host that unticks FRIENDS ONLY tells the relay its name, players and limit; SEARCH FOR LOBBIES lists those tables, asking again every 4 seconds, the ones with a free seat first. The list holds at most 30.
- **Web hosts:** free ones pass on only web traffic, and most insist on encryption, which the game can't do. Cloudflare's `workers.dev` takes a plain WebSocket, so the relay speaks that too, one packet per message. `relayAddress` tells from the address which to use.
- **Relay:** it makes room codes, pairs consoles and forwards bytes. It stores nothing after a room closes. It exists twice, [`server/relay.py`](../server/README.md) without dependencies and with a Dockerfile, and `server/cloudflare/` for Cloudflare Workers; the same tests cover both. Its address is typed in the lobby, so anyone can run their own. No server is run for the game: somebody has to host one.
- **Names:** a server's name is looked up once per table. The lookup stops the console until it is answered, so a reconnection must not repeat it.
- **Typed before:** the server, the last code and the last address are remembered and offered again.
- **Accounts:** none. A player sends only a nickname.
- **Rejoining:** the host gives each player a random token for the match, which returns their seat within about a minute. Until then their turns are passed. If the *host* loses the connection, the others wait the same time before the match ends.
- **Safety, relay:** message size and rate limits, a cap on rooms, and random six-character room codes (a billion of them), with a limit on wrong guesses.
- **Safety, host:** its console reads messages from strangers' machines, so every message is checked before use, and the reader gets random-garbage tests. A direct host also shows its home address to whoever joins; the relay hides it.
- **Encryption:** the 3DS's own `ssl` service is dated, and a modern library costs memory and work. No passwords or personal data are sent, so the first version could go without, and say so in the options. Whoever runs the relay could then read the match. The lobby says NOT ENCRYPTED.

## On the 3DS

- **Table:** the original's multiplayer room is a different scene, with a player instance of 932 nodes for each seat and new sounds and textures. Dump it with `make dump-update`'s tools, then keep one shared player model and only the parts seen.
- **Memory:** the Old 3DS has about 54 MB for models, textures and sounds, and the single-player room uses most of it. The multiplayer room must *replace* it. Start by measuring this; if it doesn't fit, use the existing room with extra seats.
- **Frame time:** three opponents, up to 32 items and the shotgun. Simplify the opponents and reuse the item batching.
- **Top screen:** your seat's view, turning to whoever acts. **Bottom screen:** your items and the shotgun; when choosing a target, a small map of the seats to tap.
- **Names:** the console's nickname by default, shown above each player. Limit to the letters our fonts have.
- **Menus:** main menu → MULTIPLAYER → tick whom to PLAY WITH (bots only, local wireless, online, online by address) → HOST TABLE, JOIN or SEARCH FOR LOBBIES, then the lobby with players, ready marks and the host's settings.

## Phases

Each ends in something that can be tried.

| | Work | Done when |
|---|---|---|
| 0 | **Prove the risky parts.** Wireless test (app built, to run on real consoles); dump the multiplayer room and measure memory on Old 3DS | loss, delay and memory are known numbers |
| 1 ✓ | **Rules.** `TableRules` with every item, the tables above, and PC tests | thousands of random 2–4 player games end correctly |
| 2 ✓ | **Referee.** `net::Host`, `net::Client`, messages, loopback with loss and delay added | scripted games stay in step through loss, leaving and rejoining |
| 3 ✓ | **Table.** `TableFlow`, seats, cameras, target choice, jammer and remote; other seats played by simple bots | a whole match plays on one console |
| 4 (built) | **Local play.** Wireless link, host/join screens, lobby | a 4-console match, mixing Old and New 3DS: to do on real consoles |
| 5 (mostly) | **Finish.** Intro, outro, results, the players' menu, match settings, turn timers (as a number on the bottom screen; the original's bars on the table are left out) | matches the original's flow |
| 6 (built) | **Online.** Direct connection, then the relay with room codes, rejoining and limits | a match across two homes survives a dropped connection: to do on real consoles |

Phases 3 and 4 are the largest. Phase 1 and most of 2 need no console. The bots from phase 3 could stay as an offline mode.

### The table and its lobby (phase 3)

- `src/platform/table_main.cpp` runs both in place of the single-player game: lobby → match → lobby, until RETURN TO MAIN MENU.
- **Lobby** (`src/game/lobby.*` rules, `src/ui/lobby_screen.*` screen): the original's page over both screens: who is there on top, the buttons below. Messages open in the original's popup window, and PLAYER LIMIT (2 to 4, bots included) is the original's. Its page of match settings is three tabs here (MATCH, ITEMS, SEQUENCE), with all of the round being edited on the top screen. Its tape effect is the original's shaders worked out line by line on the CPU. Left out: everything that belongs to Steam.
- **Table** (`table_flow`, `table_show`, `ui/table_pad`): the original's room, animations and sounds. Different: models have fewer triangles, lamps blink in groups, no free look, and targets are chosen on the bottom screen instead of with arrows on the table.
- **Intro and outro** (`table_ends`): two scenes of their own beside the room. The street's light is worked out while packing (`tools/table_outside.py`; about five minutes the first time, then kept) and lies in the corners' colours, with the flickering lamp's share kept apart. Behind the results is a picture of the original's own view, with the airplane flying in front of it.
- **Players' menu** (START, `game/player_menu.h`): the original's page over the dimmed table, in its white dot letters. Portraits and HOST or GAMBLER are on top; KICK beside each name, CONTINUE and DISCONNECT below, with its question before you go. Added: what everybody has left, the volume, and the same question before a kick. The match goes on behind it.
- **Textures:** the walls, the floor and the street keep 1024 pixels. Their smaller sizes are plain averages: `tex3ds`'s "lanczos" overflows at hard edges.
- **Rebuilding the files:** `make dump-table pack-table`. `tools/pack_table.py --ui <project> romfs` redoes only the icons. `tools/godot/shot_mp.gd`, `shot_lobby.gd` and `shot_menu.gd` photograph the original for comparison.

## Testing

- **PC tests:** all rules, all messages, random garbage into the reader, and random games checked for impossible states (shells, items and health always add up; no secret reaches the wrong seat). `make test only=net` covers the referee over a simulated bad network, `only=session` whole tables between consoles, over real TCP connections too. With `BR_RELAY` set to the port of a running `server/relay.py`, that includes the relay. `BR_RELAY=http:port` speaks to it as to a web host. `make test-relay` checks the relays themselves (Cloudflare's with Node, on a small server standing in for theirs): who gets which packet, the list, a host coming back, guessed codes, floods. `npx wrangler dev` runs the real one on this PC.
- **Emulator:** Azahar has its own multiplayer rooms. They carry our local wireless: two copies played whole matches, including a dropped connection. They lose no packets, so loss and delay still need real consoles.
- **Real consoles:** still needed for range, loss, sleep and speed. At least two, with one Old 3DS.

## Decided

1. **Players:** 2 to 4, bots included.
2. **Room:** the original multiplayer room. It fits an Old 3DS's memory with textures at half size.
3. **Relay:** nobody runs one for the game. Whoever wants to play online puts one on a free host or a computer of their own.
4. **Encryption:** none, and the lobby says so.
5. **Turn timers:** on when an online table is opened, off otherwise. The host can change it in the match settings.
