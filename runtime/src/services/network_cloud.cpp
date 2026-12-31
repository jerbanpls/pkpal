// SPDX-License-Identifier: GPL-3.0-or-later
// Cloud Islands: the [net] cloud_* configuration, the server's names and certificate, the redirects of the island file and of account
// mode, and the SDK fiber switch. The sockets themselves are host sockets (network_host.cpp). See network_cloud.h.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "network_cloud.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/dispatch.h"
#include "nxrt/hooks.h"
#include "nxrt/game.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include <atomic>
#include "../net/win_sock.h"
#if !defined(_WIN32)
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#endif

#pragma comment(lib, "ws2_32.lib")

namespace nxrt::services::netsvc::cloud {

namespace {

struct Cfg {
    bool enabled = false;
    uint32_t ip = 0;
    uint16_t gateway = 0;
    uint16_t storage = 0;
    uint16_t acct_tls = 0;     // [net] cloud_account_tls_port: the account gateway's TLS listener on 127.0.0.1 (0: off)
    uint16_t acct_plain = 0;   // [net] cloud_account_plain_port: the account gateway's plaintext listener on 127.0.0.1 (0: off)
};

const Cfg& cfg() {
    static const Cfg c = [] {
        Cfg r;
        const std::string s = config_get_str("net", "cloud_server", "");
        if (s.empty()) return r;
        in_addr a{};
        if (vnet::ensure_winsock() && inet_pton(AF_INET, s.c_str(), &a) == 1) {
            r.ip = ntohl(a.s_addr);
            r.enabled = true;
            r.gateway = static_cast<uint16_t>(config_get_int("net", "cloud_gateway_port", 18443));
            r.storage = static_cast<uint16_t>(config_get_int("net", "cloud_storage_port", 8080));   // 0: through the local gateway instead
            if (r.storage)
                NXLOG_I("net", "[net] cloud_server = %s: the NPLN names resolve there, SOCK_STREAM sockets are host TCP, nn::ssl connections"
                               " go to the server's plain HTTP storage port %u (no TLS on the island file)", s.c_str(), r.storage);
            else
                NXLOG_I("net", "[net] cloud_server = %s: the NPLN names resolve there, SOCK_STREAM sockets are host TCP, ssl passes bytes through"
                               " (guest port 443 -> 127.0.0.1:%u)", s.c_str(), r.gateway);
            // Account mode (docs/cloud-island/README.md): the server takes only connections that carry this device's certificate,
            // which the launcher's local gateway presents. Both keys absent or 0: nothing below changes.
            const int at = config_get_int("net", "cloud_account_tls_port", 0), ap = config_get_int("net", "cloud_account_plain_port", 0);
            if (at > 0 && at < 65536) r.acct_tls = static_cast<uint16_t>(at);
            if (ap > 0 && ap < 65536) r.acct_plain = static_cast<uint16_t>(ap);
            if (r.acct_tls || r.acct_plain)
                NXLOG_I("net", "[net] cloud account gateway: the game's TCP connections to the server's port 443 go to 127.0.0.1:%u (TLS),"
                               " nn::ssl connections to 127.0.0.1:%u (plain); 0 = not redirected", r.acct_tls, r.acct_plain);
        } else {
            NXLOG_W("net", "[net] cloud_server = \"%s\" is not an IPv4 address: cloud islands stay off", s.c_str());
        }
        return r;
    }();
    return c;
}

}  // namespace

bool enabled() { return cfg().enabled; }
uint32_t server_ip() { return cfg().ip; }
uint16_t gateway_port() { return cfg().gateway; }
uint16_t storage_port() { return cfg().storage; }

const std::vector<uint8_t>& ca_der() {
    static const std::vector<uint8_t> der = [] {
        std::vector<uint8_t> v;
        const std::string path = config_get_str("net", "cloud_ca", "");
        if (path.empty()) {
            NXLOG_W("net", "[net] cloud_ca is not set: the game trusts no Cloud Islands server, so its connections will fail; set [net] cloud_ca"
                           " to your server's ca.der");
            return v;
        }
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            uint8_t buf[4096];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) v.insert(v.end(), buf, buf + n);
            std::fclose(f);
        }
        if (v.empty())
            NXLOG_W("net", "[net] cloud_ca = %s cannot be read or is empty: the game trusts no Cloud Islands server, so its connections will"
                           " fail; set [net] cloud_ca to your server's ca.der", path.c_str());
        else if (v.size() < 4 || v[0] != 0x30 || v[1] != 0x82 || v.size() != 4u + (v[2] << 8 | v[3]))   // DER: 30 82, the rest's length, the rest
            NXLOG_W("net", "[net] cloud_ca = %s (%zu bytes) is not a whole binary (DER) certificate%s: the game will not trust the Cloud Islands"
                           " server, so its connections will fail; use your server's ca.der", path.c_str(), v.size(),
                    v[0] == '-' ? " but one in text form (PEM)" : "");
        else
            NXLOG_I("net", "[net] cloud_ca = %s: %zu bytes", path.c_str(), v.size());
        return v;
    }();
    return der;
}

