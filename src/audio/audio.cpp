#include "audio/audio.h"

#include <3ds.h>
#include <tremor/ivorbisfile.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace audio {
namespace {

constexpr int kRate = 32000;   // the packer resamples everything to 32 kHz
constexpr int kStreams = 6;    // channels 0..5: music, ambience and long effects (the intro overlaps four)
constexpr int kChannels = 24;
constexpr int kFirstVoice = kStreams;
constexpr int kStreamFrames = 4096, kStreamBufs = 4;

struct Sound {
    bool stream = false, loop = false;
    float loopOffset = 0, length = 0;
    std::string stem;
    s16* pcm = nullptr;   // linear memory (short sounds)
    u32 samples = 0;
    int rate = kRate;     // kRate, or half of it for a longer sound kept in low memory
};
std::vector<Sound> gSounds;

struct Voice {
    int handle = 0, sound = -1;
    float gain = 1.f, pan = 0.f;
    u64 started = 0;
    ndspWaveBuf wb{};
};
Voice gVoices[kChannels];

struct Stream {
    // requests (game thread, under the lock)
    bool wantOpen = false, wantClose = false;
    int sound = -1, handle = 0;
    float gain = 1.f, pitch = 1.f, start = 0.f, pan = 0.f;
    bool loop = false, gainDirty = false, lpDirty = false, rateDirty = false;
    float lowPass = 0.f;
    // decoder (thread): the requests it last took, copied under the lock so the file work runs without it
    struct Cur { int sound = -1, handle = 0; float gain = 1.f, pitch = 1.f, start = 0.f, lowPass = 0.f; bool loop = false; float pan = 0.f; } cur;
    OggVorbis_File vf{};
    bool open = false, primed = false;
    int channels = 1;
    s16* pcm[kStreamBufs] = {};
    ndspWaveBuf wb[kStreamBufs]{};
};
Stream gStreams[kStreams];
LightLock gLock;
Thread gThread = nullptr;
volatile bool gQuit = false;
bool gOk = false;
float gMaster = 1.f;
int gNextHandle = 1;
Status gStatus;
std::string gDir = "romfs:/sfx";

void applyLowPass(int ch, float hz) {
    // from 8 kHz up the filter is open: the fixed-point coefficients near the DSP's Nyquist (16.4 kHz) are
    // unreliable, and the door kick's sweep to 20 kHz passed through them with the music dropping out
    if (hz <= 0.f || hz >= 8000.f) {
        ndspChnIirMonoSetEnable(ch, false);
        ndspChnIirBiquadSetEnable(ch, false);
        return;
    }
    // The DSP's biquad keeps its coefficients in fixed point: at a cutoff this far below the sample
    // rate the poles land on the unit circle and the filter rings (a steady tone). A one-pole stage at
    // the cutoff is stable; a gentle biquad well above it (where its coefficients are precise enough)
    // steepens the roll-off toward the original's 12 dB/oct.
    ndspChnIirMonoSetParamsLowPassFilter(ch, hz);
    ndspChnIirMonoSetEnable(ch, true);
    float hz2 = std::max(hz * 4.f, 1200.f);
    if (hz2 < 12000.f) {
        ndspChnIirBiquadSetParamsLowPassFilter(ch, hz2, 0.6f);
        ndspChnIirBiquadSetEnable(ch, true);
    } else {
        ndspChnIirBiquadSetEnable(ch, false);
    }
}

void mix(int ch, float vol, float pan) {
    float m[12] = {};
    vol = std::clamp(vol, 0.f, 1.f);
    m[0] = vol * std::min(1.f, 1.f - pan);   // the nearer side stays at full
    m[1] = vol * std::min(1.f, 1.f + pan);
    ndspChnSetMix(ch, m);
}

bool busy(int ch) {
    const Voice& v = gVoices[ch];
    return v.handle && v.wb.status != NDSP_WBUF_DONE && v.wb.status != NDSP_WBUF_FREE;
}

void streamClose(int i) {
    Stream& s = gStreams[i];
    ndspChnWaveBufClear(i);
    if (s.open) ov_clear(&s.vf);
    s.open = false;
}

bool streamOpen(int i) {
    Stream& s = gStreams[i];
    streamClose(i);
    char path[96];
    std::snprintf(path, sizeof path, "%s/%d.ogg", gDir.c_str(), s.cur.sound);
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    if (ov_open(f, &s.vf, nullptr, 0) != 0) { std::fclose(f); return false; }
    vorbis_info* vi = ov_info(&s.vf, -1);
    s.channels = vi->channels;
    if (s.cur.start > 0.f) ov_time_seek(&s.vf, (ogg_int64_t)(s.cur.start * 1000));
    ndspChnReset(i);
    ndspChnSetInterp(i, NDSP_INTERP_LINEAR);
    ndspChnSetRate(i, vi->rate * s.cur.pitch);
    ndspChnSetFormat(i, vi->channels == 2 ? NDSP_FORMAT_STEREO_PCM16 : NDSP_FORMAT_MONO_PCM16);
    mix(i, s.cur.gain * gMaster, s.cur.pan);
    applyLowPass(i, s.cur.lowPass);
    for (auto& w : s.wb) w.status = NDSP_WBUF_DONE;
    s.open = true;
    s.primed = false;
    return true;
}

bool streamFill(int i, int b) {
    Stream& s = gStreams[i];
    char* out = reinterpret_cast<char*>(s.pcm[b]);
    if (!out) return false;
    int want = kStreamFrames * s.channels * 2, got = 0, section;
    bool rewound = false;
    while (got < want) {
        long n = ov_read(&s.vf, out + got, want - got, &section);
        if (n == OV_HOLE) continue;   // a gap in the data: the decoder goes on after it
        if (n <= 0) {
            // back to the loop point; nothing to read there either (a bad offset, a failed seek) ends the stream,
            // where it would spin here for good
            if (n == 0 && s.cur.loop && !rewound) {
                const Sound& snd = gSounds[s.cur.sound];
                rewound = ov_time_seek(&s.vf, (ogg_int64_t)(snd.loopOffset * 1000)) == 0;
                if (rewound) continue;
            }
            break;
        }
        rewound = false;
        got += (int)n;
    }
    if (got <= 0) return false;
    ndspWaveBuf& w = s.wb[b];
    std::memset(&w, 0, sizeof w);
    w.data_pcm16 = s.pcm[b];
    w.nsamples = got / (s.channels * 2);
    DSP_FlushDataCache(s.pcm[b], got);
    ndspChnWaveBufAdd(i, &w);
    return true;
}

void streamThread(void*) {
    // The lock covers only taking each stream's requests: opening a file, seeking and decoding run without it, so a
    // play / stop / volume call from the game never waits on romfs or the Vorbis decoder (that was a frame hitch
    // whenever a sound started while a stream was being filled)
    while (!gQuit) {
        for (int i = 0; i < kStreams; i++) {
            Stream& s = gStreams[i];
            LightLock_Lock(&gLock);
            bool doClose = s.wantClose, doOpen = s.wantOpen;
            bool gainD = s.gainDirty, rateD = s.rateDirty, lpD = s.lpDirty;
            s.wantClose = s.wantOpen = s.gainDirty = s.rateDirty = s.lpDirty = false;
            if (doOpen) s.cur = {s.sound, s.handle, s.gain, s.pitch, s.start, s.lowPass, s.loop, s.pan};
            if (gainD) { s.cur.gain = s.gain; s.cur.pan = s.pan; }
            if (rateD) s.cur.pitch = s.pitch;
            if (lpD) s.cur.lowPass = s.lowPass;
            LightLock_Unlock(&gLock);

            if (doClose || doOpen) streamClose(i);
            if (doOpen && !streamOpen(i)) {
                LightLock_Lock(&gLock);
                if (s.handle == s.cur.handle) s.handle = 0;
                LightLock_Unlock(&gLock);
            }
            if (!s.open) continue;
            if (gainD) mix(i, s.cur.gain * gMaster, s.cur.pan);
            if (rateD) {
                vorbis_info* vi = ov_info(&s.vf, -1);
                if (vi) ndspChnSetRate(i, vi->rate * std::max(0.05f, s.cur.pitch));
            }
            if (lpD) applyLowPass(i, s.cur.lowPass);
            bool pending = false, had = false;
            for (int b = 0; b < kStreamBufs; b++)
                had |= s.wb[b].status == NDSP_WBUF_QUEUED || s.wb[b].status == NDSP_WBUF_PLAYING;
            if (!had && s.primed) gStatus.underruns++;
            s.primed = true;
            for (int b = 0; b < kStreamBufs; b++) {
                ndspWaveBuf& w = s.wb[b];
                if (w.status == NDSP_WBUF_DONE || w.status == NDSP_WBUF_FREE) {
                    if (!streamFill(i, b)) break;
                }
                pending |= w.status == NDSP_WBUF_QUEUED || w.status == NDSP_WBUF_PLAYING;
            }
            if (!pending) {   // ran out
                streamClose(i);
                LightLock_Lock(&gLock);
                if (s.handle == s.cur.handle && !s.wantOpen) s.handle = 0;
                LightLock_Unlock(&gLock);
            }
        }
        svcSleepThread(4 * 1000 * 1000);
    }
}

int playStream(int sound, float gain, float pitch, bool loop, float start) {
    // a free slot, else the oldest-requested one
    LightLock_Lock(&gLock);
    int slot = -1;
    for (int i = 0; i < kStreams && slot < 0; i++)
        if (!gStreams[i].handle) slot = i;
    if (slot < 0) {   // all busy: replace the oldest one-shot, never a loop (music, ambience) unless all loop
        for (int pass = 0; pass < 2 && slot < 0; pass++)
            for (int i = 0; i < kStreams; i++)
                if ((pass || !gStreams[i].loop) && (slot < 0 || gStreams[i].handle < gStreams[slot].handle)) slot = i;
    }
    Stream& s = gStreams[slot];
    s.sound = sound;
    s.gain = gain;
    s.pitch = pitch;
    s.loop = loop;
    s.start = start;
    s.lowPass = 0.f;
    s.pan = 0.f;
    s.wantClose = true;
    s.wantOpen = true;
    s.handle = gNextHandle++;
    int h = s.handle;
    LightLock_Unlock(&gLock);
    return h;
}

} // namespace

