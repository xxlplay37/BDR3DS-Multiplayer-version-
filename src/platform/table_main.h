// The multiplayer table as a program of its own: its textures and sounds replace the single-player game's while it
// runs (both together do not fit in an Old 3DS's memory).
#pragma once
namespace br {
struct TableStart {
    float volume = 1.f;          // the players' menu may change it
    bool lowMemory = false;
};
// The lobby and its matches, until RETURN TO MAIN MENU. false: the game is being closed.
bool runTable(TableStart& start);
}