bool is_cloud_name(const std::string& host) {
    auto ends = [&](const char* suf) {
        const size_t n = std::strlen(suf);
        return host.size() >= n && host.compare(host.size() - n, n, suf) == 0;
    };
    return ends(".npln.nintendo.net") || host == "npln.nintendo.net" || ends(".npln.srv.nintendo.net") || host == "npln.srv.nintendo.net";
}

// The console's TLS service is about to run TLS on this socket, and the runtime has no TLS: swap the connection for one to the
// local gateway (127.0.0.1:[net] cloud_gateway_port), which does the TLS to the server. Nothing has been sent on it yet.
bool to_gateway(int fd) {
    const uint16_t acct = cfg().acct_plain;   // account mode: the launcher's gateway carries the island file too
    if (!gateway_port() && !storage_port() && !acct) return false;
    // [net] cloud_storage_port: straight to the server's plain HTTP storage port; else the local TLS gateway
    const vsock::Addr to = acct ? vsock::Addr{0x7F000001u, acct}
                         : storage_port() ? vsock::Addr{server_ip(), storage_port()} : vsock::Addr{0x7F000001u, gateway_port()};
    if (!host::reconnect(fd, to)) return false;
    NXLOG_D("net", "cloud: fd %d now goes to %s port %u", fd, acct ? "the account gateway" : storage_port() ? "the server's storage" : "the local TLS gateway", to.port);
    return true;
}

// Account mode: the game's own TLS connections (gRPC) to the server's port 443 go to the local account gateway, which listens on an
// unprivileged loopback port and presents the device certificate to the server.
vsock::Addr connect_target(int fd, vsock::Addr a) {
    if (cfg().acct_tls && !host::is_dgram(fd) && a.ip == server_ip() && a.port == 443) {
        NXLOG_D("net", "cloud: connect fd %d to the server's port 443 goes through the local account gateway", fd);
        return vsock::Addr{0x7F000001u, cfg().acct_tls};
    }
    return a;
}

