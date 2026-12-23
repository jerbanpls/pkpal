// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol (modding-docs world-server/PLAN.md sections 3.1, 6, 7): what the game layer sends over the world link
// (nxrt/world_link.h). The schema lives here once; one .cpp per concern: pkp_world_proto_kinds.cpp (the message kinds, the frame
// header), pkp_world_proto_handshake.cpp (hello, welcome, the build check, refusal codes).
//
// Builds must match exactly (no backwards compatibility while the world server is in development, PLAN 3.1): the hello carries the
// protocol version, the runtime's build id (nxrt/build_id.h), main's build id (the NSO module id) and the hook sites' hash, and the
// server refuses any difference with a code and a text saying which one. The protocol version is the hello's first field and the only
// layout that must stay put, so even a client of another protocol gets a readable refusal.
//
// Message frame (every reliable message and unreliable datagram after the handshake): kind u8, the kind's schema version u8, body.
// A kind whose version is not this build's is refused (logged), like an unknown kind. Little-endian; str = u16 length + UTF-8.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "core/pkp_game_version.h"
#include "nxrt/world_link.h"

namespace nxrt::games::pkp::world::proto {

// 3: entities, other players, own position, world time (P2c); 4: resident records (P2d); 5: the player's look in the hello, Place, position
// flags (P3); 6: intents, cell deltas, ground items, the player's bag record (P4); 7: cell deltas as the game's own cell records, placed
// parts, refusals (P4b); 8: an add-part intent carries the part removes its placement ran first (P4c); 9: talks run by the server (talk
// intent, Present, Answer; P5a); 10: expanded texts with Message / Choices, the Ui present and its UiDone answer (P5b); 11: field deltas
// of the shared save regions, the player's own data (claims, friendships), buy / claim / container intents (P6a); 12: the Outcome intent,
// the record version (P6c); 13: a Cue present can carry the lane's runner for the client to play the command (P6d); 14: the BreakPart
// and BreakDrop intents (P6e); 15: left for area travel, unused; 16: building kits (BuildKit intent, H6); 17: Travel, the area move with
// its vote (P7); 18: Dream Island trips (DreamEnter / DreamLeave on Travel, H8); 19: drift detection & resync (H13, kinds 27-28);
// 20: crafting results (H14, kind 29), photos (H15, kind 30), moments (H16, kind 31); 21: stage-scoped Photo::PlaceSlot (H19);
// 22: log gathering (kind 32), removed: a player's logs go nowhere by themselves
inline constexpr uint16_t kProtocolVersion = 27;   // 27: ActorHit intent + unified RemoteUi/UiResult talk commands
inline constexpr const char* kTag = "world";   // log tag of the world server's game layer

// ---- message kinds (pkp_world_proto_kinds.cpp) ----
// live: handled in this build. The others are declared for the next phases (P2b snapshot, then deltas, entities, intents) so ids and
// channels are settled once; receiving one is logged and dropped until its phase lands.
enum class Kind : uint8_t {
    Snapshot = 1,       // server -> client, reliable: the join snapshot (the world's save files, zlib; later the entity table + own record)
    FieldDelta = 2,     // server -> client, reliable: runs of the shared save regions (save root offset, bytes; P6a)
    CellDelta = 3,      // server -> client, reliable: {stage, chip index, value} runs of map chips
    EntitySpawn = 4,    // server -> client, reliable: a replicated actor appears (net id, kind, fields)
    EntityDespawn = 5,  // server -> client, reliable
    EntityState = 6,    // server -> client, unreliable: transforms and animation at the sim tick
    Intent = 7,         // client -> server, reliable: what the player asked for (interact, place, buy, ...)
    Present = 8,        // server -> client, reliable: something to show (a message window, a choice, a fade)
    Answer = 9,         // client -> server, reliable: the player's answer to a Present (choice, close)
    Digest = 10,        // server -> client, reliable: per-domain hashes (stale picture check, PLAN 6.5)
    PlayerRecord = 11,  // server -> client, reliable: the player's own record (bags, money, friendships)
    Position = 12,      // client -> server, unreliable: own avatar position at 20/s (D1)
    WorldTime = 13,     // server -> client, reliable: daytime, day count, weather, sent when it changes (at most 1/s)
    Place = 14,         // server -> client, reliable: where the player stood when it last played here (its record), once after the snapshot
    Refusal = 15,       // server -> client, reliable: an intent of this player the server did not run, and why
    PlayerData = 16,    // server -> client, reliable: the player's own game data the world keeps per player (claims, friendships; P6a)
    Travel = 17,        // both ways, reliable: an area move, its vote and the clients' follow (P7)
    Photo = 30,        // both ways, reliable: photo history credit + island photo slot sync (H15)
    Moment = 31,        // server -> acting client, reliable: dex/recipe/habitat presentation moments (H16)
    RetiredLogs = 32,   // retired: older servers asked for a client's logs with it; dropped unread, the number is not used again
    RawInput = 33,      // client -> server, reliable: raw button press + look ray (strict A4, never results)
    Prompt = 34,        // server -> client, unreliable: authoritative server-resolved look target prompt
    Cue = 35,           // server -> client, unreliable: ephemeral A1 visual/audio/camera/banner cue
};
inline constexpr uint8_t kKindFirst = 1, kKindLast = 35;

struct KindInfo {
    Kind kind;
    const char* name;
    nxrt::world_link::Channel channel;
    uint8_t version;   // the body's schema version in this build
    bool live;         // handled in this build
};
// The kind's row, or null for an id this build does not know.
const KindInfo* kind_info(uint8_t id);

inline constexpr size_t kFrameHead = 2;
// A message: frame head + body.
std::vector<uint8_t> frame(Kind k, const uint8_t* body, size_t n);
// Splits a received message. False with *why for a short message, an unknown kind, another schema version or a kind on the wrong channel.
bool parse(const std::vector<uint8_t>& msg, nxrt::world_link::Channel ch, const KindInfo** kind, const uint8_t** body, size_t* n,
           std::string* why);

// ---- handshake (pkp_world_proto_handshake.cpp) ----
// Refusal and goodbye codes the game layer sends (the transport's own are below 0x100, nxrt/world_link.h).
enum Code : uint16_t {
    kRefuseProtocol = 0x100,   // another protocol version
    kRefuseRuntimeBuild,       // another runtime build (exe / runtime library)
    kRefuseMainBuild,          // another lifted main (game version)
    kRefuseSites,              // another set of hook sites
    kRefusePassword,           // wrong or missing password
    kRefuseFull,               // no free player slot
    kRefuseSameUuid,           // a player with this UUID is already connected
    kRefuseBadUuid,            // not 32 hex digits
    kRefuseBadHello,           // the hello does not parse
    kByeServerStopping = 0x180,
    kByeClientQuit,
    kByeSlotLost,              // the server no longer holds the player's slot
    kByeKicked,                // the server's operator removed the player (console kick)
    kByeNoSnapshot,            // the server could not make the join snapshot
    kByeBadSnapshot,           // the client could not use the snapshot
};
const char* code_name(uint16_t code);   // the transport's codes too

struct Hello {
    uint16_t protocol = kProtocolVersion;
    std::string runtime_build;   // "src-" PKP_WORLD_SOURCE_HASH (game layer source hash: matches across Windows and Linux)
    std::string main_build;      // main's NSO build id, 64 hex digits
    std::string sites;           // PKP_SITES_HASH (runtime/games/pkp/CMakeLists.txt)
    std::string uuid;            // the player's UUID, 32 lowercase hex digits (the save's m_UserID)
    std::string name;            // shown in logs and the console
    std::string password;        // empty: none. Sent as given (v1 trusts the network, PLAN 3.5)
    std::vector<uint8_t> look;   // the player's look (layout::kLookBytes, m_CharacterCreate[0] of its own save), or empty
};
inline constexpr uint8_t kWelcomeKnown = 1;   // server already had a record for this UUID before this join

struct Welcome {
    uint8_t slot = 0;          // the PM slot = member index the server bound this player to (1..3 first; 0, the server's own body, for a 4th)
    uint8_t max_players = 0;
    uint8_t players = 0;       // connected, this one included
    uint32_t session = 0;      // random per server start (logs on both sides name the same run)
    uint16_t tick_hz = 0;      // the server's sim tick
    std::string name;          // authoritative display name for this player (from server record / hello)
    uint8_t flags = 0;         // bitmask of kWelcome*
};

std::vector<uint8_t> encode(const Hello& h);
bool decode(const std::vector<uint8_t>& b, Hello* h, std::string* why);   // false only for a hello that does not parse
std::vector<uint8_t> encode(const Welcome& w);
bool decode(const std::vector<uint8_t>& b, Welcome* w, std::string* why);
// This process's hello fields (builds; main's module at main_base). uuid, name and password are the caller's.
Hello local_hello(uint64_t main_base);
// The exact-build rule: 0 when `theirs` may join a server whose own hello is `ours`, else the refusal code with *text for the player.
uint16_t check_build(const Hello& theirs, const Hello& ours, std::string* text);
bool valid_uuid(const std::string& s);                  // 32 lowercase hex digits, not all zero
bool parse_uuid(const std::string& s, uint8_t out[16]); // decodes valid_uuid() into 16 bytes

// ---- the join snapshot (pkp_world_proto_snapshot.cpp) ----
// The world's save files as the server's own save wrote them (paths "/DIR/FILE" in the save, bytes = what was written, not the file's
// size: the game never truncates), each deflated (zlib) unless that does not make it smaller. Body: u32 id, u32 server tick (low 32 bits),
// u8 file count, then per file: str path, u8 method (0 stored, 1 zlib), u32 size, u32 stored size, the stored bytes.
struct SnapshotFile {
    std::string path;
    std::vector<uint8_t> bytes;
};
struct Snapshot {
    uint32_t id = 0;
    uint32_t tick = 0;
    std::vector<SnapshotFile> files;
};
struct SnapshotSizes {
    size_t raw = 0, packed = 0;   // file bytes, body bytes
    double ms = 0;                // time spent packing / unpacking
};
std::vector<uint8_t> encode(const Snapshot& s, SnapshotSizes* sz);
bool decode(const uint8_t* body, size_t n, Snapshot* s, SnapshotSizes* sz, std::string* why);

// ---- entities, players, time (pkp_world_proto_entities.cpp) ----
// An entity is named by (kind, key). Player: key = member index (0..3). Resident (every kind-2 actor: creature, NPC, wild): key = its
// CharacterStatus index (actor + 0x382c, < 0x41a), the same on server and client since both load the same world; the game's actor
// ids (0x2xxx) are handed out in spawn order and differ between processes.
// Item (P4): a ground item of the server's drop manager, key = its net slot (important list index, or 0x80 + normal list index); its spawn's
// look bytes are an ItemLook (pkp_world_proto_world.cpp); it has no state rows.
enum class EntityKind : uint8_t { Player = 1, Resident = 2, Item = 3 };
enum class Motion : uint8_t { Idle = 0, Walk = 1 };   // the server's own moved / still test (logs; the pose comes from Anim)
inline constexpr uint8_t kEntityVisible = 1, kEntityAirborne = 2;   // EntityRow::flags (airborne: players, from their Position)
// An actor's animation state as the game keeps it (world/shared/pkp_world_anim.h); 0 = unknown / none. form: a player's character number
// (+0x5a44: a transformation); motion: the index of the motion its movement component plays (walk, run, jump, glide, swim); action: its
// action id ([+0x18b8]+0x984). Before these, a transformation showed only on its own client and every remote body slid in an idle pose.
struct Anim {
    uint16_t form = 0, motion = 0, action = 0;
    bool operator==(const Anim&) const = default;
};
struct EntityRow {
    EntityKind kind = EntityKind::Resident;
    uint16_t key = 0;
    float pos[3] = {};
    float heading = 0;
    Motion motion = Motion::Idle;
    uint8_t flags = 0;
    Anim anim;
};
// EntityState (unreliable): u32 seq, u32 server tick, u8 part, u8 parts, u8 rows, rows of 27 bytes (u8 kind, u16 key, 3 x f32 pos,
// f32 heading, u8 motion, u8 flags, u16 form, u16 motion index, u16 action). One state is cut into parts that each fit one datagram; a
// client takes each part as it comes.
struct EntityState {
    uint32_t seq = 0, tick = 0;
    uint8_t part = 0, parts = 1;
    std::vector<EntityRow> rows;
};
inline constexpr size_t kRowsPerPart = 36;   // 11 + 36 * 27 = 983 B + the frame head: under world_link's unreliable cap (1100 B)
// EntitySpawn (reliable): u8 kind, u16 key, u16 the server's actor id (logs), u8 look length + look bytes (players: the
// layout::kLookBytes of the look record; residents: the 0x32-byte record of
// world/shared/pkp_world_residents.h, which a client with no actor for it spawns from). At most 64 look bytes.
struct EntitySpawn {
    EntityKind kind = EntityKind::Resident;
    uint16_t key = 0, actor_id = 0;
    std::vector<uint8_t> look;
};
struct EntityDespawn {   // reliable: u8 kind, u16 key
    EntityKind kind = EntityKind::Resident;
    uint16_t key = 0;
};
struct WorldTime {       // reliable: f32 daytime (s since midnight), u32 days, u8 weather
    float daytime = 0;
    uint32_t days = 0;
    uint8_t weather = 0;
};
// Position flags: kPosPlaced = the client has put its player where the Place said (or there was nothing to restore): before it, its
// positions are the boot's spawn point and the server keeps the record as it was; kPosAirborne = the player is in the air (G0.7).
inline constexpr uint8_t kPosPlaced = 1, kPosAirborne = 2, kPosHasRay = 4;
struct Position {        // client -> server, unreliable: u32 seq, 3 x f32 pos, f32 heading, u8 flags, anim, [optional cam_pos[3] + cam_dir[3]]
    uint32_t seq = 0;
    float pos[3] = {};
    float heading = 0;
    uint8_t flags = 0;
    Anim anim;            // the sender's own player
    float cam_pos[3] = {};
    float cam_dir[3] = {};
};
struct Place {           // server -> client, reliable: u8 has (0: no record, stay where the boot put you), 3 x f32 pos, f32 heading
    bool has = false;
    float pos[3] = {};
    float heading = 0;
};
std::vector<uint8_t> encode(const EntityState& s);
bool decode(const uint8_t* body, size_t n, EntityState* s, std::string* why);
std::vector<uint8_t> encode(const EntitySpawn& s);
bool decode(const uint8_t* body, size_t n, EntitySpawn* s, std::string* why);
std::vector<uint8_t> encode(const EntityDespawn& s);
bool decode(const uint8_t* body, size_t n, EntityDespawn* s, std::string* why);
std::vector<uint8_t> encode(const WorldTime& t);
bool decode(const uint8_t* body, size_t n, WorldTime* t, std::string* why);
std::vector<uint8_t> encode(const Position& p);
bool decode(const uint8_t* body, size_t n, Position* p, std::string* why);
std::vector<uint8_t> encode(const Place& p);
bool decode(const uint8_t* body, size_t n, Place* p, std::string* why);
const char* kind_name(EntityKind k);

// ---- world actions (P4, pkp_world_proto_world.cpp) ----
// Intent (client -> server, reliable): u32 seq, u8 type, then the type's fields. The client captures the player's action at the game's
// own cut point and applies nothing; the server runs the game's path for that player and sends the result as deltas.
enum class IntentType : uint8_t {
    Break = 1,      // the block break leaf 0x9c0810's arguments as the client's player called it: 8 registers + 7 stack words
    Place = 2,      // a block placed: the cell writer 0x137e20's arguments from the placement 0x593e9c, and the item word placed
    Pickup = 3,     // a ground item taken: the server's net slot and the item word the client saw there
    Drop = 4,       // the bag drop 0x2ebe0c: the selected bar slot, its item word and the count
    BagOrder = 5,   // the bag rearranged on the client (bag screen): the whole bag; the server takes it when it holds the same items
    AddPart = 6,    // a placed part (furniture, decoration): the part add 0x211de0's record (kPartRec bytes) and its descriptor
    PickUpPart = 7, // a placed part picked up (0x1a921c): its anchor cell and part id
    Talk = 8,       // (P5a) the A press started a talk (0x3180e0 from the press handler): the resident's chara and the client's actor id of it
    Buy = 9,        // (P6a) the shop's buy 0xe88868: menu = {screen player, entry, count, flag}
    Claim = 10,     // (P6a) the challenge claim 0x645c90: menu[0] = the challenge id
    Container = 11, // (P6a) the container screen's commit 0xff3be8: menu = {kind, type, id}; `bag` the new bag, `slots` the new container
    BreakPart = 13, // (P6e) a swing tool's hit on a placed part: the part break leaf 0x9c1590's arguments as the client's player called it
                    // (8 registers + 7 stack words, as Break) and `tool`, the kBreakPartTool bytes its x5 points at (has_tool false: x5
                    // was 0); the server runs the leaf (the part and, for a container, its contents)
    BreakDrop = 14, // (P6e) the swing tool's drop of what it broke (0x42cd5c: the block's or the part's item), sent right after its
                    // Break / BreakPart: regs[3], regs[5], regs[6] = w3, w5, w6, regs[4] = s0's bits, stack[0] = [sp]; `slot` the item
                    // slot x1 points at, `at` the position x2 points at; the server spawns it through the same function in the player's
                    // scope when that player's break before it removed something
    BuildKit = 15,  // (H6) building kit deposit / press / completion: cell[0..2] = 6-byte object key (x, y, z), menu[0] = BuildAction
                    // (1 Start, 2 Recall, 3 Complete, 4 Press), bag = post-deposit bag (Start only, empty otherwise)
    Follow = 16,    // the player's own follow call (d-pad Up: 0x3fc460 -> 0x404e34 per nearby creature): chara, actor as Talk; the server
                    // gives that resident to the player's body (followers::call), so the party is the server's
    Craft = 17,     // native Craft (0xe3/0xee) execution intercept 0x74df80: menu = {recipe_id, count, consume, 0}
    StampExchange = 18, // native Stamp Rally (0x127) coin exchange intercept 0x645ebc: menu = {0, 0, 0, 0}
    ActorHit = 19,  // ability hitbox hit on a resident (0x428ea0): chara, regs[3..7], flag (turn), upper (skip_vfx), hit_rec[48]
};
// BuildKit's menu[0]: which building kit operation the player asked for.
enum class BuildAction : uint32_t {
    Start = 1,      // kit screen confirmed Start (materials taken from bag; server verifies subset & sets state 6)
    Recall = 2,     // state-9 kit press when worker is away (0x8739f8 -> state 0xa)
    Complete = 3,   // state-9 completion press on class 0x327d8d8 (0x85ec8c -> state 0xc)
    Press = 4,      // generic kit press at (x, y, z) (bot `kit` command: starts if 0/1, recalls/completes if 9)
};
inline constexpr size_t kPartRec = 0x14, kPartDesc = 0x4c;
inline constexpr size_t kRemoveStack = 0x98;   // the part remove 0x137620's stack arguments as the placement passes them ([sp] .. [sp+0x90])
inline constexpr size_t kMaxRemoves = 64;      // part removes one placement may run before its part add (one per footprint cell)
// A part remove the client's placement ran before its part add (the replaceable parts in the new part's footprint): the cell, the value
// arguments w4..w7 and the stack arguments, replayed by the server in the same order before the add.
struct PartRemove {
    int16_t cell[3] = {};
    uint64_t regs[4] = {};                 // x4..x7
    uint8_t stack[kRemoveStack] = {};
};
inline constexpr size_t kBagSlots = 130;   // the one bag (save root + 0x13d5150, 16 bytes a slot)
struct BagSlot {
    uint32_t item = 0;   // item word (bits 0-12 item id, 13-20 variant, bit 31 kept)
    uint8_t count = 0;
    bool operator==(const BagSlot& o) const { return item == o.item && count == o.count; }
};
struct Intent {
    uint32_t seq = 0;
    IntentType type = IntentType::Break;
    uint64_t regs[8] = {};      // Break, BreakPart: x0..x7 (BreakDrop: see IntentType)
    uint64_t stack[7] = {};     // Break, BreakPart: the stack arguments ([sp], [sp+8], ...)
    bool has_tool = false;      // BreakPart
    uint8_t tool[0x18] = {};    // BreakPart: the leaf's x5 record (layout::kBreakPartTool bytes)
    uint8_t slot[0x10] = {};    // BreakDrop: the item slot {vtable, u32 item word, u8 count}
    float at[3] = {};           // BreakDrop: the position
    int16_t cell[3] = {};       // Place, PickUpPart: x, y, z
    uint16_t block = 0;         // Place: block id; PickUpPart: part id
    uint8_t upper = 0;          // Place: upper bits (w5)
    uint8_t flag = 0;           // Place: w7
    uint8_t desc[0x18] = {};    // Place: the 0x16-byte record x6 points at (+0xc the player's actor id, +0x10 rotation)
    uint32_t item = 0;          // Place / Pickup / Drop: item word
    uint16_t net = 0;           // Pickup: net slot
    uint8_t bar = 0, count = 0; // Drop: the bag slot under the client's cursor (save root + kSelectedSlot), count
    std::vector<BagSlot> bag;   // BagOrder: kBagSlots slots
    uint8_t part_rec[kPartRec] = {};     // AddPart: the record (+0 u16 part id, +2/+4/+6 x, y, z, +0xa direction, +0xe..+0x10 variant)
    bool has_desc = false;               // AddPart: false: the game's default descriptor
    uint8_t part_desc[kPartDesc] = {};   // AddPart
    std::vector<PartRemove> removes;     // AddPart: the part removes the placement ran first (at most kMaxRemoves)
    uint16_t chara = 0;                  // Talk, Follow: the resident's CharacterStatus index (the same on server and client)
    uint16_t actor = 0;                  // Talk, Follow: the client's own actor id of it (logs; actor ids differ between processes)
    uint32_t menu[4] = {};               // Buy, Claim, Container: the call's value arguments (see IntentType)
    std::vector<BagSlot> slots;          // Container: the container's slots after the move (at most kMaxContainerSlots)
    uint8_t hit_rec[0x30] = {};          // ActorHit: 48-byte hit record from 0x426560 -> 0x428ea0
};
inline constexpr size_t kMaxContainerSlots = 4096;
// CellDelta (server -> client, reliable): u16 rows, each: u32 cell word (x & 0xfff | (y & 0xff) << 12 | z << 20), u8 flags, u8 length,
// the bytes the game's cell serializer 0x20df00 wrote for those flags (flags bit 0: the 0x1c-byte cell record with the anchored part).
// The client hands them to the game's cell apply 0x20eda0, as a Link Play member applies its host's cells.
struct CellRow {
    uint32_t word = 0;
    uint8_t flags = 0;
    std::vector<uint8_t> bytes;
    int x() const { return static_cast<int>(word & 0xfff); }
    int y() const { return static_cast<int>((word >> 12) & 0xff); }
    int z() const { return static_cast<int>(word >> 20); }
};
inline uint32_t cell_word(int x, int y, int z) {
    return (static_cast<uint32_t>(x) & 0xfff) | ((static_cast<uint32_t>(y) & 0xff) << 12) | (static_cast<uint32_t>(z) << 20);
}
struct CellDelta {
    std::vector<CellRow> rows;
};
// Refusal (server -> client, reliable): u32 the intent's seq, u8 its type, str why. The server also sends the player's record again,
// so the client's bag shows the server's.
struct Refusal {
    uint32_t seq = 0;
    IntentType type = IntentType::Break;
    std::string why;
};
// PlayerRecord (server -> client, reliable): the player's own bag and money as the server keeps them (version 2: u32 record version,
// u32 money, u8 slots, per slot
// u32 item word + u8 count). The client writes them into its one bag.
struct PlayerRecord {
    uint32_t version = 0;   // (P6c) bumped by the server on every change of this player's record; an Outcome names the one it started from
    uint32_t money = 0;
    std::vector<BagSlot> bag;
};
// The look bytes of an Item spawn: u32 item word, u8 count, 3 x f32 position (17 bytes).
struct ItemLook {
    uint32_t item = 0;
    uint8_t count = 0;
    float pos[3] = {};
};
std::vector<uint8_t> encode(const Intent& i);
bool decode(const uint8_t* body, size_t n, Intent* i, std::string* why);
std::vector<uint8_t> encode(const CellDelta& d);
bool decode(const uint8_t* body, size_t n, CellDelta* d, std::string* why);
std::vector<uint8_t> encode(const PlayerRecord& r);
bool decode(const uint8_t* body, size_t n, PlayerRecord* r, std::string* why);
std::vector<uint8_t> encode(const Refusal& r);
bool decode(const uint8_t* body, size_t n, Refusal* r, std::string* why);
std::vector<uint8_t> encode_look(const ItemLook& l);
bool decode_look(const std::vector<uint8_t>& b, ItemLook* l);
const char* intent_name(IntentType t);

// ---- talks (P5a, pkp_world_proto_talk.cpp; modding-docs world-server/P5-NOTES.md) ----
// The server runs a talk's event script for the player who pressed A (the causer) and streams what its message body 0x44f820 asks the
// window for. A client shows it with the game's own window calls on its screen 0 and answers each wait (D9: one round trip late).
enum class PresentType : uint8_t {
    Start = 1,     // a talk of `causer` with resident `chara` started on lane `lane`
    Message = 2,   // a message (seq): `mode` 0 a new window (0xaa1324), 1 the next text in the open one (0xaa1438), 2 a timed one (0xaa1600)
    Choices = 3,   // a choice list (seq): ids, kinds, the list's tail bytes; `value` = the 0xaa31c0 argument that followed it
    Close = 4,     // the window closed: `mode` 0 = 0xaa2604, 1 = 0xaa26dc
    Cue = 5,       // a script command ran on the talk's lane: `value` = its id (what the scene does, for the census and the client's log);
                   // (P6d) with `ui_image` (and `ui_track`, `ui_argc`, `ui_args` as for Ui) a presentation command the server did not run
                   // (camera, fade): the causer plays it on its own lane 0 and answers nothing
    End = 6,       // the talk is over (`why`); the lane is free
    Queued = 7,    // every talk lane is busy: the talk waits, `value` = its place in the queue
    RemoteUi = 8,  // unified remote talk UI command (0x42 bag picker, 0x43/0x71/0xcf qty, 0x4a variant, 0x05 tutorial, 0x25/0x39/0xca card, 0x3a/0x8a/0x8b/0x8c/0x8d/0x8e)
};
enum class RemoteUiKind : uint8_t {
    None = 0,
    BagPicker = 1,      // 0x42: ui_p[0]=mode, ui_blob=17B 130-slot eligibility bitmask -> ui_vals[0]=slot (0..129 or 0xffff)
    QuantityPicker = 2, // 0x43/0x71/0xcf: ui_p[0]=variant(0=0x43,1=0x71/0xcf), ui_p[1]=item_id, ui_p[2]=max, ui_p[3]=stock -> ui_vals[0]=qty
    ItemVariant = 3,    // 0x4a: ui_p[0]=bag_slot -> ui_vals[0..5]
    Tutorial = 4,       // 0x05: ui_p[0]=tip_id, ui_p[1]=style(0=0xde,1=0x8c) -> ack
    InfoCard = 5,       // 0x25/0x39/0xca: ui_p[0]=which(0=0x25,1=0x39,2=0xca), ui_p[1]=card_id, ui_p[2]=sub -> ack
    StatusOverlay = 6,  // 0x3a (fire-and-forget seq=0): ui_p[0]=open(1)/close(0), ui_p[1]=chara
    MaterialsDrop = 7,  // 0x8a/0x8b: seq=0 open/close(ui_p[0]=0 close); seq>0 wait until closed
    Banner = 8,         // 0x8c/0x8d/0x8e: seq=0 open(ui_p[0]=0/1, ui_p[1]=id); seq>0 wait until closed
};
inline constexpr size_t kMessageBytes = 0x370;     // the message object 0x44f820 builds (0xad640 layout, MESSAGE-CHOICE-RE 3)
inline constexpr size_t kMessageArgsPtr = 0x10, kMessageArgs = 0x28, kMessageArgSize = 0x88, kMessageArgCount = 6;
inline constexpr size_t kChoiceEntry = 0x358, kChoiceKind = 8, kChoiceId = 0x10, kChoiceMax = 6;
inline constexpr size_t kChoiceTailAt = 0x1430, kChoiceTail = 0x14, kChoiceListBytes = 0x1450;
inline constexpr size_t kRunnerImage = 0x2030;    // an event runner (layout::kRunnerSize): the script work area and its tracks
inline constexpr size_t kTrackBytes = 0xa0;        // one track inside the runner (runner + 0x38 + i * 0xa0)
inline constexpr size_t kUiArgsMax = 64;           // command arguments a Ui present carries (8 bytes each: u32 tag, u32 value)
inline constexpr size_t kTextMax = 0xfff;          // one text's bytes (the game's expansion buffer is 0x1000)
// A text as the client's game will look it up (`raw`, the bank's text with its tags) and as the server's game expanded it for the
// causer (`expanded`: every tag resolved on the server, PLAN 3.4); the client shows `expanded` where its own expansion meets `raw`.
struct TextPair {
    std::string raw, expanded;
};
struct Present {
    uint32_t talk = 0;
    PresentType type = PresentType::Start;
    uint8_t flags = 0;
    uint8_t causer = 0;    // member index
    uint8_t lane = 0;
    uint16_t chara = 0;
    uint32_t seq = 0;
    uint8_t mode = 0;
    std::vector<uint8_t> msg;            // Message: kMessageBytes, the args pointer at kMessageArgsPtr stored as an offset into it
    std::vector<uint32_t> choice_kinds;  // Choices: per entry +kChoiceKind
    std::vector<uint16_t> choice_ids;    // Choices: per entry +kChoiceId (a text id)
    uint8_t choice_tail[kChoiceTail] = {};
    uint32_t value = 0;
    std::string why;
    std::vector<TextPair> texts;         // Message: its text; Choices: one per entry (P5b)
    uint32_t ui_track = 0;               // Ui: the waiting track's offset in the runner
    uint32_t ui_argc = 0;                // Ui: the command's argument count (its record + 0x10)
    std::vector<uint8_t> ui_image;       // Ui: the runner, kRunnerImage bytes
    std::vector<uint8_t> ui_args;        // Ui: the argument list, 8 bytes each (at most kUiArgsMax)
    RemoteUiKind ui_kind = RemoteUiKind::None; // RemoteUi
    uint32_t ui_p[4] = {};                     // RemoteUi scalar params
    std::vector<uint8_t> ui_blob;              // RemoteUi optional blob (e.g. 17 B 0x42 eligibility mask)
};
enum class AnswerType : uint8_t { Advance = 1, Choice = 2, Text = 3, UiResult = 4 };
struct Answer {   // client -> server, reliable
    uint32_t talk = 0, seq = 0;
    AnswerType type = AnswerType::Advance;
    uint8_t index = 0;      // Choice: the picked index
    uint16_t text_id = 0;   // Choice: the picked entry's text id (the server checks it)
    std::string text;       // Text: a keyboard's text
    uint8_t ui_status = 0;  // UiResult: 0 = ok/done, 1 = cancelled
    uint8_t ui_count = 0;   // UiResult: 0..6
    uint32_t ui_vals[6] = {};
};
std::vector<uint8_t> encode(const Present& p);
bool decode(const uint8_t* body, size_t n, Present* p, std::string* why);
std::vector<uint8_t> encode(const Answer& a);
bool decode(const uint8_t* body, size_t n, Answer* a, std::string* why);
const char* present_name(PresentType t);

// ---- the shared game data (P6a, pkp_world_proto_game.cpp; modding-docs world-server/P6-NOTES.md) ----
// FieldDelta (server -> client, reliable): runs of the save root (save root + `at`, `bytes`) that changed on the server in the regions
// the world shares (story, contents, shop, challenges, histories, placement records, containers; world/server/pkp_world_regions.h).
// Body: u32 seq, u8 flags, u16 runs, per run u32 at, u32 length, the bytes. kFieldCatchUp: a joining player's catch-up (everything that
// changed since its snapshot's save was asked), sent once before the live deltas reach it.
inline constexpr uint8_t kFieldCatchUp = 1;
struct FieldRun {
    uint32_t at = 0;
    std::vector<uint8_t> bytes;
};
struct FieldDelta {
    uint32_t seq = 0;
    uint8_t flags = 0;
    std::vector<FieldRun> runs;
};
// PlayerData (server -> client, reliable): the player's own data of the world, sent whole at the join and when it changes.
// Body: u16 claimed challenge ids + the ids (u16), u16 friendship rows + per row u16 chara and the kFriendBytes bytes.
// The friendship bytes are the per-player fields of the creature's live record (save root + 0x120 + chara * 0x180): kFriendFields.
struct FriendField {
    uint16_t at, size;
};
inline constexpr FriendField kFriendFields[] = {{0x2c, 5}, {0x175, 9}};   // points, thanks, present level; the daily gate bytes
inline constexpr size_t kFriendBytes = 14;
struct FriendRow {
    uint16_t chara = 0;
    uint8_t bytes[kFriendBytes] = {};
};
inline constexpr size_t kMaxStampBytes = 0x100;
struct PlayerData {
    std::vector<uint16_t> claimed;
    std::vector<FriendRow> friends;
    std::vector<uint8_t> stamp;   // the player's own stamp card (empty: none recorded yet, the client keeps its save's); at most kMaxStampBytes
};
std::vector<uint8_t> encode(const FieldDelta& d);
bool decode(const uint8_t* body, size_t n, FieldDelta* d, std::string* why);
std::vector<uint8_t> encode(const PlayerData& p);
bool decode(const uint8_t* body, size_t n, PlayerData* p, std::string* why);

// ---- area travel (P7, pkp_world_proto_travel.cpp; modding-docs world-server/P7-NOTES.md) ----
// D2: the whole server is in one area. A move is asked (a client's map departure or gate, the server's own story, the console), every
// connected player votes (O1: all must agree; no answer within the Ask's `wait_s` counts as yes; one No cancels it and the Cancel names
// who), then the server makes the move on its own game and every client follows it with the new stage's save files.
enum class TravelType : uint8_t {
    Request = 1,   // client -> server: its player asked for a move (filer, stage / index, w2..w5, reason)
    Ask = 2,       // server -> client: vote on move `id` (`text` the asker's name, `wait_s` the seconds left)
    Vote = 3,      // client -> server: the player's answer to Ask `id`
    Cancel = 4,    // server -> client: move `id` is off (`text` why: who said no, or the server's refusal)
    Begin = 5,     // server -> client: move `id` was agreed; the server's game is moving (stop positions, wait for Go)
    Go = 6,        // server -> client: the server is in the new area; `snapshot` its save files (a Snapshot body): file the same move
    Ready = 7,     // client -> server: the client is in the new area (its stage is up)
    Done = 8,      // server -> client: the move is over for this client (its stream starts again)
};
enum class TravelReason : uint8_t { Map = 1, Gate = 2, Story = 3, Console = 4, DreamEnter = 5, DreamLeave = 6 };
enum class TravelVote : uint8_t { None = 0, Yes = 1, No = 2 };
inline constexpr uint8_t kTravelByServer = 0xff;   // Travel::requester: the server itself (console, story)
// Body: u32 id, u8 type, u8 reason, u8 requester, u8 filer (1 by stage, 2 by index), u8 stage, u32 index, 4 x u32 w2..w5, u8 vote,
// u16 wait_s, str text, u32 dream_seed, u16 dream_theme, u8 dream_themed, u16 dream_param, f32 dream_scale, u8 dream_return_stage,
// u32 snapshot length + the bytes.
struct Travel {
    uint32_t id = 0;
    TravelType type = TravelType::Request;
    TravelReason reason = TravelReason::Map;
    uint8_t requester = kTravelByServer;   // member index
    uint8_t filer = 1;
    uint8_t stage = 0;
    uint32_t index = 0;
    uint32_t w[4] = {};
    TravelVote vote = TravelVote::None;
    uint16_t wait_s = 0;
    std::string text;
    // H8: Dream Island trip parameters (carried on DreamEnter / DreamLeave for logging and server-side generation).
    uint32_t dream_seed = 0;
    uint16_t dream_theme = 0;
    uint8_t dream_themed = 0;
    uint16_t dream_param = 0;
    float dream_scale = 1.0f;
    uint8_t dream_return_stage = 0;
    std::vector<uint8_t> snapshot;
};
std::vector<uint8_t> encode(const Travel& t);
bool decode(const uint8_t* body, size_t n, Travel* t, std::string* why);
const char* travel_name(TravelType t);
const char* reason_name(TravelReason r);

inline constexpr uint64_t kFnvOffset = 14695981039346656037ull;
inline constexpr uint64_t kFnvPrime = 1099511628211ull;
inline uint64_t fnv1a_step(uint64_t h, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= kFnvPrime;
    }
    return h;
}

