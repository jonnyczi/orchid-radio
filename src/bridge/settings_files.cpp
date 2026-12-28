#include "bridge/settings_files.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

namespace Orchid::SettingsFiles {

static std::string folder(const std::string& card) { return card + "/OrchidRadio/settings"; }

std::vector<std::string> list(const std::string& card, size_t max) {
    std::vector<std::string> out;
    for (const std::string& path : {folder(card), card, card + "/Download"}) {
        DIR* dir = opendir(path.c_str());
        if (!dir) continue;
        const size_t first = out.size();
        while (const dirent* entry = readdir(dir)) {
            const size_t n = strlen(entry->d_name);
            // Names starting with a dot are leftovers from a Mac.
            if (n < 5 || entry->d_name[0] == '.' || strcasecmp(entry->d_name + n - 4, ".cfg") || out.size() >= max) continue;
            out.push_back(path + "/" + entry->d_name);
        }
        closedir(dir);
        std::sort(out.begin() + first, out.end());
    }
    return out;
}

std::string add(const std::string& card, const std::string& name, const std::string& data) {
    mkdir((card + "/OrchidRadio").c_str(), 0777);
    mkdir(folder(card).c_str(), 0777);
    std::string safe;
    for (const char c : name) safe += strchr("\\/:*?\"<>|", c) || (unsigned char)c < ' ' ? '_' : c;
    for (int n = 1; n < 100; ++n) {
        const std::string path = folder(card) + "/" + safe + (n > 1 ? "-" + std::to_string(n) : "") + ".cfg";
        struct stat st;
        if (!stat(path.c_str(), &st)) continue; // never overwrite
        FILE* f = fopen(path.c_str(), "wb");
        if (!f) return "";
        const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
        return fclose(f) == 0 && ok ? path : "";
    }
    return "";
}

std::string read(const std::string& path) {
    std::string out;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return out;
    char part[256];
    size_t n;
    while ((n = fread(part, 1, sizeof(part), f)) > 0 && out.size() < 16384) out.append(part, n); // far more than one can hold
    fclose(f);
    return out;
}

} // namespace Orchid::SettingsFiles
