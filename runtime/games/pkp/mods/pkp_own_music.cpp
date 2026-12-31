// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Your Own Music (Key::OwnMusic): the player's WAV files from the folder "music" beside the save folder, in the order of their names, in place of a town's music.
//
// How game 3.0.0 plays music (main offsets, static reading):
//  * [main + 0x36e3e58] + 0x10 is the first player's music (0x10dee0..0x10def8: one load). It has 16 layers of 0x20 bytes, the song's u16
//    id first (+0x88), and the highest layer with a song plays: its number goes to +0x2b8 (0x105dd4), its id to +0x2b0 (0x105f7c; 0 when
//    the music is stopped, 0x107aac). Layer 0 is the town's own, by place and time of day (0x105370); stories, events, music players and
//    the rest have layers of their own. +0x290 is the song of a music player near by (0x10640c), 0 once it is
//    stopped or 25 m away (0x10de3c).
//  * 0xf6c5c(u32 0..10) sets the volume of all music. The game's Settings screen (0x1128ac0, 0xf77b54) and a save's start (0x26122c) call it.
//  * 0x13224a0 is the thread that gives the finished sound to the audio output, 16-bit at 48,000 Hz, the only rate it has. It
//    comes to 0x1322740 with each full buffer, just before it hands it over.
// So the game's music goes on as always, only at volume 0, while the player's own is added to the finished sound. Nothing of the game's
// choice of songs changes, and any other layer brings the game's music back. Pause and sleep need no code: no buffer, no song.
//
// Three threads: the frame says when to play, the background thread fills g_ring from the file, the sound thread takes from it.
#include "mods/pkp_own_music.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_files.h"
#include "core/pkp_settings.h"
#include "ui/pkp_cheats.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr uint64_t kMusic = M(0x36e3e58), kFirstPlayer = 0x10;
constexpr uint64_t kSongNow = 0x2b0, kLayerNow = 0x2b8, kWorldSong = 0x290;
constexpr uint64_t kSetVolume = M(0xf6c5c);        // pacibsp: w0 = 0..10
constexpr uint64_t kBufferFull = M(0x1322740);     // x19 = the output (+0x18 u32 frames a buffer), x26 = the samples, w20 = channels, w21 = format
constexpr uint64_t kBufferFrames = 0x18;
constexpr uint32_t kSamples16 = 2;                 // the format: 16-bit

constexpr uint32_t kRate = 48000;
constexpr uint32_t kRingFrames = 1u << 18;         // 5.5 seconds: the background thread comes twice a second
constexpr int32_t kOne = 1 << 15;
constexpr int32_t kStep = kOne / 2 / 10;           // full volume is half the file's: finished songs are louder than the game's mix

struct Frame { int16_t left, right; };

uint64_t g_base;
std::unique_ptr<Frame[]> g_ring;                   // made when the first song starts, then kept
std::atomic<uint32_t> g_put, g_taken;              // frames, counted on without an end
std::atomic<bool> g_have;                          // there is a song to play
std::atomic<bool> g_play;                          // the player's own is on now, and the game's music is silent
std::atomic<int32_t> g_volume{7};                  // the player's music volume, 0..10; 7 is the game's own (0x26120c)

bool on() { return settings::live_bool(settings::Key::OwnMusic); }

// ---- the files (background thread) ----
struct {
    std::ifstream file;
    uint32_t rate, frame_bytes, left;              // left: bytes not read yet
    uint32_t phase;                                // between `before` and `after`, in 1/48000ths of a source frame
    Frame before, after;
    uint32_t at, len;                              // in `bytes`
    uint8_t bytes[0x8000];
    std::string name;                              // of the last file tried; the next one comes after it
} g_song;

