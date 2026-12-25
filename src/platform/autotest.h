#pragma once
// Dev builds: a scripted test run. If sdmc:/br3ds/test.txt exists at start-up the game plays it: inputs are
// injected on game time (not the host's keyboard, so nothing typed into Azahar interferes), screenshots are
// written by the game itself, and sdmc:/br3ds/done.txt is written when the script ends. tools/autotest.ps1
// writes the script, runs Azahar and converts the shots.
//
//   wait 1.5          seconds of game time
//   press a           one frame down, held 0.15 s (a b x y l r zl zr start select up down left right; l+y = chord)
//   hold r 2          held for 2 s
//   tap 160 66        stylus at bottom-screen x,y for 0.15 s
//   shot name         top + bottom screens -> sdmc:/br3ds/shots/name.bin
//   until door        wait (up to 30 s) for a state: door, waiver, machine, play (your turn), title
//   quit              done.txt (also written at the end of the script)
#include <3ds.h>
#include <string>

namespace br::at {

bool init();                      // true if a script was found
bool active();
void scan();                      // instead of hidScanInput: hidScanInput, then the script's inputs
u32 down();
u32 held();
void touchRead(touchPosition* tp);
const char* pendingShot();        // a shot name to save after this frame, or nullptr
void shotDone();
void setState(const char* state); // what the game is waiting on (for "until")
bool finished();
float speed();
void log(const char* fmt, ...);  // dev tests: a line into sdmc:/br3ds/log.txt                    // "speed 4": the game clock runs this much faster (1 normal)
std::string takeGive();          // "give <item>": an item name for the game to hand the player ("" none)

}  // namespace br::at