// =============================================================================================================================================
// Fibers (proof of concept). The SDK's NPLN client (gRPC) runs on nn::os fibers. A fiber switch is one SDK function,
// nn::os::detail::DispatchFiberContext(FiberContext** save, FiberContext** load): it pushes x19..x30 and q8..q15 in a 0xF0-byte frame on
// the guest stack, stores sp in *save, takes sp from *load, pops the same frame and returns there (a new fiber's frame holds its
// FiberType in the x0 slot and "entry | 1" in the x30 slot). Lifted code cannot return into another function's host frame, so each
// guest fiber gets a host fiber (Windows fibers): the replacement below keeps the guest-visible frames exactly as the SDK writes them
// and switches the host stack with them. The sdk addresses are for the sdk image at 0x7500000000 that 2.0.1a and 3.0.0 share (the same
// file, build id cc7da00d...); another sdk: off. The game's own thread entry comes from game::Info::cloud_island_entry.
// They are written for the canonical layout (nxrt/memory.h); mem::kGuestSlide moves them to the build's guest base.
// Limit: a fiber must be resumed on the guest thread that last ran it (the lifted code holds that thread's Ctx).
// =============================================================================================================================================
namespace {

constexpr uint64_t kSdkBase = 0x7500000000ull + mem::kGuestSlide;
constexpr uint64_t kMainBase = 0x7100000000ull + mem::kGuestSlide;
constexpr uint64_t kDispatchFiber = kSdkBase + 0x14f648;   // nn::os::detail::DispatchFiberContext
constexpr uint64_t kFiberEntry = kSdkBase + 0x14ba10;      // where a new fiber starts (x0 = its FiberType)

// Every guest fiber has its own host fiber AND its own Ctx: the lifted frames on a host fiber hold the Ctx pointer they were entered
// with, and the SDK resumes a fiber on whichever pool thread is free, so the registers cannot live in a thread's Ctx. The thread
// pointers (tpidr, tpidrro) follow the thread that runs the fiber: they are copied in at every switch.
struct FiberRec {
    void* host = nullptr;
    ::Ctx* ctx = nullptr;
};
std::mutex g_fiber_mu;
std::map<uint64_t, FiberRec> g_fibers;   // guest context slot -> what is suspended in it

void CALLBACK fiber_main(void* p) {
    ::Ctx* c = static_cast<::Ctx*>(p);   // loaded with the new fiber's registers by the switch that started us
    const GuestFn entry = fn_lookup(kFiberEntry);
    if (!entry) NXLOG_E("net", "cloud: no lifted function at the fiber entry 0x%llx", static_cast<unsigned long long>(kFiberEntry));
    if (entry && c) entry(c);
    NXLOG_E("net", "cloud: a fiber's entry function returned; parking its host fiber");
    for (;;) Sleep(1000);
}

void dispatch_fiber(::Ctx* c) {
    const uint64_t save = c->x[0], load = c->x[1];
    const uint64_t s = c->x[31] - 0xf0;
    uint64_t* f = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(s));
    f[0] = 0;
    for (int i = 0; i < 11; ++i) f[1 + i] = c->x[19 + i];   // x19..x29
    f[12] = c->x[30];
    f[13] = 0;
    for (int i = 0; i < 8; ++i) std::memcpy(reinterpret_cast<uint8_t*>(f) + 0x70 + i * 16, &c->v[8 + i], 16);
    *reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(save)) = s;

    void* self = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(nullptr);
    const uint64_t t = *reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(load));
    const uint64_t* g = reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(t));
    const bool fresh = g[0] != 0;   // a new fiber: InitializeImpl put its FiberType in the x0 slot (a suspended frame has 0 there)
    FiberRec to;
    {
        std::lock_guard<std::mutex> lk(g_fiber_mu);
        g_fibers[save] = FiberRec{self, c};
        if (!fresh) {
            auto it = g_fibers.find(load);
            if (it != g_fibers.end()) to = it->second;
        }
    }
    if (fresh) {
        to.ctx = static_cast<::Ctx*>(_aligned_malloc(sizeof(::Ctx), 64));
        std::memcpy(to.ctx, c, sizeof(::Ctx));
        to.host = CreateFiberEx(0x10000, 0x400000, 0, fiber_main, to.ctx);
        std::lock_guard<std::mutex> lk(g_fiber_mu);
        g_fibers[load] = to;
        static std::atomic<int> made{0};
        const int n = ++made;
        if (n <= 4 || n % 256 == 0) NXLOG_D("net", "cloud: fiber %d started (context slot 0x%llx)", n, static_cast<unsigned long long>(load));
    }
    if (!to.host || !to.ctx) {
        NXLOG_E("net", "cloud: fiber switch to an unknown context slot 0x%llx (sp 0x%llx)", static_cast<unsigned long long>(load),
                static_cast<unsigned long long>(t));
        return;
    }
    ::Ctx* d = to.ctx;
    d->x[0] = g[0];
    for (int i = 0; i < 11; ++i) d->x[19 + i] = g[1 + i];
    d->x[30] = g[12];
    d->x[1] = g[13];
    for (int i = 0; i < 8; ++i) std::memcpy(&d->v[8 + i], reinterpret_cast<const uint8_t*>(g) + 0x70 + i * 16, 16);
    d->x[31] = t + 0xf0;
    d->tpidr = c->tpidr;         // the fiber now runs on this thread
    d->tpidrro = c->tpidrro;
    SwitchToFiber(to.host);
    // resumed, maybe on another thread: whoever switched back loaded this fiber's Ctx (the c of this call) from the frame pushed above
}

}  // namespace

void install_fibers() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (!enabled()) return;
        static const char* kName = "_ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_";
        hle_register(kName, dispatch_fiber);
        module_override_symbol(kName);
        NXLOG_I("net", "cloud: nn::os fibers run on host fibers (DispatchFiberContext answered on the host)");
    });
}

