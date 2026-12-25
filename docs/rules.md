# Game rules (src/game)

`src/game/rules.{h,cpp}` and `src/game/dealer_ai.cpp` model a match with no graphics, sound or timing. The game-flow layer calls into it and animates the `Event`s it returns. Every random choice goes through `Rules::rng` (seedable), so a seed replays a game. Tests: `make test` (MSVC host build, `tests/host/test_rules.cpp`), or `make test only=dealer` to run only the tests whose names contain "dealer".

The behaviour was read from the original game's scripts and reimplemented in original C++. Quirks of the original are kept on purpose and marked *quirk*.

## Structure

- **Batches:** main mode has 3 batches of 5 round definitions. Each time the shotgun is empty, the next round is loaded; after round 5, the last round repeats until someone dies.
- **Health:** only the first round of a batch sets health (the counter boots). Maximum health is round 0's value.
- **Round tables**, as blanks/lives per load; 8 grid slots per side:

| Batch | Health | Items per load | Loads (blanks/lives) |
|---|---|---|---|
| 1 | 2 | none | 2/1, 2/3, 2/3, 3/3, 2/5 |
| 2 | 4 | 2 | 1/1, 2/2, 2/3, 3/3, 2/5 |
| 3 | 6 | 4 | 2/1, 4/4, 2/3, 2/4, 3/5 |

- **Shell order:** shells are always shuffled when loaded.
- **Turns:** the player starts every load, and handcuffs come off at every load.
- **Item pools:** each side may hold at most N of each item:

| Mode | Saw | Glass | Beer | Cigs | Cuffs | Medicine | Phone | Adrenaline | Inverter |
|---|---|---|---|---|---|---|---|---|---|
| Main | 8 | 8 | 8 | 2 | 8 | 0 | 0 | 0 | 0 |
| Double or nothing | 3 | 3 | 2 | 1 | 1 | 1 | 1 | 2 | 8 |

- **Grabbing items:** each grab picks uniformly among item types that are still under their pool limit. The player places each item in a slot. On the first load of a set that starts at 2 health, neither side can draw a handsaw. If the grid is full, the item goes back ("no space") and grabbing ends. The dealer places its items in random free slots. Items stay between loads and are cleared at a new batch.
- **Double or nothing:** every round is random:
  - health 2–4;
  - 2–8 shells, of which `max(1, total/2)` are live;
  - 2–5 items per load.

## Shooting

- **Effect:** a live shell deals 1 damage, or 2 after a handsaw; health never goes below 0.
- **Blank at yourself:** you go again.
- **Anything else:** the turn passes.
- **Saw:** the barrel regrows after every shot.
- **Empty shotgun:** the next round loads.
- **Dealer at 0:** the batch is won, or the game after batch 3. In double or nothing, winning batch 3 offers double or leave (`EndlessBatchesWon`).
- **Player at 0:** the player dies (`PlayerDead`). After a normal death the flow layer restarts the same batch, as the original does after its death scene.

**Final batch (main mode):** when either side drops to 1–2 health, its defibrillator wire is cut and health locks at 1. From then on, cigarettes and medicine no longer heal that side. If the player dies with the wire cut, it's the true death (the heaven scene).

## Items

| Item | Effect |
|---|---|
| Handsaw | Next shot does 2 damage. Not usable while already sawn. |
| Magnifying glass | User sees the chamber shell. |
| Beer | Racks the chamber shell out and shows it. Racking out the last shell ends the load. |
| Cigarettes | +1 health, up to max. |
| Handcuffs | The opponent loses their next turn and breaks free on the one after. Not usable while the opponent is cuffed. |
| Expired medicine | 50%: +2 health (up to max). 50%: −1 health. The player can die from it; the dealer won't use it at 1 health. |
| Burner phone | Tells one future shell: a random position from 2 to the last, where the 8th becomes the 7th (*quirk*: with 8 shells the 7th comes up twice as often). With one shell left: "how unfortunate". |
| Inverter | Flips the chamber shell. |
| Adrenaline | Take one of the opponent's items and use it now. Not adrenaline, and not cuffs or saw when they would be invalid. The steal times out after 7 s; the timer is in the flow layer, which then calls `cancelSteal()`. |

## Dealer

