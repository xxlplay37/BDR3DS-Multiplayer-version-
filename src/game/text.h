// Game strings by key, from romfs/data/text_<LOCALE>.txt (exported from the user's own game by
// tools/godot/strings.gd). Missing keys fall back to the key itself.
#pragma once
#include <cstdio>
#include <string>
#include <unordered_map>

namespace br::game {

class Text {
public:
    bool load(const char* path) {
        FILE* f = std::fopen(path, "rb");
        if (!f) return false;
        char buf[1024];
        while (std::fgets(buf, sizeof buf, f)) {
            std::string line(buf);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
            size_t bar = line.find('|');
            if (bar == std::string::npos) continue;
            std::string v = line.substr(bar + 1);
            for (size_t p; (p = v.find("\\n")) != std::string::npos;) v.replace(p, 2, "\n");
            map_[line.substr(0, bar)] = v;
        }
        std::fclose(f);
        // text dumped from v1.2.0 still quotes the old medicine odds (rules.h kMedicineHeal)
        auto med = map_.find("MEDICINE DESC");
        if (med != map_.end()) {
            size_t p = med->second.find("40%");
            if (p != std::string::npos) med->second.replace(p, 3, "50%");
        }
        return true;
    }
    // A line with a number in it. v2.2.0 marks its place ("%s LIVE ROUNDS."); v1.2.0 has none and the number
    // goes in front. An empty `num` (the burner phone) leaves just the words.
    std::string with(const std::string& key, const std::string& num) const {
        std::string s = (*this)(key);
        size_t p = s.find("%s");
        if (p != std::string::npos) s.replace(p, 2, num);
        else if (!num.empty()) s = num + " " + s;
        size_t a = s.find_first_not_of(' ');
        return a == std::string::npos ? "" : s.substr(a);
    }
    const std::string& operator()(const std::string& key) const {
        auto it = map_.find(key);
        if (it != map_.end()) return it->second;
        static std::string tmp;
        tmp = key;
        return tmp;
    }

private:
    std::unordered_map<std::string, std::string> map_;
};

} // namespace br::game