// ---- photos (H15 / H19, pkp_world_proto_photo.cpp) ----
// Kind::Photo (30, both ways, reliable): u8 type, u8 stage, u32 seq, u16 subject_or_slot, u32 image_len, image bytes.
inline constexpr uint32_t kPhotoSlotMaxBytes = 0x6400;   // 25600 B per island photo slot
enum class PhotoType : uint8_t {
    TookSubject = 1,   // client -> server: player took photo of subject_id (1..0xcf)
    PlaceSlot = 2,     // client -> server -> peers in same stage: placed photo image in stage's island slot (0..39)
};
const char* photo_type_name(PhotoType t);
struct Photo {
    PhotoType type = PhotoType::TookSubject;
    uint8_t stage = 0;            // PlaceSlot: stage id whose R+0x1232b40 holds the slot (0 = TookSubject / unspecified)
    uint32_t seq = 0;
    uint16_t subject_or_slot = 0;
    std::vector<uint8_t> image;
};
std::vector<uint8_t> encode(const Photo& p);
bool decode(const uint8_t* body, size_t n, Photo* p, std::string* why);
// ---- presentation moments (H16, pkp_world_proto_moment.cpp) ----
// Kind::Moment (31, server -> acting client, reliable): u8 type, u32 seq, 5 x u32 args.
enum class MomentType : uint8_t {
    DexRegistered = 1,   // a = chara, b = the server's actor id, c = its slot arg -> client plays 0x3b9060(0, &its own actor id of chara a)
    RecipeLearned = 2,   // a = recipe_id, b..e = notice flags -> client plays 0x2f5480(0, a, b, c, d, e, 0)
    HabitatFound = 3,    // a = habitat, b = placed, c = flag -> client plays 0x45f2a0(0, a, b, c)
};
const char* moment_type_name(MomentType t);
struct Moment {
    MomentType type = MomentType::DexRegistered;
    uint32_t seq = 0;
    uint32_t a = 0, b = 0, c = 0, d = 0, e = 0;
};
std::vector<uint8_t> encode(const Moment& m);
bool decode(const uint8_t* body, size_t n, Moment* m, std::string* why);
// ---- byte codec used by the encoders (little-endian) ----
// ---- terminal client interaction & screen protocol (pkp_world_proto_terminal.cpp) ----
enum class RawButton : uint8_t {
    Primary = 1,      // break / tool swing
    Secondary = 2,    // place / use held item
    Interact = 3,     // A press: pickup / talk / open container / gimmick
    DPadUp = 4,       // follow call
    DPadDown = 5,     // drop held item
    OpenBag = 6,      // open terminal_ui Bag screen
    OpenCraft = 7,    // open terminal_ui Craft screen
    OpenShop = 8,     // open terminal_ui Shop screen
    OpenClaims = 9,   // open terminal_ui Challenges/Stamp screen
    HotbarSlot = 10,  // select hotbar slot (arg = 0..9)
    AbilityPrev = 11, // D-Pad Left: cycle to previous ability
    AbilityNext = 12, // D-Pad Right: cycle to next ability
};
struct RawInput {
    uint32_t seq = 0;
    RawButton button = RawButton::Interact;
    uint8_t bar_slot = 0;
    uint16_t arg = 0;
    float ray_origin[3] = {};
    float ray_dir[3] = {};
};