// The lifted sdk calls DispatchFiberContext directly (no import slot), so the lifted function itself has to lead here.
namespace {
#if defined(__APPLE__)
// Apple silicon runs no code page that was written to, so a Mac's game is lifted with a hook at the function's start
// (recomp/games/pkp/sdk.sites). Only there: the hook in everybody's lift would translate every player's game again.
bool redirect_fibers(GuestFn) {
    hook_add_entry(kDispatchFiber, [](::Ctx* c, uint64_t, void*) -> int {
        static std::once_flag told;
        std::call_once(told, [] { NXLOG_I("net", "cloud: the first fiber switch reached the host"); });
        dispatch_fiber(c);
        return 1;
    });
    NXLOG_I("net", "cloud: host fiber switch hooked at DispatchFiberContext");
    return true;
}
#else
// Its first 12 bytes become "mov rax, dispatch_fiber; jmp rax" (an arm64 host: 16 bytes, "ldr x16, #8; br x16" and the address).
// Both are GuestFn, so the Ctx* stays in the first argument register.
bool redirect_fibers(GuestFn lifted) {
    uint8_t* at = reinterpret_cast<uint8_t*>(lifted);
#if defined(__aarch64__) || defined(_M_ARM64)
    uint8_t code[16] = {0x50, 0x00, 0x00, 0x58, 0x00, 0x02, 0x1F, 0xD6};   // ldr x16, #8; br x16; the address follows
    constexpr size_t kAddr = 8;
#else
    uint8_t code[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    constexpr size_t kAddr = 2;
#endif
    const uint64_t target = reinterpret_cast<uint64_t>(&dispatch_fiber);
    std::memcpy(code + kAddr, &target, 8);
#if defined(_WIN32)
    DWORD old = 0;
    if (!VirtualProtect(at, sizeof code, PAGE_EXECUTE_READWRITE, &old)) {
        NXLOG_W("net", "cloud: cannot patch the lifted DispatchFiberContext (error %lu)", GetLastError());
        return false;
    }
    std::memcpy(at, code, sizeof code);
    VirtualProtect(at, sizeof code, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof code);
#else
    // The POSIX VirtualProtect only knows the regions its VirtualAlloc made, and the lifted code is in a loaded image: mprotect its
    // pages (text is read and execute before and after).
    const uintptr_t page = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
    const uintptr_t lo = reinterpret_cast<uintptr_t>(at) & ~(page - 1);
    const uintptr_t hi = (reinterpret_cast<uintptr_t>(at) + sizeof code + page - 1) & ~(page - 1);
    if (mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        NXLOG_W("net", "cloud: cannot patch the lifted DispatchFiberContext (%s)", std::strerror(errno));
        return false;
    }
    std::memcpy(at, code, sizeof code);
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(reinterpret_cast<char*>(at), reinterpret_cast<char*>(at) + sizeof code);
#endif
    NXLOG_I("net", "cloud: lifted DispatchFiberContext at %p redirected to the host fiber switch", static_cast<void*>(at));
    return true;
}
#endif
}  // namespace

void patch_fiber_dispatch() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (!enabled()) return;
        const GuestFn lifted = fn_lookup(kDispatchFiber);
        if (!lifted || !fn_lookup(kFiberEntry)) {
            NXLOG_W("net", "cloud: no lifted function at the sdk fiber addresses (another sdk build?): fibers are not redirected");
            return;
        }
        if (!redirect_fibers(lifted)) return;
        // The game's cloud island thread entry (game::Info::cloud_island_entry): the game hands it to the SDK when it travels to a cloud
        // island. The lifter normally has it (the game's extra entries); a game built without it would trap on the first call.
        static const game::HostEntry he = game::info().cloud_island_entry;
        if (!he.entry) {
            NXLOG_I("net", "cloud: the game names no cloud island thread entry: only a lifted one is used");
        } else if (fn_lookup(kMainBase + he.entry)) {
            NXLOG_I("net", "cloud: main+0x%llx (cloud island thread entry) is lifted", static_cast<unsigned long long>(he.entry));
        } else {
            fn_register(kMainBase + he.entry, [](::Ctx* c) {
                const uint64_t obj = c->x[0], lr = c->x[30];
                auto rd = [](uint64_t a) { return *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(a)); };
                c->x[0] = rd(obj + he.arg_at);
                call_indirect(c, rd(obj + he.fn_at));
                if (rd(obj + he.fn_at) != rd(kMainBase + he.word)) {
                    c->x[0] = obj;
                    call_indirect(c, kMainBase + he.tail);
                }
                c->x[30] = lr;
            });
            NXLOG_I("net", "cloud: main+0x%llx (cloud island thread entry) answered on the host", static_cast<unsigned long long>(he.entry));
        }
    });
}

}  // namespace nxrt::services::netsvc::cloud
