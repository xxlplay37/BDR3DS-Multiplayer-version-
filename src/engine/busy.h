// Called now and then by whatever takes long (scenes, textures): a multiplayer connection must not fall silent meanwhile.
#pragma once
namespace br {
inline void (*g_busy)() = nullptr;
inline void busy() { if (g_busy) g_busy(); }
}