On its turn the dealer repeats one decision (`dealerStep()`) until it shoots. Each decision goes like this:

1. **Shotgun empty:** the next load starts.
2. **Endless mode:** if the dealer doesn't know the chamber, it tries to work it out. It knows it if the phone revealed position 1, or if the remaining shells (after subtracting the ones the phone revealed) are all live or all blank. When it knows, it targets the player on a live and itself on a blank.
3. **One shell left:** the dealer knows it.
4. **Scan items in the order they reached the table:** its own items first, then the player's if it holds adrenaline. It uses the first item whose condition holds:
   - **magnifier:** doesn't know the chamber, and more than 1 shell → learns it;
   - **cigarettes:** health below max;
   - **medicine:** health below max, no cigarettes, not already used this turn, and health ≠ 1;
   - **beer:** doesn't think the chamber is live, and more than 1 shell;
   - **handcuffs:** player not cuffed, and more than 1 shell;
   - **handsaw:** not sawn, and knows the chamber is live;
   - **burner phone:** more than 2 shells → remembers that shell;
   - **inverter:** knows the chamber is blank → it becomes live, and the dealer will shoot the player.
5. **Nothing used, but it holds a saw** (not sawn, chamber not known blank): coin flip. Heads, shoot itself; tails, saw and shoot the player.
6. **Steal:** an item taken from the player's side uses up the dealer's adrenaline.
7. **Shoot:** at the decided target, else coin flip. In double or nothing the flip favours whichever shell type is more common. After the shot the dealer forgets what it knew.

*Quirks kept:*
- "Has cigarettes" (which blocks medicine) is read from the previous scan's item list, which can be stale.
- Outside double or nothing, after drinking beer the dealer keeps what it knew about the shell it racked out, and acts on it for the next shell.
- When the dealer steals with adrenaline, the player's item pool only gets the stolen item back if it was the handsaw.
- The dealer's pool loses the stolen item's count, not adrenaline's.

**Handcuffs:**
- Being cuffed costs the next turn; the turn after, the cuffed side breaks free and plays.
- The dealer checks its cuffs when its turn would start.
- The player checks at the start of their turn.

## Where the original was unclear

These are implementation choices, not read from the scripts:

- **Live shell at itself:** the turn passes to the player (as in play). The original's code path here reuses a stale flag.
- **Dealer's saw after a blank at itself:** the barrel regrows before the dealer goes again. Every shot uses the saw at most once.
- **Grab order:** the player grabs items before the dealer at each load. Only the random sequence depends on this.

# Multiplayer rules

`src/game/table_rules.{h,cpp}` models a match for 2 to 4 players, from the original's v2.2.0 multiplayer. It runs on the host's console only. Every action names the seat asking, and does nothing if that seat isn't allowed it. Tests: `make test only=table`. The tables of health, items and loads are in [multiplayer.md](multiplayer.md).

- **Phases:** `Grab` (everybody at once) → `Turn` → `Steal`, `Jam` or `Aim` → … → `LoadOver` → `RoundOver` → `MatchOver`. `nextLoad()` and `nextRound()` are separate calls so the host can wait for everyone's animations.
- **Secrets:** pass every event through `viewFor(event, seat)` before sending it. It removes what the magnifier and phone told somebody else.
- **Shotgun:** once taken, it must be fired. A blank on yourself keeps the turn, also into the next load. Emptying it with beer gives the turn away.
- **Jammer:** the target misses one turn. They can't be jammed again until the turn after that.
- **Phone:** never tells the second shell (*quirk*), and says nothing with two shells or fewer.
- **Items of the dead**, and of players who left, stay on the table and can be stolen.
- **Out of time:** taking items ends, a turn passes, and an adrenaline or jammer without a choice is wasted.
- **Results:** "deaths" counts every live hit taken, not only fatal ones (*quirk*), and damage counts in full past zero. Ties go to the later seat.

Deliberate differences from the original:

- Adrenaline can't be used when nothing on the table could be stolen. The original checks this only in part, and can leave a player stuck.
- An item handed back when time runs out no longer counts towards the limits.
- When a player leaves on their turn, the next seat plays. The original goes to the lowest seat.
- Custom item counts apply to the load they are set for. The original reads the load before.
- A custom load needs at least one live shell.
