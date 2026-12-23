// SPDX-License-Identifier: GPL-3.0-or-later
// recompia-world: clean-room terminal client process (connects directly to recompia-server; no solo mode, no save writes).
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/game.h"
#include "nxrt/gfx.h"
#include "nxrt/input_source.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/module.h"
#include "nxrt/nup.h"
#include "nxrt/nvn.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/nxmodule.h"
#include "nxrt/platform.h"
#include "nxrt/play.h"
#include "nxrt/runtime.h"
#include "nxrt/services.h"

#include "pkp/core/pkp_game.h"
#include "nx_modules.gen.h"

#ifdef PKP_RT_DLL
#include "pkp_rt_api.h"
#else
extern "C" {
#define NX_MODULE_DECL(name, file, base) extern const NxModule nxmod_##name; extern const uint32_t nxmod_##name##_abi;
NX_MODULES(NX_MODULE_DECL)
#undef NX_MODULE_DECL
}
#endif

#ifndef PKP_EXEFS_DEFAULT
#define PKP_EXEFS_DEFAULT "game/exefs"
#endif

#ifndef PKP_VERSION
#define PKP_VERSION "dev"
#endif

namespace {

struct GameModule {
    const char* file;
    const NxModule* nx;
    const uint32_t* abi;
    uint64_t base;
};

#ifdef PKP_RT_DLL
GameModule kModules[] = {
#define NX_MODULE_ROW(name, file, base) {file, nullptr, nullptr, base},
    NX_MODULES(NX_MODULE_ROW)
#undef NX_MODULE_ROW
};
#else
const GameModule kModules[] = {
#define NX_MODULE_ROW(name, file, base) {file, &nxmod_##name, &nxmod_##name##_abi, base},
    NX_MODULES(NX_MODULE_ROW)
#undef NX_MODULE_ROW
};
#endif

std::unique_ptr<nxrt::gfx::Device> g_gfx_device;
std::unique_ptr<nxrt::gfx::Renderer> g_gfx_renderer;

[[noreturn]] void die(const char* fmt, const char* a = "", const char* b = "") {
    NXLOG_E("boot", fmt, a, b);
    nxrt::log_flush();
    std::fprintf(stderr, "recompia-world: ");
    std::fprintf(stderr, fmt, a, b);
    std::fprintf(stderr, "\n");
#ifdef PKP_GUI_SUBSYSTEM
    char msg[1024];
    std::snprintf(msg, sizeof msg, fmt, a, b);
    MessageBoxA(nullptr, msg, "PKPal World", MB_OK | MB_ICONERROR);
#endif
    TerminateProcess(GetCurrentProcess(), 1);
    for (;;) {}
}

std::wstring widen_utf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string narrow_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring exe_dir() {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    const size_t slash = buf.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : buf.substr(0, slash);
}
bool file_exists(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
std::wstring join_wide(const std::wstring& dir, const wchar_t* name) {
#ifdef _WIN32
    return dir + L"\\" + name;
#else
    return dir + L"/" + name;
#endif
}
std::string join_path(const std::string& dir, const char* file) {
    if (dir.empty()) return file;
    const char last = dir.back();
    if (last == '/' || last == '\\') return dir + file;
#ifdef _WIN32
    return dir + "\\" + file;
#else
    return dir + "/" + file;
#endif
}
std::string absolute_utf8(const std::string& p) {
    const std::wstring w = widen_utf8(p);
    std::wstring buf(32768, L'\0');
    const DWORD n = GetFullPathNameW(w.c_str(), static_cast<DWORD>(buf.size()), buf.data(), nullptr);
    if (!n || n >= buf.size()) return p;
    buf.resize(n);
    return narrow_utf8(buf);
}

DWORD WINAPI deadline_thread(LPVOID p) {
    Sleep(static_cast<DWORD>(reinterpret_cast<uintptr_t>(p)));
    NXLOG_W("boot", "recompia-world: max_seconds reached; ending process");
    nxrt::log_flush();
    TerminateProcess(GetCurrentProcess(), 124);
    return 0;
}

// [boot] press = "LUP@34:3000,X@39:300,B@41:300": scripted buttons and left-stick pushes for headless bot tests.
struct ScriptedPress { uint64_t bit = 0; int32_t lx = 0, ly = 0; double at = 0; int hold_ms = 300; };
std::shared_ptr<nxrt::hid::ManualInputSource> g_pad;
std::vector<ScriptedPress> g_presses;
DWORD WINAPI press_thread(LPVOID) {
    const ULONGLONG t0 = GetTickCount64();
    for (const ScriptedPress& p : g_presses) {
        const ULONGLONG due = t0 + static_cast<ULONGLONG>(p.at * 1000);
        for (ULONGLONG now = GetTickCount64(); now < due; now = GetTickCount64()) Sleep(static_cast<DWORD>(due - now > 50 ? 50 : due - now));
        NXLOG_I("boot", "scripted input at %.1f s (bit 0x%llx, lstick %d,%d, hold %d ms)", p.at,
                static_cast<unsigned long long>(p.bit), p.lx, p.ly, p.hold_ms);
        if (p.bit) g_pad->press(0, p.bit);
        if (p.lx || p.ly) {
            auto snap = g_pad->get();
            snap.npad[0].left.x = p.lx;
            snap.npad[0].left.y = p.ly;
            g_pad->set(snap);
        }
        Sleep(p.hold_ms);
        if (p.bit) g_pad->release(0, p.bit);
        if (p.lx || p.ly) {
            auto snap = g_pad->get();
            snap.npad[0].left.x = 0;
            snap.npad[0].left.y = 0;
            g_pad->set(snap);
        }
    }
    return 0;
}
void parse_presses(const std::string& spec) {
    using namespace nxrt::hid;
    static const struct { const char* n; NpadButtonBit b; } names[] = {
        {"A", kBtnA}, {"B", kBtnB}, {"X", kBtnX}, {"Y", kBtnY}, {"PLUS", kBtnPlus}, {"MINUS", kBtnMinus},
        {"UP", kBtnUp}, {"DOWN", kBtnDown}, {"LEFT", kBtnLeft}, {"RIGHT", kBtnRight},
        {"L", kBtnL}, {"R", kBtnR}, {"ZL", kBtnZL}, {"ZR", kBtnZR}};
    size_t i = 0;
    while (i < spec.size()) {
        size_t j = spec.find(',', i);
        if (j == std::string::npos) j = spec.size();
        const std::string item = spec.substr(i, j - i);
        i = j + 1;
        const size_t at = item.find('@');
        if (at == std::string::npos) continue;
        const std::string name = item.substr(0, at);
        const size_t colon = item.find(':', at);
        ScriptedPress sp;
        sp.at = std::atof(item.c_str() + at + 1);
        sp.hold_ms = colon == std::string::npos ? 300 : std::atoi(item.c_str() + colon + 1);
        if (name == "LUP") sp.ly = 32000;
        else if (name == "LDOWN") sp.ly = -32000;
        else if (name == "LLEFT") sp.lx = -32000;
        else if (name == "LRIGHT") sp.lx = 32000;
        else { for (const auto& e : names) if (name == e.n) sp.bit = btn(e.b); }
        if (sp.bit || sp.lx || sp.ly) g_presses.push_back(sp);
    }
}

DWORD WINAPI shot_thread(LPVOID) {
    const int64_t first = nxrt::config_get_int("boot", "screenshot_at", 0);
    const int64_t every = nxrt::config_get_int("boot", "screenshot_every", 0);
    int n = 0;
    Sleep(static_cast<DWORD>(first * 1000));
    for (;;) {
        if (g_gfx_renderer) {
            char path[64];
            std::snprintf(path, sizeof path, "shot_%d.png", n++);
            g_gfx_renderer->request_screenshot(path);
            NXLOG_I("boot", "screenshot requested: %s", path);
        }
        if (every <= 0) break;
        Sleep(static_cast<DWORD>(every * 1000));
    }
    return 0;
}

}  // namespace

#ifdef PKP_RT_DLL
extern "C" const uint32_t pkp_rt_api = PKP_RT_API;
extern "C" int pkp_rt_main(int argc, char** argv, const PkpRtModules* mods) {
    if (!mods || mods->size != sizeof(PkpRtModules) || mods->api != PKP_RT_API) {
        char text[256];
        std::snprintf(text, sizeof text, "recompia-world runtime API mismatch (%u vs %u).", mods ? mods->api : 0u, PKP_RT_API);
        MessageBoxA(nullptr, text, "PKPal World", MB_OK | MB_ICONERROR);
        return 3;
    }
    if (mods->count != sizeof kModules / sizeof kModules[0]) {
        MessageBoxA(nullptr, "recompia-world module count mismatch.", "PKPal World", MB_OK | MB_ICONERROR);
        return 3;
    }
    for (uint32_t i = 0; i < mods->count; ++i) { kModules[i].nx = mods->mods[i]; kModules[i].abi = mods->abis[i]; }
#else
int main(int argc, char** argv) {
#endif
    nxrt_register_game_pkp();
#if defined(PKP_GUI_SUBSYSTEM) && defined(_WIN32)
    const HANDLE out_handle = GetStdHandle(STD_OUTPUT_HANDLE);
    if ((!out_handle || out_handle == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::freopen("CONOUT$", "w", stdout);
        std::freopen("CONOUT$", "w", stderr);
    }
#endif
    std::string exefs = std::getenv("PKP_EXEFS") ? std::getenv("PKP_EXEFS") : PKP_EXEFS_DEFAULT;
    bool exefs_given = std::getenv("PKP_EXEFS") != nullptr;
    std::string game = std::getenv("PKP_GAME") ? std::getenv("PKP_GAME") : "";
    const char* ini = nullptr;
    const char* logp = nullptr;
    std::vector<std::pair<std::string, std::string>> boot_opts;
    std::vector<std::pair<std::string, std::string>> game_opts;
    game_opts.emplace_back("world_mode", "client");

    for (int i = 1; i < argc; i++) {
        auto arg = [&](const char* n) { return !std::strcmp(argv[i], n) && i + 1 < argc; };
        if (arg("--game")) game = argv[++i];
        else if (arg("--exefs")) { exefs = argv[++i]; exefs_given = true; }
        else if (arg("--ini")) ini = argv[++i];
        else if (arg("--log")) logp = argv[++i];
        else if (arg("--max-seconds")) boot_opts.emplace_back("max_seconds", argv[++i]);
        else if (arg("--link")) boot_opts.emplace_back("link", argv[++i]);
        else if (arg("--connect")) game_opts.emplace_back("world_connect", argv[++i]);
        else if (arg("--port")) game_opts.emplace_back("world_port", argv[++i]);
        else if (arg("--password")) game_opts.emplace_back("world_password", argv[++i]);
        else if (arg("--relay")) game_opts.emplace_back("world_relay", argv[++i]);
        else if (arg("--server-id")) game_opts.emplace_back("world_server_id", argv[++i]);
        else if (!std::strcmp(argv[i], "--headless")) boot_opts.emplace_back("gfx", "headless");
        else if (!std::strcmp(argv[i], "--window")) boot_opts.emplace_back("gfx", "window");
        else if (!std::strcmp(argv[i], "--null")) boot_opts.emplace_back("gfx", "null");
        else if (!std::strcmp(argv[i], "--version")) { std::printf("recompia-world %s\n", PKP_VERSION); return 0; }
        else { std::fprintf(stderr, "recompia-world: unknown argument %s\n", argv[i]); return 2; }
    }

    std::string ini_abs, log_abs;
    bool installed = false;
    {
        const std::wstring base = game.empty() ? exe_dir() : widen_utf8(absolute_utf8(game));
        const char* gi = nxrt::game::info().game_ini;
        installed = !game.empty() || file_exists(join_wide(base, L"exefs/main")) || (*gi && file_exists(join_wide(base, widen_utf8(gi).c_str())));
        if (installed) {
            if (exefs_given) exefs = absolute_utf8(exefs);
            if (ini) { ini_abs = absolute_utf8(ini); ini = ini_abs.c_str(); }
            if (logp) { log_abs = absolute_utf8(logp); logp = log_abs.c_str(); }
            if (!SetCurrentDirectoryW(base.c_str())) die("cannot use game folder %s", narrow_utf8(base).c_str());
            if (!logp) logp = "recompia-world.log";
            if (!ini && !std::getenv("NXRT_INI") && *gi && file_exists(std::wstring(gi, gi + std::strlen(gi)))) ini = gi;
        }
    }

    nxrt::InitOptions opt;
    opt.ini_path = ini;
    opt.layer_section = "play";
    opt.layer_key = "player_ini";
    opt.log_path = logp;
    opt.cache_env = true;
    if (!nxrt::init(opt)) die("runtime start-up failed (address-space layout)");
    for (const auto& kv : boot_opts) nxrt::config_set_cli("boot", kv.first.c_str(), kv.second.c_str());
    for (const auto& kv : game_opts) nxrt::config_set_cli("pkp", kv.first.c_str(), kv.second.c_str());
    if (installed && !nxrt::config_has("fs", "romfs")) nxrt::config_set("fs", "romfs", "romfs");
    if (!exefs_given) exefs = nxrt::config_get_str("fs", "exefs", installed ? "exefs" : exefs.c_str());
    nxrt::config_set("fs", "exefs", exefs.c_str());
    {
        char pid[24];
        std::snprintf(pid, sizeof pid, "0x%016llX", static_cast<unsigned long long>(nxrt::game::info().program_id));
        nxrt::config_set("process", "program_id", pid);
    }
    NXLOG_I("boot", "recompia-world %s (clean-room terminal client)", PKP_VERSION);
    NXLOG_I("boot", "%s %s: exefs '%s'", nxrt::game::info().title, nxrt::game::info().version, exefs.c_str());

    nxrt::nvn::install();
    const std::string gfxmode = nxrt::config_get_str("boot", "gfx", nxrt::config_get_bool("gfx", "headless", false) ? "headless" : "window");
    if (gfxmode == "null") {
        if (!nxrt::nvn::install_null_backend()) die("NVN null back end failed to start");
        nxrt::play::StartOptions po;
        po.overlay = false;
        nxrt::play::start(po);
    } else if (gfxmode != "window" && gfxmode != "headless") {
        die("[boot] gfx = %s is not window, headless or null", gfxmode.c_str());
    } else {
        const bool headless = gfxmode != "window";
        nxrt::play::DisplayConfig disp;
        if (!headless) {
            disp = nxrt::play::display();
            nxrt::platform::init(nxrt::play::platform_options());
            nxrt::platform::WindowDesc wd;
            wd.title = "PKPal World";
            wd.width = disp.width;
            wd.height = disp.height;
            wd.focusable = disp.takes_focus;
            if (!nxrt::platform::create_window(wd)) die("cannot create game window (Vulkan 1.3 required)");
        }
        nxrt::gfx::DeviceDesc dd;
        dd.headless = headless ? 1 : 0;
        std::string err;
        g_gfx_device = nxrt::gfx::Device::create(dd, &err);
        if (!g_gfx_device) die("graphics device: %s", err.c_str());
        nxrt::gfx::RendererDesc rd;
        rd.headless_width = static_cast<uint32_t>(nxrt::config_get_int("boot", "headless_width", 1280));
        rd.headless_height = static_cast<uint32_t>(nxrt::config_get_int("boot", "headless_height", 720));
        if (!headless) rd.present_mode = disp.present_mode;
        g_gfx_renderer = nxrt::gfx::Renderer::create(*g_gfx_device, rd, &err);
        if (!g_gfx_renderer) die("renderer: %s", err.c_str());
        nxrt::nvn::BackendDesc bd;
        bd.device = g_gfx_device.get();
        bd.renderer = g_gfx_renderer.get();
        if (!headless) {
            bd.limiter = nxrt::play::limiter();
            bd.keep_aspect = disp.keep_aspect;
        }
        if (!nxrt::nvn::install_backend(bd)) die("NVN back end failed to start");
        nxrt::play::StartOptions po;
        po.device = g_gfx_device.get();
        po.renderer = g_gfx_renderer.get();
        po.window = !headless;
        po.overlay = !headless;
        nxrt::play::start(po);
    }

    nxrt::nup::Content pkg;
    const bool packaged = nxrt::nup::is_nup(exefs);
    if (packaged) {
        std::string err;
        if (!nxrt::nup::open(exefs, pkg, &err)) die("game package cannot be used: %s", err.c_str());
    }
    for (const GameModule& g : kModules) {
        nxrt::LoadOptions lo;
        lo.name = g.file;
        lo.base = g.base;
        std::string err;
        const std::string path = join_path(exefs, g.file);
        nxrt::Module* m = nullptr;
        if (packaged) {
            auto it = std::find_if(pkg.exefs.begin(), pkg.exefs.end(), [&](const nxrt::nup::File& f) { return f.path == g.file; });
            if (it == pkg.exefs.end()) die("package %s has no exefs/%s", exefs.c_str(), g.file);
            std::vector<uint8_t> bytes;
            if (!nxrt::nup::read_file(exefs, *it, bytes, &err)) die("%s", err.c_str());
            m = nxrt::module_load_nso_memory(bytes.data(), bytes.size(), lo, &err);
        } else {
            if (!file_exists(widen_utf8(path))) die("game files not found (%s)", path.c_str());
            m = nxrt::module_load_nso_file(path.c_str(), lo, &err);
        }
        if (!m) die("cannot load %s: %s", path.c_str(), err.c_str());
        if (m->base() != g.nx->base) die("module %s base mismatch", g.file);
        const nxrt::RegResult r = nxrt::nxmodule_register(m, g.nx, *g.abi);
        if (!r.ok()) die("lifted module %s refused: %s", g.file, r.message.c_str());
    }

    nxrt::module_override_symbol("nvnBootstrapLoader");
    if (const uint64_t def = nxrt::nxmodule_find_export("nvnBootstrapLoader"))
        if (nxrt::HleFn fn = nxrt::hle_lookup("nvnBootstrapLoader")) nxrt::fn_register(def, fn);

    const std::string link = nxrt::config_get_str("boot", "link", "rtld");
    if (link == "host") {
        if (!nxrt::module_link_all()) die("linking modules failed");
    } else {
        nxrt::module_protect_all();
    }

    if (const int64_t s = nxrt::config_get_int("boot", "max_seconds", 0); s > 0)
        CreateThread(nullptr, 0, deadline_thread, reinterpret_cast<void*>(static_cast<uintptr_t>(s * 1000)), 0, nullptr);
    if (const std::string spec = nxrt::config_get_str("boot", "press", ""); !spec.empty()) {
        parse_presses(spec);
        g_pad = std::make_shared<nxrt::hid::ManualInputSource>();
        g_pad->connect(0, nxrt::hid::NpadStyle::FullKey);
        nxrt::hid::set_input_source(g_pad);
        if (!g_presses.empty()) CreateThread(nullptr, 0, press_thread, nullptr, 0, nullptr);
    }
    if (nxrt::config_get_int("boot", "screenshot_at", 0) > 0 && g_gfx_renderer)
        CreateThread(nullptr, 0, shot_thread, nullptr, 0, nullptr);

    const uint64_t stack = static_cast<uint64_t>(nxrt::config_get_int("boot", "main_stack_kb", 1024)) << 10;
    const uint32_t h = nxrt::kernel::adopt_main_thread(stack, "main");
    if (!h) die("cannot create main thread");
    ::Ctx* ctx = nxrt::kernel::this_ctx();
    if (!nxrt::fn_lookup(kModules[0].base)) die("lifted rtld has no function at its entry");

    const uint64_t entry = kModules[0].base;
    ctx->x[0] = 0;
    ctx->x[1] = h;
    ctx->x[30] = 0;
    NXLOG_I("boot", "recompia-world: entering %s at 0x%llx", kModules[0].file, static_cast<unsigned long long>(entry));
    nxrt::dispatch_call(ctx, entry);

    nxrt::play::stop();
    nxrt::kernel::release_main_thread();
    nxrt::shutdown();
    return static_cast<int>(ctx->x[0] & 0xff);
}