enum class PromptTarget : uint8_t { None = 0, Block = 1, Part = 2, Resident = 3, Drop = 4, Container = 5, Gimmick = 6 };
struct Prompt {
    PromptTarget target = PromptTarget::None;
    uint8_t button = 0;
    uint16_t target_id = 0;
    int32_t cell[3] = {};
    std::string label;
};

enum class CueKind : uint8_t { Effect = 1, Sound = 2, Animate = 3, Banner = 4, Camera = 5, Fade = 6, AbilitySync = 7 };
struct Cue {
    CueKind kind = CueKind::Effect;
    uint16_t id = 0;
    uint16_t actor_id = 0;
    float at[3] = {};
    std::string text;
};

std::vector<uint8_t> encode(const RawInput& m);
bool decode(const uint8_t* body, size_t n, RawInput* m, std::string* why);
std::vector<uint8_t> encode(const Prompt& m);
bool decode(const uint8_t* body, size_t n, Prompt* m, std::string* why);
std::vector<uint8_t> encode(const Cue& m);
bool decode(const uint8_t* body, size_t n, Cue* m, std::string* why);
const char* raw_button_name(RawButton b);

struct Writer {
    std::vector<uint8_t> b;
    Writer& u8(uint8_t v) { b.push_back(v); return *this; }
    Writer& u16(uint16_t v) { return u8(static_cast<uint8_t>(v)).u8(static_cast<uint8_t>(v >> 8)); }
    Writer& u32(uint32_t v) { return u16(static_cast<uint16_t>(v)).u16(static_cast<uint16_t>(v >> 16)); }
    Writer& f32(float f) { uint32_t v; std::memcpy(&v, &f, 4); return u32(v); }
    Writer& u64(uint64_t v) { return u32(static_cast<uint32_t>(v)).u32(static_cast<uint32_t>(v >> 32)); }
    Writer& bytes(const uint8_t* p, size_t k) { b.insert(b.end(), p, p + k); return *this; }
    Writer& str(const std::string& s) {
        const size_t n = s.size() < 0xffff ? s.size() : 0xffff;
        u16(static_cast<uint16_t>(n));
        b.insert(b.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
        return *this;
    }
};
struct Reader {
    const uint8_t* p;
    size_t n, o = 0;
    bool ok = true;
    Reader(const uint8_t* p_, size_t n_) : p(p_), n(n_) {}
    bool need(size_t k) { if (o + k > n) ok = false; return ok; }
    uint8_t u8() { return need(1) ? p[o++] : 0; }
    uint16_t u16() { const uint16_t lo = u8(); return static_cast<uint16_t>(lo | (u8() << 8)); }
    uint32_t u32() { const uint32_t lo = u16(); return lo | (uint32_t{u16()} << 16); }
    float f32() { const uint32_t v = u32(); float f; std::memcpy(&f, &v, 4); return f; }
    uint64_t u64() { const uint64_t lo = u32(); return lo | (uint64_t{u32()} << 32); }
    void bytes(uint8_t* out, size_t k) {
        if (!need(k)) return;
        std::memcpy(out, p + o, k);
        o += k;
    }
    std::string str() {
        const size_t k = u16();
        if (!need(k)) return {};
        std::string s(reinterpret_cast<const char*>(p + o), k);
        o += k;
        return s;
    }
    bool done() const { return ok && o == n; }
};

}  // namespace nxrt::games::pkp::world::proto