uint32_t word(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint32_t half(const uint8_t* p) { return p[0] | p[1] << 8; }

void end_song() { g_song.file = {}; }

// Bytes read, up to n.
size_t take(void* to, size_t n) {
    g_song.file.read(static_cast<char*>(to), static_cast<std::streamsize>(n));
    return static_cast<size_t>(g_song.file.gcount());
}

// Up to the first sample of a WAV file: 16-bit, one or two channels, 8,000 to 48,000 Hz.
bool read_head() {
    uint8_t b[16];
    if (take(b, 12) != 12 || std::memcmp(b, "RIFF", 4) || std::memcmp(b + 8, "WAVE", 4)) return false;
    g_song.rate = 0;
    while (take(b, 8) == 8) {
        uint32_t size = word(b + 4);
        if (!std::memcmp(b, "data", 4)) {
            g_song.left = g_song.rate ? size - size % g_song.frame_bytes : 0;
            return g_song.left != 0;
        }
        if (!std::memcmp(b, "fmt ", 4)) {
            if (size < 16 || take(b, 16) != 16) return false;
            const uint32_t kind = half(b), channels = half(b + 2), rate = word(b + 4);
            if ((kind != 1 && kind != 0xfffe) || channels < 1 || channels > 2 || half(b + 14) != 16 || rate < 8000 || rate > kRate) return false;
            g_song.rate = rate, g_song.frame_bytes = channels * 2;
            size -= 16;
        }
        if (size > INT32_MAX - 1 || !g_song.file.seekg(size + (size & 1), std::ios::cur)) return false;
    }
    return false;
}

std::filesystem::path folder() { return save_files::save_dir().parent_path() / "music"; }

// The .wav file whose name comes next after g_song.name into it; false at the end of the folder.
bool next_name() {
    std::string best;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder(), ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = save_files::u8(it->path().filename()), kind = save_files::u8(it->path().extension());
        std::transform(kind.begin(), kind.end(), kind.begin(), [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch; });
        if (name[0] == '.' || kind != ".wav") continue;
        if (name > g_song.name && (best.empty() || name < best)) best = std::move(name);
    }
    g_song.name = best;
    return !best.empty();
}

bool next_song() {
    end_song();
    for (int ends = 0; ends < 2;) {   // from here to the last name, then once from the first
        if (!next_name()) {
            ++ends;
            continue;
        }
        g_song.file.open(folder() / save_files::from_u8(g_song.name), std::ios::binary);
        const bool good = g_song.file && read_head();
        NXLOG_I("music", "%s: %s", g_song.name.c_str(), good ? "next song" : "left out, not a 16-bit WAV file of up to 48000 Hz");
        if (good) {
            g_song.at = g_song.len = 0;
            g_song.phase = 2 * kRate;   // both frames are still to come
            return true;
        }
        end_song();
    }
    return false;
}

bool next_frame() {
    if (g_song.at == g_song.len) {
        const uint32_t want = g_song.left < sizeof g_song.bytes ? g_song.left : sizeof g_song.bytes;
        const uint32_t got = want ? static_cast<uint32_t>(take(g_song.bytes, want)) : 0;
        if (got < g_song.frame_bytes) return false;   // the end, or it cannot be read
        g_song.len = got - got % g_song.frame_bytes;
        g_song.left -= g_song.len;
        g_song.at = 0;
    }
    const uint8_t* const p = g_song.bytes + g_song.at;
    g_song.at += g_song.frame_bytes;
    g_song.before = g_song.after;
    g_song.after.left = static_cast<int16_t>(half(p));
    g_song.after.right = g_song.frame_bytes == 4 ? static_cast<int16_t>(half(p + 2)) : g_song.after.left;
    return true;
}

int16_t between(int16_t a, int16_t b) { return static_cast<int16_t>(a + (static_cast<int64_t>(b) - a) * g_song.phase / kRate); }

// Fills the ring. False: no file can be played.
bool fill() {
    int songs = 0;   // a few a second at most, however short or broken they are
    for (uint32_t room = kRingFrames - (g_put.load() - g_taken.load()); room; --room) {
        while (g_song.phase >= kRate) {
            g_song.phase -= kRate;
            if (g_song.file.is_open() && next_frame()) continue;
            if (++songs > 4) {
                end_song();   // the next call opens the next one
                return true;
            }
            if (!next_song()) return false;
        }
        const uint32_t put = g_put.load(std::memory_order_relaxed);
        g_ring[put % kRingFrames] = {between(g_song.before.left, g_song.after.left), between(g_song.before.right, g_song.after.right)};
        g_song.phase += g_song.rate;
        g_put.store(put + 1, std::memory_order_release);
    }
    return true;
}

// ---- the game's threads ----
int hook_volume(::Ctx* c, uint64_t, void*) {
    const uint32_t v = c->x[0] & 0xffff;
    if (v > 10) return 0;   // the game does nothing then
    g_volume = static_cast<int32_t>(v);
    if (g_play) c->x[0] = 0;
    return 0;
}

