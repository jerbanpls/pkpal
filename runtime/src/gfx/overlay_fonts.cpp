// SPDX-License-Identifier: GPL-3.0-or-later
// Dear ImGui overlay: letters its own font lacks. The built-in font has Latin letters only, so a Korean, Japanese or Chinese name on the
// on-screen keyboard was a row of '?'. The system's own font is read then, and only then: none is shipped, and it takes some 20 MB.
#include "overlay_impl.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace nxrt::gfx {
using namespace overlay_detail;

namespace {

namespace fs = std::filesystem;

// Korean, Japanese and Chinese letters, their punctuation and full-width forms (all below U+10000: ImGui's characters have 16 bits here).
bool is_cjk(char32_t c) {
    return (c >= 0x1100 && c < 0x1200) || (c >= 0x2E80 && c < 0xA000) || (c >= 0xA960 && c < 0xA980) || (c >= 0xAC00 && c < 0xD800) ||
           (c >= 0xF900 && c < 0xFB00) || (c >= 0xFE30 && c < 0xFE50) || (c >= 0xFF00 && c < 0xFFF0);
}

// The fonts to try, the likeliest first. A path may name a file that is not there.
std::vector<std::string> system_fonts() {
#if defined(_WIN32)
    const char* root = std::getenv("SystemRoot");
    const std::string dir = std::string(root && *root ? root : "C:\\Windows") + "\\Fonts\\";
    return {dir + "malgun.ttf", dir + "YuGothM.ttc", dir + "msgothic.ttc", dir + "msyh.ttc", dir + "msjh.ttc"};
#elif defined(__APPLE__)
    return {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf", "/Library/Fonts/Arial Unicode.ttf", "/System/Library/Fonts/AppleSDGothicNeo.ttc",
            "/System/Library/Fonts/Hiragino Sans GB.ttc", "/System/Library/Fonts/STHeiti Light.ttc"};
#elif defined(__ANDROID__)
    return {"/system/fonts/NotoSansCJK-Regular.ttc", "/system/fonts/DroidSansFallback.ttf"};
#else
    // every distribution has its own folders, the file names are the same; /run/host: the PC's fonts inside Steam's container and Flatpak
    constexpr std::array names = {"NotoSansCJK-Regular.ttc", "NotoSansCJKjp-Regular.otf", "NotoSansCJKkr-Regular.otf", "NotoSansCJKsc-Regular.otf",
                                  "DroidSansFallbackFull.ttf", "DroidSansFallback.ttf", "NanumGothic.ttf", "wqy-microhei.ttc"};
    std::vector<fs::path> dirs = {"/usr/share/fonts", "/usr/local/share/fonts", "/run/host/fonts", "/run/host/user-fonts", "/run/current-system/sw/share/X11/fonts"};
    if (const char* home = std::getenv("HOME"); home && *home) dirs.push_back(fs::path(home) / ".local/share/fonts");
    std::array<std::string, names.size()> found;
    for (const fs::path& dir : dirs) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            const auto at = std::ranges::find(names, it->path().filename().string());
            if (at != names.end() && found[at - names.begin()].empty()) found[at - names.begin()] = it->path().string();
        }
    }
    std::vector<std::string> out;
    for (std::string& f : found)
        if (!f.empty()) out.push_back(std::move(f));
    return out;
#endif
}

// The file's first font has outlines ImGui's reader knows: "glyf", or "CFF " but not the CFF2 of the variable Noto fonts.
bool readable(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    const auto number = [&f](int bytes) {
        uint32_t v = 0;
        for (int i = 0; i < bytes; ++i) v = v << 8 | static_cast<uint8_t>(f.get());
        return v;
    };
    constexpr uint32_t kCollection = 0x74746366, kGlyf = 0x676C7966, kCff = 0x43464620;   // "ttcf", "glyf", "CFF "
    if (number(4) == kCollection) {
        f.seekg(12);              // the offset of the first font
        f.seekg(number(4) + 4);   // past its version
    }
    const uint32_t tables = number(2);
    f.seekg(6, std::ios::cur);
    for (uint32_t i = 0; f && i < tables; ++i) {
        const uint32_t tag = number(4);
        if (f && (tag == kGlyf || tag == kCff)) return true;
        f.seekg(12, std::ios::cur);
    }
    return false;
}

}  // namespace

void Overlay::Impl::kb_load_fonts() {
    std::lock_guard<std::mutex> lk(kb_mu);
    if (!kb_id || (fonts_listed && fonts_left.empty())) return;
    ImFont* font = ImGui::GetIO().Fonts->Fonts[0];
    const auto lacking = [&] {
        const auto lacks = [font](char32_t c) { return is_cjk(c) && !font->IsGlyphInFont(static_cast<ImWchar>(c)); };
        if (std::ranges::any_of(kb_text, lacks)) return true;
        for (const std::string* t : {&kb_req.title, &kb_req.header, &kb_req.sub, &kb_req.guide, &kb_req.refused, &kb_req.ok_text})
            if (std::ranges::any_of(utf8_to_u32(*t), lacks)) return true;
        return false;
    };
    while (lacking()) {
        if (!fonts_listed) {
            fonts_listed = true;
            fonts_left = system_fonts();
        }
        if (fonts_left.empty()) {
            NXLOG_W(kTag, "on-screen keyboard: no font of this system has all of the text's letters, they show as '?'");
            return;
        }
        const std::string path = std::move(fonts_left.front());
        fonts_left.erase(fonts_left.begin());
        ImFontConfig cfg;
        cfg.MergeMode = true;
        cfg.DstFont = font;
        cfg.Flags |= ImFontFlags_NoLoadError;
        const bool added = readable(path) && ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), 0.f, &cfg);
        NXLOG_I(kTag, "on-screen keyboard: letters from the system's font %s: %s", path.c_str(), added ? "added" : "not there or not readable");
    }
}

}  // namespace nxrt::gfx
