// Buckshot Roulette 3DS - system randomness (see sysrandom.h).
#include "net/sysrandom.h"

#include <3ds.h>

namespace br::net {

static uint32_t g_pool[64];
static int g_left = 0;
static bool g_ready = false;

static bool refill() {
    g_left = 0;
    if (R_FAILED(sslcGenerateRandomData((u8*)g_pool, sizeof g_pool))) return false;
    g_left = 64;
    return true;
}

bool randomInit() {
    if (!g_ready) g_ready = R_SUCCEEDED(sslcInit(0));
    return g_ready && refill();
}

void randomExit() {
    if (g_ready) sslcExit();
    g_ready = false;
}

uint32_t systemRandom() {
    if (!g_left && !refill()) {   // it worked at the start; should it ever stop, the exact time is the best left
        static uint32_t mix = 0x9E3779B9u;
        mix = (mix ^ (uint32_t)svcGetSystemTick()) * 0x85EBCA6Bu;
        return mix ^ mix >> 15;
    }
    return g_pool[--g_left];
}

} // namespace br::net
