# Wireless test

Checks whether local play is good enough between real consoles. It uses the game's own network code (`src/net`) and plays whole matches by itself. No game files are needed.

Build it with `make wireless`. In `build/wireless/`:

- `br3ds-wireless.3dsx`: copy to `sdmc:/3ds/` and start it from the Homebrew Launcher.
- `br3ds-wireless.cia`: install with FBI.

## Running it

1. Start it on 2 to 4 consoles, with wireless on.
2. On one, press **A** to host. On the others, press **B** to join.
3. When everyone is in, press **A** on the host. It measures for 15 seconds, then plays matches until stopped.
4. After two or three matches, press **START** on each console, guests first. Each saves its report to `sdmc:/br3ds/wireless.txt`; the next run replaces it.

Worth trying: side by side, then across a room; an Old 3DS hosting; **X** on a guest during a match, which drops its connection for 3 seconds (it should come back by itself; the host counts it as a lost connection); the HOME Menu and back.

## Reading it

| Shown | Meaning |
|---|---|
| lost | packets from that console that never came |
| back avg/max | time for a packet to go there and back |
| lost by size | round trips lost for 64, 400 and 1400 byte packets |
| tables sent again | times a console came back into a running match |
| last error | the wireless service's last error; `C90113FA` on a host after somebody left is harmless |

**GOOD** is under 15% lost and 100 ms, **BAD** is over 40% lost or 250 ms. These limits are first guesses.

For unattended runs, `sdmc:/br3ds/wtest.txt` holds `host` or `join`, then the number of players, seconds to run, seconds to wait first, and the second after which to drop the connection. Two copies of Azahar in one room can run it; each needs its own user folder, system name and `sysdata/mac.txt`.
