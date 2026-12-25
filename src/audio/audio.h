#pragma once

// NDSP audio for BR3DS. Short sounds are mono PCM16 kept in linear memory (romfs:/sfx/<id>.pcm);
// long ones (music, ambience, the pill choice loop) are Ogg Vorbis streamed by a decoder thread on
// the New 3DS's extra core. Sound ids are the packer's (romfs:/sfx/index.txt), the same ids the
// scene's AudioStreamPlayer nodes and animation audio tracks carry.
namespace audio {

struct Status {
    int ndsp = 0;        // ndspInit result (needs sdmc:/3ds/dspfirm.cdc on hardware)
    int sounds = 0;      // sounds in the index
    int resident = 0;    // PCM sounds loaded
    int streamCore = -1;
    int voices = 0;      // busy channels last update
    int underruns = 0;
    int plays = 0;       // play calls so far (the spike log takes the difference)   // a playing stream found with nothing queued (it went silent)
};

// lowMemory: longer sounds kept at half the rate. dir: the folder with index.txt; after exit() another may be loaded.
bool init(bool lowMemory = false, const char* dir = "romfs:/sfx");
void exit();
const Status& status();

// Plays a sound (PCM or stream) at `gain` (linear) and `pitch`. Returns a handle (> 0) or 0.
// `startSec`/`endTrimSec` cut the start and the end (an animation clip's start/end offsets).
int play(int sound, float gain = 1.f, float pitch = 1.f, bool loop = false, float startSec = 0.f, float endTrimSec = 0.f);
void stop(int handle);
void stopSound(int sound);
bool playing(int handle);
void setGain(int handle, float gain);
void setPan(int handle, float pan);       // -1 left .. 1 right
void setPitch(int handle, float pitch);   // playback rate multiplier (the slow-motion pitch shift)
void setLowPass(int handle, float hz);   // streams only; >= 16 kHz turns the filter off
void stopAll();
void setMaster(float gain);

float dbToGain(float db);
int find(const char* stem);   // sound id by file stem ("gunshot_live"), -1 if none
bool streamed(int sound);
bool loops(int sound);        // the stream resource is set to loop

} // namespace audio