int16_t add(int16_t a, int32_t b) {
    b += a;
    return static_cast<int16_t>(b > INT16_MAX ? INT16_MAX : b < INT16_MIN ? INT16_MIN : b);
}

int hook_buffer_full(::Ctx* c, uint64_t, void*) {
    static int32_t level;   // goes to its goal by one a frame: a third of a second at full volume
    const int32_t goal = g_play ? g_volume * kStep : 0;
    const uint32_t channels = static_cast<uint32_t>(c->x[20]);
    if ((!goal && !level) || static_cast<uint32_t>(c->x[21]) != kSamples16 || channels < 2) return 0;
    int16_t* out = reinterpret_cast<int16_t*>(c->x[26]);   // the game has just written it
    const uint32_t ready = g_put.load(std::memory_order_acquire);
    uint32_t taken = g_taken.load(std::memory_order_relaxed);
    for (uint32_t n = guest::rd<uint32_t>(c->x[19] + kBufferFrames); n; --n, out += channels) {
        if (taken == ready) {   // the file is late: silence, then in again softly
            level = 0;
            break;
        }
        level += (goal > level) - (goal < level);
        const Frame f = g_ring[taken++ % kRingFrames];
        out[0] = add(out[0], f.left * level / kOne);
        out[1] = add(out[1], f.right * level / kOne);
    }
    g_taken.store(taken, std::memory_order_release);
    return 0;
}

// The town's music is what the game plays now.
bool town_music() {
    const uint64_t music = guest::deref(g_base + kMusic), movies = guest::deref(g_base + layout::kMovies);
    if (!music || !guest::ok(music + kFirstPlayer, kLayerNow + 1) || !movies || !guest::ok(movies, layout::kMovieState + 4)) return false;
    const uint64_t m = music + kFirstPlayer;
    return guest::rd<uint8_t>(m + kLayerNow) == 0 && guest::rd<uint16_t>(m + kSongNow) && !guest::rd<uint16_t>(m + kWorldSong) &&
           !guest::rd<uint32_t>(movies + layout::kMovieState);
}

// ---- the background thread: from the first frame with the switch on until the game ends ----
struct {
    std::thread thread;
    std::mutex m;
    std::condition_variable cv;
    bool quit = false;
} g_worker;

// Twice a second: the ring is kept full. An empty folder is looked at again after half a minute.
void work() {
    using namespace std::chrono_literals;
    int wait = 0;
    std::unique_lock lock(g_worker.m);
    while (!g_worker.cv.wait_for(lock, 500ms, [] { return g_worker.quit; })) {
        if (!on() || (wait && --wait)) continue;
        if (!g_ring) g_ring = std::make_unique<Frame[]>(kRingFrames);
        const bool have = (g_song.file.is_open() || next_song()) && fill();
        if (have != g_have) NXLOG_I("music", "songs from the music folder: %s", have ? "ready" : "none that can be played");
        g_have = have;
        wait = have ? 0 : 60;
    }
    end_song();
}

void frame(::Ctx* c) {
    const bool play = on() && g_have && !cheats::not_own_world(c) && town_music();
    if (on() && !g_worker.thread.joinable()) g_worker.thread = std::thread(&work);
    if (play == g_play) return;
    g_play = play;
    guest::call(c, g_base + kSetVolume, static_cast<uint64_t>(g_volume.load()));   // hook_volume makes it 0 while ours plays
    NXLOG_I("music", "%s music, volume %d", play ? "the player's own" : "the game's", g_volume.load());
}

void install(const FeatureInstall& in) {
    if (in.hooks.add_entry(in.base + kSetVolume, &hook_volume) && in.hooks.add_mid(in.base + kBufferFull, &hook_buffer_full)) g_base = in.base;
    else NXLOG_W("music", "a hook was refused: off");
}

void remove() {
    if (!g_worker.thread.joinable()) return;
    {
        std::lock_guard lock(g_worker.m);
        g_worker.quit = true;
    }
    g_worker.cv.notify_all();
    g_worker.thread.join();
    g_worker.quit = false;
    g_have = g_play = false;
}
}  // namespace

const Feature kOwnMusicFeature = {.name = "own_music", .install = &install, .remove = &remove, .game_frame = &frame};
}  // namespace nxrt::games::pkp