// No more than a channel gives: above that, fades ran at the wrong pace and a volume turned down lowered the music before the effects.
float dbToGain(float db) { return std::min(1.f, std::pow(10.f, db / 20.f)); }

bool init(bool lowMemory, const char* dir) {
    gDir = dir;
    gQuit = false;
    gStatus = Status{};
    Result r = ndspInit();
    gStatus.ndsp = (int)r;
    gOk = R_SUCCEEDED(r);
    // the index is read even without the DSP so ids/stems still resolve
    if (FILE* f = std::fopen((gDir + "/index.txt").c_str(), "r")) {
        char line[512];
        while (std::fgets(line, sizeof line, f)) {
            int id, st, lp;
            float off, len;
            char res[400] = {};
            if (std::sscanf(line, "%d %d %d %f %f %399[^\n]", &id, &st, &lp, &off, &len, res) < 5) continue;
            if (id >= (int)gSounds.size()) gSounds.resize(id + 1);
            Sound& s = gSounds[id];
            s.stream = st != 0;
            s.loop = lp != 0;
            s.loopOffset = off;
            s.length = len;
            std::string p = res;
            size_t a = p.find_last_of('/');
            if (a != std::string::npos) p = p.substr(a + 1);
            size_t d = p.find_last_of('.');
            if (d != std::string::npos) p = p.substr(0, d);
            s.stem = p;
        }
        std::fclose(f);
    }
    gStatus.sounds = (int)gSounds.size();
    if (!gOk) return false;
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    for (int id = 0; id < (int)gSounds.size(); id++) {
        Sound& s = gSounds[id];
        if (s.stream) continue;
        char path[96];
        std::snprintf(path, sizeof path, "%s/%d.pcm", gDir.c_str(), id);
        FILE* f = std::fopen(path, "rb");
        if (!f) continue;
        std::fseek(f, 0, SEEK_END);
        long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        // leave the GPU heap a reserve: buffers made later in play (skinned meshes, the counter's name)
        // come from it, and with it spent the dealer's eyes failed to allocate
        constexpr u32 kReserve = 2 * 1024 * 1024;
        // low memory (an Old 3DS): a sound over 32 KB is kept at half the rate, each pair of samples averaged
        bool half = lowMemory && size > 32 * 1024;
        long keep = half ? (size / 4) * 2 : size;
        s.pcm = size > 0 && linearSpaceFree() > (u32)keep + kReserve ? static_cast<s16*>(linearAlloc(keep)) : nullptr;
        bool read = false;
        if (s.pcm && half) {
            s16 chunk[2048];
            long n = keep / 2, at = 0;   // output samples
            while (at < n) {
                long want = std::min<long>(2048, (n - at) * 2);
                if ((long)std::fread(chunk, 2, want, f) != want) break;
                for (long k = 0; k + 1 < want; k += 2) s.pcm[at++] = (s16)(((int)chunk[k] + chunk[k + 1]) / 2);
            }
            read = at == n;
            if (read) { s.samples = (u32)n; s.rate = kRate / 2; }
        } else if (s.pcm) {
            read = std::fread(s.pcm, 1, size, f) == (size_t)size;
            if (read) s.samples = (u32)(size / 2);
        }
        if (read) {
            DSP_FlushDataCache(s.pcm, keep);
            gStatus.resident++;
        } else if (s.pcm) {
            linearFree(s.pcm);
            s.pcm = nullptr;
        }
        std::fclose(f);
    }
    LightLock_Init(&gLock);
    for (auto& s : gStreams)
        for (auto& p : s.pcm) p = static_cast<s16*>(linearAlloc(kStreamFrames * 2 * sizeof(s16)));
    // a New 3DS's spare core 2 first; an Old 3DS has only cores 0 and 1 (asking it for core 2 brought the emulator down)
    bool isNew = false;
    APT_CheckNew3DS(&isNew);
    for (int core : {2, 1, 0}) {
        if (core == 2 && !isNew) continue;
        gThread = threadCreate(streamThread, nullptr, 32 * 1024, 0x18, core, false);
        if (gThread) { gStatus.streamCore = core; break; }
    }
    return true;
}

