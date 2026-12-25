// Host (PC) stand-ins for 3DS-only services.
#include <cstdlib>
#include "engine/scene.h"
namespace br {
void* gpuAlloc(size_t size) { return std::malloc(size); }
void gpuFree(void* p) { std::free(p); }
}
