#include "game/layout.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace br::game {

namespace {

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        size_t b = s.find(sep, a);
        out.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

Vec3 vec(const std::string& s) {
    Vec3 v;
    std::sscanf(s.c_str(), "%f %f %f", &v.x, &v.y, &v.z);
    return v;
}

} // namespace

Item itemFromName(const std::string& name) {
    for (int i = 1; i < kItemCount; i++)
        if (name == itemName((Item)i)) return (Item)i;
    return Item::None;
}

bool Layout::load(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    char buf[1024];
    while (std::fgets(buf, sizeof buf, f)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        auto p = split(line, '|');
        if (p.empty()) continue;
        const std::string& k = p[0];
        if (k == "socket" && p.size() >= 5) {
            sockets.push_back({p[1], vec(p[2]), vec(p[3]), (float)std::atof(p[4].c_str())});
        } else if (k == "blinker" && p.size() >= 6) {
            Blinker b;
            b.mesh = p[1];
            b.mat[0] = std::atoi(p[2].c_str());
            b.mat[1] = std::atoi(p[3].c_str());
            b.delayMin = (float)std::atof(p[4].c_str());
            b.delayMax = (float)std::atof(p[5].c_str());
            blinkers.push_back(b);
        } else if (k == "label" && p.size() >= 9) {
            LabelBake b;
            b.path = p[1];
            b.w = std::atoi(p[2].c_str()); b.h = std::atoi(p[3].c_str());
            b.raster = std::atoi(p[4].c_str()); b.pad = std::atoi(p[5].c_str());
            b.align = std::atoi(p[6].c_str()); b.ascent = std::atoi(p[7].c_str()); b.descent = std::atoi(p[8].c_str());
            labelBakes.push_back(b);
        } else if (k == "crticon" && p.size() >= 5) {
            crtIcons.push_back({p[1], std::atoi(p[2].c_str()), std::atoi(p[3].c_str()), std::atoi(p[4].c_str())});
        } else if (k == "shelldrop") {
            for (size_t i = 1; i < p.size(); i++) shellDrop.push_back(std::atoi(p[i].c_str()));
        } else if (k == "usesnd" && p.size() >= 3) {
            int id = std::atoi(p[2].c_str());
            if (p[1] == "burnerphone") useBurner = id;
            else if (p[1] == "inverter") useInverter = id;
            else if (p[1] == "medicine") useMedicine = id;
            else if (p[1] == "adrenaline") useAdrenaline = id;
            else if (p[1] == "meddeathplayer") medDeathPlayer = id;
            else if (p[1] == "meddeathdealer") medDeathDealer = id;
            else if (p[1] == "bladeopen") bladeOpen = id;
            else if (p[1] == "bladeclose") bladeClose = id;
            else if (p[1].rfind("defiberror", 0) == 0) defibError.push_back(id);
            else if (p[1].rfind("pickup:", 0) == 0) pickupSnd[p[1].substr(7)] = id;
        } else if (k == "snd" && p.size() >= 3) {
            std::vector<int>& v = scriptSnd[p[1]];
            for (size_t i = 2; i < p.size(); i++) v.push_back(std::atoi(p[i].c_str()));
        } else if (k == "spk" && p.size() >= 3) {
            scriptSpk[p[1]] = p[2];
        } else if (k == "poly" && p.size() >= 2) {
            polyphonic.push_back(p[1]);
        } else if (k == "cracks") {
            for (size_t i = 1; i < p.size(); i++) cracks.push_back(std::atoi(p[i].c_str()));
        } else if (k == "music" && p.size() >= 5) {
            int b = std::atoi(p[1].c_str());
            if (b >= 0 && b < 3) {
                music[b].sound = std::atoi(p[2].c_str());
                music[b].secondLoop = std::atoi(p[3].c_str());
                music[b].lowPass = (float)std::atof(p[4].c_str());
                if (p.size() >= 6) music[b].bpmIncrement = (float)std::atof(p[5].c_str());
            }
        } else if (k == "hover" && p.size() >= 6) {
            for (int side = 0; side < 2; side++)
                for (int i = 0; i < kItemCount; i++) {
                    ItemPlace& ip = items[side][i];
                    if (ip.scene != p[1]) continue;
                    ip.hoverAxis = p[2] == "x" ? 0 : p[2] == "z" ? 2 : 1;
                    ip.hoverFrom = (float)std::atof(p[3].c_str());
                    ip.hoverTo = (float)std::atof(p[4].c_str());
                    ip.hoverDur = (float)std::atof(p[5].c_str());
                }
        } else if (k == "roundpos" && p.size() >= 3) {
            int i = std::atoi(p[1].c_str());
            if (i >= 0 && i < 4) roundPos[i] = vec(p[2]);
        } else if (k == "shellpos" && p.size() >= 2) {
            shellSlots.push_back(vec(p[1]));
        } else if (k == "shellparent" && p.size() >= 2) {
            shellParent = p[1];
        } else if (k == "itemparent" && p.size() >= 2) {
            itemParent = p[1];
        } else if (k == "grid" && p.size() >= 4) {
            int side = p[1] == "d" ? 1 : 0, i = std::atoi(p[2].c_str());
            if (i >= 0 && i < kGridSlots) grid[side][i] = p[3];
        } else if (k == "item" && p.size() >= 10) {
            int side = p[1] == "d" ? 1 : 0;
            Item it = itemFromName(p[2]);
            if (it == Item::None) continue;
            ItemPlace& ip = items[side][(int)it];
            ip.scene = p[3];
            ip.inHandPos = vec(p[4]); ip.inHandRot = vec(p[5]);
            ip.briefcasePos = vec(p[6]); ip.briefcaseRot = vec(p[7]);
            ip.offsetPos = vec(p[8]); ip.offsetRot = vec(p[9]);
        } else if (k == "health" && p.size() >= 4) {
            int side = p[1] == "d" ? 1 : 0, i = std::atoi(p[2].c_str());
            if (i >= 0 && i < 7) health[side][i] = p[3];
        } else if (k == "eject" && p.size() >= 5) {
            int side = p[1] == "d" ? 1 : 0;
            eject[side] = {p[2], p[3], p[4]};
        } else if (k == "shellcolor" && p.size() >= 3) {
            shellColor[p[1] == "live" ? 1 : 0] = vec(p[2]);
        }
    }
    std::fclose(f);
    return !sockets.empty();
}

const CamSocket* Layout::socket(const std::string& name) const {
    for (const CamSocket& s : sockets)
        if (s.name == name) return &s;
    return nullptr;
}

} // namespace br::game