void exit() {
    if (!gOk) { gSounds.clear(); return; }
    gQuit = true;
    if (gThread) { threadJoin(gThread, U64_MAX); threadFree(gThread); }
    for (int i = 0; i < kStreams; i++) streamClose(i);
    for (int ch = 0; ch < kChannels; ch++) ndspChnReset(ch);
    for (auto& s : gStreams)
        for (auto* p : s.pcm) if (p) linearFree(p);
    for (auto& s : gSounds) if (s.pcm) linearFree(s.pcm);
    ndspExit();
    // as before init(): it can be started again, with another folder
    gThread = nullptr;
    gOk = false;
    gSounds.clear();
    for (auto& s : gStreams) s = Stream{};
    for (auto& v : gVoices) v = Voice{};
}

const Status& status() {
    int n = 0;
    for (int c = kFirstVoice; c < kChannels; c++) n += busy(c) ? 1 : 0;
    gStatus.voices = n;
    return gStatus;
}

int find(const char* stem) {
    for (int i = 0; i < (int)gSounds.size(); i++)
        if (gSounds[i].stem == stem) return i;
    return -1;
}
bool streamed(int sound) { return sound >= 0 && sound < (int)gSounds.size() && gSounds[sound].stream; }
bool loops(int sound) { return sound >= 0 && sound < (int)gSounds.size() && gSounds[sound].loop; }

