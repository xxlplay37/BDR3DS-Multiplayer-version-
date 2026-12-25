// Buckshot Roulette 3DS - the multiplayer table's settings: positions, timings, sounds and texts, as tools/pack_table.py
// read them out of the original's scenes (romfs:/table/data/table.txt).
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "engine/math.h"

namespace br::game {

class TableData {
public:
    struct Socket { Vec3 pos, rot; float fov = 60.f; };   // where a camera stands, in its seat's frame
    struct Lamp { std::string node; float r1 = 1.f, r2 = 1.f; };
    struct Speaker { int falloff = 0; bool poly = false; float far = 0.f; };   // falloff: Godot's attenuation_model; far: its max_distance

    bool load(const std::string& path) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        char buf[2048];
        while (std::fgets(buf, sizeof buf, f)) {
            buf[std::strcspn(buf, "\r\n")] = 0;
            std::vector<std::string> p(1);
            for (const char* c = buf; *c; c++) {
                if (*c == '|') p.emplace_back(); else p.back() += *c;
            }
            if (p.size() < 3) continue;
            if (p[0] == "n") num_[p[1]] = floats(p[2]);
            else if (p[0] == "s") snd_[p[1]] = ints(p[2]);
            else if (p[0] == "t") tex_[p[1]] = std::atoi(p[2].c_str());
            else if (p[0] == "w") word_[p[1]] = p[2];
            else if (p[0] == "c" && p.size() >= 5) {   // a name given twice: the later one, as the original's search
                const auto a = floats(p[2]), r = floats(p[3]);
                if (a.size() == 3 && r.size() == 3) socket_[p[1]] = {{a[0], a[1], a[2]}, {r[0], r[1], r[2]}, (float)std::atof(p[4].c_str())};
            } else if (p[0] == "meter" && p.size() >= 4) { const int bar = std::atoi(p[2].c_str()) != 0, k = std::atoi(p[3].c_str()); if (k >= 0 && k < 10) meters[bar][k] = p[1];
            } else if (p[0] == "lamp" && p.size() >= 4) lamps.push_back({p[1], (float)std::atof(p[2].c_str()), (float)std::atof(p[3].c_str())});
            else if (p[0] == "a" && p.size() >= 4) {
                const auto v = ints(p[3]);
                if (v.size() == 3) speaker_[p[1] + "|" + p[2]] = {v[0], v[1] > 1, (float)v[2]};
            }
        }
        std::fclose(f);
        return !num_.empty() && !socket_.empty();
    }

    // missing: noted, so that a test can tell
    float n(const std::string& key, float otherwise = 0.f) const {
        auto it = num_.find(key);
        if (it == num_.end() || it->second.empty()) { missing_.push_back(key); return otherwise; }
        return it->second[0];
    }
    Vec3 v(const std::string& key, int i = 0) const {   // the i-th of a list of vectors
        auto it = num_.find(key);
        if (it == num_.end() || (int)it->second.size() < i * 3 + 3) { missing_.push_back(key); return {}; }
        return {it->second[i * 3], it->second[i * 3 + 1], it->second[i * 3 + 2]};
    }
    float at(const std::string& key, int i) const {     // the i-th of a list of numbers
        auto it = num_.find(key);
        if (it == num_.end() || i >= (int)it->second.size()) { missing_.push_back(key); return 0.f; }
        return it->second[i];
    }
    bool has(const std::string& key) const { return num_.count(key) != 0; }
    int s(const std::string& key, unsigned pick = 0) const {   // a sound; one of several with a random pick
        auto it = snd_.find(key);
        if (it == snd_.end() || it->second.empty()) { missing_.push_back(key); return -1; }
        return it->second[pick % it->second.size()];
    }
    int t(const std::string& key) const {
        auto it = tex_.find(key);
        if (it == tex_.end()) { missing_.push_back(key); return -1; }
        return it->second;
    }
    std::string w(const std::string& key) const {
        auto it = word_.find(key);
        if (it == word_.end()) { missing_.push_back(key); return ""; }
        return it->second;
    }
    const Socket* socket(const std::string& name) const {
        auto it = socket_.find(name);
        if (it == socket_.end()) { missing_.push_back("camera " + name); return nullptr; }
        return &it->second;
    }
    Speaker speaker(bool room, const char* name) const {
        auto it = speaker_.find((room ? "room|" : "player|") + std::string(name));
        return it == speaker_.end() ? Speaker{} : it->second;
    }
    void miss(const std::string& what) const { missing_.push_back(what); }
    const std::vector<std::string>& missing() const { return missing_; }

    std::vector<Lamp> lamps;
    std::string meters[2][10];   // the audio device's level meters, light by light

private:
    static std::vector<float> floats(const std::string& s) {
        std::vector<float> out;
        const char* c = s.c_str();
        for (char* e; ; c = e) { float x = std::strtof(c, &e); if (e == c) break; out.push_back(x); }
        return out;
    }
    static std::vector<int> ints(const std::string& s) {
        std::vector<int> out;
        for (float x : floats(s)) out.push_back((int)x);
        return out;
    }
    std::map<std::string, std::vector<float>> num_;
    std::map<std::string, std::vector<int>> snd_;
    std::map<std::string, int> tex_;
    std::map<std::string, std::string> word_;
    std::map<std::string, Socket> socket_;
    std::map<std::string, Speaker> speaker_;
    mutable std::vector<std::string> missing_;
};

} // namespace br::game
