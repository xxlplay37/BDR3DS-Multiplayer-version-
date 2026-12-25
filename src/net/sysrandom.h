// Buckshot Roulette 3DS - randomness nobody can predict, from the console's own generator (net::Host needs it).
#pragma once
#include <cstdint>

namespace br::net {
bool randomInit();       // false if the console gave none (then don't host)
void randomExit();
uint32_t systemRandom();
}
