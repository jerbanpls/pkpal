// SPDX-License-Identifier: GPL-3.0-or-later
// Log lines about save files that are not there (fs_save_missing.h).
#include "fs_save_missing.h"

#include <algorithm>
#include <mutex>
#include <set>
#include <vector>

#include "nxrt/log.h"

namespace nxrt::services::fs {
namespace {

constexpr size_t kMaxNamed = 12;       // copies named in one folder's line, the others are counted
constexpr size_t kMaxMissing = 200;    // missing files logged in a run

struct Told {
    std::mutex mu;
    std::set<std::string> folders, files;   // label + path
};
Told& told() {
    static Told t;
    return t;
}

// "NAME 2.BIN" and "NAME (2).BIN" -> "NAME.BIN"; empty when `name` is no numbered copy.
std::string original_of(const std::string& name) {
    const size_t dot = name.rfind('.');
    const std::string stem = name.substr(0, dot), ext = dot == std::string::npos ? std::string() : name.substr(dot);
    const size_t gap = stem.rfind(' ');
    if (gap == std::string::npos || gap == 0) return {};
    std::string number = stem.substr(gap + 1);
    if (number.size() > 2 && number.front() == '(' && number.back() == ')') number = number.substr(1, number.size() - 2);
    if (number.empty() || number.size() > 3 || !std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; })) return {};
    return stem.substr(0, gap) + ext;
}

struct Copy {
    std::string copy, original;
};
// The files of `items` whose original name is not in the folder.
std::vector<Copy> orphans(const std::vector<DirItem>& items) {
    std::set<std::string> names;
    for (const DirItem& it : items) names.insert(it.name);
    std::vector<Copy> out;
    for (const DirItem& it : items) {
        if (it.is_dir) continue;
        std::string original = original_of(it.name);
        if (!original.empty() && !names.count(original)) out.push_back({it.name, std::move(original)});
    }
    return out;
}

void scan(Volume& save, const std::string& label, const std::string& folder) {
    std::vector<DirItem> items;
    if (save.list_dir(folder, &items)) return;
    const std::vector<Copy> lost = orphans(items);
    bool first = false;
    if (!lost.empty()) {
        std::lock_guard<std::mutex> lk(told().mu);
        first = told().folders.insert(label + folder).second;
    }
    if (first) {
        std::string names;
        for (size_t i = 0; i < lost.size() && i < kMaxNamed; ++i)
            names += (i ? ", '" : "'") + lost[i].copy + "' (the game looks for '" + lost[i].original + "')";
        if (lost.size() > kMaxNamed) names += " and " + std::to_string(lost.size() - kMaxNamed) + " more";
        NXLOG_W("fs", "%s%s: %zu save files exist only as a numbered copy, the game does not find them: %s. A program that syncs or copies the save folder makes such names; nothing was changed",
                label.c_str(), folder.c_str(), lost.size(), names.c_str());
    }
    for (const DirItem& it : items)
        if (it.is_dir) scan(save, label, (folder == "/" ? "" : folder) + "/" + it.name);
}

}  // namespace

void note_copied_save_files(Volume& save, const std::string& label) { scan(save, label, "/"); }

void note_missing_save_file(Volume& save, const std::string& label, const std::string& path) {
    size_t n = 0;
    {
        std::lock_guard<std::mutex> lk(told().mu);
        std::set<std::string>& files = told().files;
        if (files.size() >= kMaxMissing || !files.insert(label + path).second) return;
        n = files.size();
    }
    const size_t slash = path.rfind('/');
    const std::string folder = slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
    const std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);
    std::string copy;
    std::vector<DirItem> items;
    if (save.list_dir(folder, &items) == 0)
        for (const Copy& c : orphans(items))
            if (c.original == name) copy = ", only its copy '" + c.copy + "' is there";
    NXLOG_W("fs", "%s%s: the game opens this save file and it is not there%s%s", label.c_str(), path.c_str(), copy.c_str(),
            n == kMaxMissing ? " (later missing files are not logged)" : "");
}

}  // namespace nxrt::services::fs