int play(int sound, float gain, float pitch, bool loop, float startSec, float endTrimSec) {
    if (!gOk || sound < 0 || sound >= (int)gSounds.size()) return 0;
    gStatus.plays++;
    Sound& s = gSounds[sound];
    if (s.stream) return playStream(sound, gain, pitch, loop, startSec);
    if (!s.pcm) return 0;
    int ch = -1;
    for (int c = kFirstVoice; c < kChannels && ch < 0; c++)
        if (!busy(c)) ch = c;
    if (ch < 0) {   // steal the oldest
        ch = kFirstVoice;
        for (int c = kFirstVoice; c < kChannels; c++)
            if (gVoices[c].started < gVoices[ch].started) ch = c;
    }
    Voice& v = gVoices[ch];
    ndspChnWaveBufClear(ch);
    ndspChnReset(ch);
    ndspChnSetInterp(ch, NDSP_INTERP_LINEAR);
    ndspChnSetRate(ch, s.rate * std::max(0.05f, pitch));
    ndspChnSetFormat(ch, NDSP_FORMAT_MONO_PCM16);
    v.sound = sound;
    v.handle = gNextHandle++;
    v.gain = gain;
    v.pan = 0.f;
    v.started = svcGetSystemTick();
    mix(ch, gain * gMaster, 0.f);
    u32 skip = std::min<u32>(s.samples, (u32)(std::max(0.f, startSec) * s.rate));
    std::memset(&v.wb, 0, sizeof v.wb);
    v.wb.data_pcm16 = s.pcm + skip;
    u32 trim = std::min<u32>(s.samples - skip, (u32)(std::max(0.f, endTrimSec) * s.rate));
    v.wb.nsamples = s.samples - skip - trim;
    v.wb.looping = loop;
    if (v.wb.nsamples == 0) { v.handle = 0; return 0; }
    ndspChnWaveBufAdd(ch, &v.wb);
    return v.handle;
}

void stop(int handle) {
    if (!gOk || !handle) return;
    for (int c = kFirstVoice; c < kChannels; c++)
        if (gVoices[c].handle == handle) { ndspChnWaveBufClear(c); gVoices[c].handle = 0; }
    LightLock_Lock(&gLock);
    for (auto& s : gStreams)
        if (s.handle == handle) { s.wantClose = true; s.wantOpen = false; s.handle = 0; }
    LightLock_Unlock(&gLock);
}

void stopSound(int sound) {
    if (!gOk) return;
    for (int c = kFirstVoice; c < kChannels; c++)
        if (gVoices[c].handle && gVoices[c].sound == sound) { ndspChnWaveBufClear(c); gVoices[c].handle = 0; }
    LightLock_Lock(&gLock);
    for (auto& s : gStreams)
        if (s.handle && s.sound == sound) { s.wantClose = true; s.wantOpen = false; s.handle = 0; }
    LightLock_Unlock(&gLock);
}

bool playing(int handle) {
    if (!gOk || !handle) return false;
    for (int c = kFirstVoice; c < kChannels; c++)
        if (gVoices[c].handle == handle) return busy(c);
    LightLock_Lock(&gLock);
    bool on = false;
    for (auto& s : gStreams) on |= s.handle == handle;
    LightLock_Unlock(&gLock);
    return on;
}

void setGain(int handle, float gain) {
    if (!gOk || !handle) return;
    for (int c = kFirstVoice; c < kChannels; c++)
        if (gVoices[c].handle == handle) { gVoices[c].gain = gain; mix(c, gain * gMaster, gVoices[c].pan); }
    LightLock_Lock(&gLock);
    for (auto& s : gStreams)
        if (s.handle == handle) { s.gain = gain; s.gainDirty = true; }
    LightLock_Unlock(&gLock);
}

void setPan(int handle, float pan) {
    if (!gOk || !handle) return;
    pan = std::clamp(pan, -1.f, 1.f);
    for (int c = kFirstVoice; c < kChannels; c++)
        if (gVoices[c].handle == handle) { gVoices[c].pan = pan; mix(c, gVoices[c].gain * gMaster, pan); }
    LightLock_Lock(&gLock);
    for (auto& s : gStreams)
        if (s.handle == handle) { s.pan = pan; s.gainDirty = true; }
    LightLock_Unlock(&gLock);
}

void setPitch(int handle, float pitch) {
    if (!gOk || !handle) return;
    for (int c = kFirstVoice; c < kChannels; c++)
        if (gVoices[c].handle == handle && gVoices[c].sound >= 0)
            ndspChnSetRate(c, gSounds[gVoices[c].sound].rate * std::max(0.05f, pitch));
    LightLock_Lock(&gLock);
    for (auto& s : gStreams)
        if (s.handle == handle) { s.pitch = pitch; s.rateDirty = true; }
    LightLock_Unlock(&gLock);
}

void setLowPass(int handle, float hz) {
    if (!gOk || !handle) return;
    LightLock_Lock(&gLock);
    for (auto& s : gStreams)
        if (s.handle == handle) { s.lowPass = hz; s.lpDirty = true; }
    LightLock_Unlock(&gLock);
}

void stopAll() {
    if (!gOk) return;
    for (int c = kFirstVoice; c < kChannels; c++) { ndspChnWaveBufClear(c); gVoices[c].handle = 0; }
    LightLock_Lock(&gLock);
    for (auto& s : gStreams) { s.wantClose = true; s.wantOpen = false; s.handle = 0; }
    LightLock_Unlock(&gLock);
}

void setMaster(float gain) {
    gMaster = std::clamp(gain, 0.f, 1.f);
    for (int c = kFirstVoice; c < kChannels; c++) if (gVoices[c].handle) mix(c, gVoices[c].gain * gMaster, gVoices[c].pan);
    LightLock_Lock(&gLock);
    for (auto& s : gStreams) s.gainDirty = true;
    LightLock_Unlock(&gLock);
}

} // namespace audio
