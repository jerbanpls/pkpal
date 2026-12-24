// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "nvn_sha1.h"
#include "nvn_thread.h"

namespace nxrt::nvn::be {

// What the renderer has to know about a translated shader. The parts, from the inside out: a resource of the stage (ShaderResource) and
// where the game keeps it (ResourceOrigin), the stage's whole interface as its SPIR-V declares it (StageLayout), what the game's compiler
// wrote beside the block (ControlSection), and all of it for one block (TranslatedShader).
// The reflection catalogue on the players' disks stores the enumerators' numbers and the fields of StageLayout: numbers never change.

enum class StageKind : uint8_t { None, Vertex, Fragment, Compute, Geometry, TessControl, TessEval };
const char* stage_text(StageKind stage);   // as results.tsv spells it

// ---- resources ------------------------------------------------------------------------------------------------------

// The value is the VkDescriptorType.
enum class ResourceKind : uint32_t {
    Sampler,
    SampledTexture,   // texture and sampler in one
    Texture,
    Image,            // read and written by texel
    TextureBuffer,
    ImageBuffer,
    UniformBlock,
    StorageBlock,
};
constexpr bool is_block(ResourceKind k) { return k == ResourceKind::UniformBlock || k == ResourceKind::StorageBlock; }
constexpr bool is_image(ResourceKind k) { return k == ResourceKind::Image || k == ResourceKind::ImageBuffer; }

enum class ScalarKind : uint8_t { None, Float, Signed, Unsigned, Bool };

// The view a texture or image has to be bound with. dim, access and format are SPIR-V's numbers.
struct TexelShape {
    uint32_t format = 0;
    ScalarKind scalar = ScalarKind::None;   // what a read gives
    uint8_t dim = 0;
    uint8_t access = 0;                     // 1 through a sampler, 2 by texel
    bool layered = false, multisample = false;
    bool compare = false;                   // a depth comparison
};

// The place in the game's graphics interface that fills a resource. `index` counts within that place.
enum class OriginKind : uint8_t {
    Unknown,
    SupportBlock,       // the translator's own block, not the game's
    DriverBank,         // constant bank 0
    OwnConstants,       // constant bank 1: ControlSection::constants_*
    UniformBlock,
    StorageBlock,
    UniformAsStorage,   // a uniform block that the shader reads as a storage block
    TextureSlot,
    ImageSlot,
    HandleInBlock,      // the game wrote the texture's handle into uniform block `index`
};
struct ResourceOrigin {   // numbers: -1 when not known
    OriginKind kind = OriginKind::Unknown;
    int index = -1;
    int bank = -1, word = -1;    // a uniform block's constant bank; for a texture or image the bank and 32-bit word of its handle
    bool default_bank = false;   // that bank is the default texture bank, by its name
    int number = -1;             // the translator's count of storage blocks
    int address_at = -1;         // the byte of bank 0 where a storage block's address stands
};

struct ShaderResource {
    uint32_t set = 0, binding = 0;
    uint32_t count = 1;       // array length, 0 when open
    ResourceKind kind = ResourceKind::UniformBlock;
    bool used = false;
    bool may_write = true;    // false: a storage block that no instruction can write
    TexelShape texel;         // all but blocks and plain samplers
    ResourceOrigin origin;
    std::string name;
};

// ---- the stage's interface ------------------------------------------------------------------------------------------

struct StageVariable {   // an input or output with a location: `length` vectors of `width` scalars
    uint32_t location = 0, component = 0;
    ScalarKind scalar = ScalarKind::None;
    uint32_t width = 0;
    uint32_t length = 1;
};

struct StageSide {
    std::vector<StageVariable> variables;     // by location, then component
    std::vector<uint32_t> builtins;           // SPIR-V BuiltIn numbers declared
    std::vector<uint32_t> builtins_reached;   // members of built-in blocks that the code addresses
};

struct StageLayout {
    StageKind stage = StageKind::None;
    std::string entry;
    uint32_t workgroup[3] = {};
    std::vector<ShaderResource> resources;   // by set, then binding
    StageSide input, output;
    bool has_support_block = false;

    const ShaderResource* find(uint32_t set, uint32_t binding) const;
};

// Reads a SPIR-V module. False, with the reason, when the words are not one or a resource has no usable type; `out` may be half filled.
// Damaged words are safe.
bool reflect_module(const uint32_t* words, size_t count, StageLayout& out, std::string* error = nullptr);

// ---- the translator's record ----------------------------------------------------------------------------------------

// The "resources" column of results.tsv says for each resource which word of which constant bank the game's code takes it from.
struct RecordEntry {
    enum class Kind : uint8_t { Uniform, Storage, Handle };   // Handle: textures and images
    Kind kind = Kind::Uniform;
    int set = -1, binding = -1;
    int bank = -1, word = -1;   // bank -1 of a handle: the default texture bank
};
bool parse_record(std::string_view text, std::vector<RecordEntry>& out);
// Fills in the origins. False when an entry does not fit the layout; the others are applied all the same.
bool apply_record(StageLayout& layout, const std::vector<RecordEntry>& record);

// ---- the block and its control section ------------------------------------------------------------------------------

// The block's name in every cache, on every player's disk: the first 16 hex digits of its SHA-1.
std::string block_key(const uint8_t* code, uint32_t size);

struct ControlSection {
    bool valid = false;     // when false the rest means nothing
    bool switch2 = false;   // which of the two forms
    int stage = 0;          // Switch 2: 0 vertex, 1 fragment, 2 geometry, 3 and 4 tessellation, 5 compute; Switch 1: -1
    uint32_t block_size = 0;
    uint32_t program_start = 0, program_size = 0;
    uint32_t constants_at = 0, constants_size = 0;
    uint32_t workgroup[3] = {};
    uint32_t shared_bytes = 0;
    struct {
        uint8_t uniform_blocks = 0, storage_blocks = 0, textures = 0, images = 0;
    } table;                // Switch 2 compute: entries of the resource table in bank 0
};
ControlSection read_control_section(const uint8_t* control);
void apply_nvn2_compute_table(StageLayout& layout, const ControlSection& control);

// ---- the support block ----------------------------------------------------------------------------------------------

// Set 0 binding 0 of every stage, laid out by the translator (std140). Only the scales are ever set; the rest stays zero.
struct SupportBlock {
    uint32_t before_scales[44];
    int32_t fragment_scales[4];   // [0]: how many of the scales belong to the fragment stage
    float scales[73][4];          // [0] of each: the target, 64 textures, 8 images
    uint32_t after_scales[8];
};
static_assert(offsetof(SupportBlock, fragment_scales) == 0xB0 && offsetof(SupportBlock, scales) == 0xC0 && sizeof(SupportBlock) == 0x570);
SupportBlock default_support_block();   // nothing is scaled

// ---- one shader -----------------------------------------------------------------------------------------------------

// Where a shader's SPIR-V words were read from. Words from the preload pack or the shader archive are not kept in the TranslatedShader: the
// frame is read and decompressed again when a module or a variant is made (shader_words). A run loads ~6,600 shaders (1.1 GiB of
// words: the game sets every program at boot) and ~700 of them ever become a module. The pack and the archive's segments are not
// changed under a running game, so the same frame gives the same words the reflection was made from. A loose <hash>.spv may be written
// again while the game runs (a translator beside it), and a stage the runtime generates has no file: those keep their words.
enum class SpirvFrom : uint8_t { Memory, Pack, Archive };
using SpirvWords = std::shared_ptr<const std::vector<uint32_t>>;

struct TranslatedShader {
    std::string hash;   // block_key
    StageKind stage = StageKind::None;
    StageLayout layout;
    ControlSection control;
    std::vector<uint8_t> constants;     // copied: the game may reuse the block's memory
    uint32_t workgroup[3] = {1, 1, 1};
    uint32_t push_constant_bytes = 0;   // only stages the renderer makes itself have any
    std::vector<uint32_t> spirv;        // empty when the cache reads the words again on demand
    uint32_t spirv_words = 0;
    SpirvFrom spirv_from = SpirvFrom::Memory;
};

// `record`: the block's resources column, or null. `ready`: its layout with the record applied; `words` and `record` are then not looked
// at. False, with the reason, when the block cannot be used; `out` may be half filled.
bool make_translated_shader(const uint8_t* code, const uint8_t* control, std::vector<uint32_t> words, const std::string* record,
                            TranslatedShader& out, std::string* error = nullptr, const StageLayout* ready = nullptr);

// ---- the runtime cache ----------------------------------------------------------------------------------------------

// One results.tsv row: the hash in its first column and where the row lies in the text (offset from `base`, length without the
// line end). index_rows: every non-empty row of `text`, a block of whole lines that starts at offset `base` of the file.
struct RowRef {
    std::string hash;
    size_t offset, length;
};
std::vector<RowRef> index_rows(std::string_view text, size_t base);

// A directory holding <hash>.spv files and results.tsv. Lookups are keyed by the hash of the code block.
class ShaderCache {
public:
    ShaderCache() = default;
    ~ShaderCache();
    ShaderCache(const ShaderCache&) = delete;
    ShaderCache& operator=(const ShaderCache&) = delete;

    // Opens `dir`: reads results.tsv once, indexes its lines by the hash in column 1 and lets the text go. False (logged) if results.tsv
    // cannot be read or has no "resources" column. A cache opens once: a second open() returns false.
    bool open(const std::string& dir);
    // The stage whose code block is at `code` (guest = host memory) with control section `control`. Hashes the block,
    // loads <hash>.spv on first use and keeps the TranslatedShader for the life of the process (the pointer stays valid).
    // Null if there is no usable .spv (logged once per hash) or the control section is malformed.
    // Hashing costs a pass over the block: call it when the program is set, not per draw.
    const TranslatedShader* find(const uint8_t* code, const uint8_t* control);
    // A TranslatedShader that find() already loaded, or null. Never loads: a TranslatedShader needs the code block (its control

    // A TranslatedShader for pipeline building only (S24, the shader preparation): SPIR-V, stage and reflection from <hash>.spv and its results.tsv line,
    // no code block, no control section, no constant data. Kept apart from find(): the game's own ShaderInfos never come from here. The
    // pointer stays valid for the life of the cache. Null if the hash has no usable .spv. Any thread.
    const TranslatedShader* load_stub(const std::string& hash);
    // The compute shaders of the order file as it was at open(), in its order, by their rows of results.tsv (no .spv is read).
    std::vector<std::string> ordered_compute();
    // The words of a TranslatedShader this cache made (find or load_stub) whose words it does not keep (SpirvFrom): from the few recently used,
    // else read again from the pack or the archive. Null (logged once per hash) if the frame cannot be read. Any thread.
    SpirvWords words(const TranslatedShader* s);
    size_t loaded() const;   // ShaderInfos built so far
    size_t missing() const;  // hashes asked for that have no usable .spv (or do not reflect)
    bool is_open() const;
    const std::string& dir() const;

    // Live shaders ([nvn] shader_rescan_ms): reads the rows appended to results.tsv since open() or the last rescan (a translator
    // running beside the game writes the .spv first, then its row) and forgets every miss that now has a row, so the next find() of
    // such a block loads it. Returns how many misses were forgotten. Any thread; the cache's own thread calls it while results.tsv grows.
    size_t rescan();
    // Bumped by every rescan() that forgot a miss: a program left unlinked looks for its blocks again when this changes.
    uint64_t generation() const { return generation_.load(std::memory_order_acquire); }

private:
    void rescan_worker(int interval_ms);                               // own thread, from open()
    std::atomic<uint64_t> generation_{0};
    BigThread rescan_thread_;
    std::mutex rescan_mu_;
    std::condition_variable rescan_cv_;
    bool rescan_stop_ = false;                                         // rescan_mu_
    // No lock held while it runs: takes the preloaded words (waiting for a worker that is reading this very file) or reads the .spv
    // itself, builds the TranslatedShader, and only then inserts it under lock_ (if another thread inserted the hash first, that one wins).
    // `record`: the resources column of this block's results.tsv line, or null.
    const TranslatedShader* load(const std::string& hash, const uint8_t* code, const uint8_t* control, uint32_t code_size,
                           const std::string* record);
    // Boot preload ([nvn] shader_order, default shader_order.txt; [nvn] shader_preload_threads, default 6; [nvn] shader_preload_mb, default 1024
    // = how much prepared-but-untaken data the workers may hold): the hashes find() loaded,
    // in the order it first loaded them, are kept in the order file; the next run reads and reflects those .spv files on worker
    // threads from the moment the cache opens, ahead of the game's own program loads, which then only take the prepared reflection.
    // Words from the pack or the archive are not held (SpirvFrom): a TranslatedShader does not keep them either, and holding them made a boot
    // peak of up to shader_preload_mb that the heap kept after it was freed.
    struct Preloaded {
        std::vector<uint32_t> words;   // spirv_from == Memory only
        uint32_t word_count = 0;
        StageLayout refl;   // the resources record already applied
        SpirvFrom from = SpirvFrom::Memory;
    };
    void start_preload();
    void preload_worker();
    std::unique_ptr<Preloaded> preload_one(const std::string& hash);
    void note_order_locked(const std::string& hash, std::string& flush);   // flush: lines to append, written by the caller after unlocking
    void flush_order(const std::string& lines);
    std::unique_ptr<Preloaded> take_preloaded(const std::string& hash);

    // The preload pack (<dir>.preload.pack, nvn_shaders.cpp "the preload pack"): the order file's .spv files in one file, zstd-compressed,
    // written by the runtime after a run's boot preload and read instead of the separate files by the runs after it.
    struct PackEntry {
        uint64_t offset;
        uint32_t csize, usize;
        uint32_t slot;   // position in the pack's index (the reflection catalogue's index)
    };
    void pack_open(std::string_view rows);                             // open(), lock_ held
    bool pack_read(const std::string& hash, std::string& out);         // the pack's frame, stale or not; any thread, no lock
    bool pack_stale(const std::string& hash);                          // translated again since open(); takes loose_mu_
    // The pack (unless stale), else the archive (unless a loose file overrides it), else <dir>/<hash>.spv; `from`: which one served it.
    bool read_spv(const std::string& hash, std::string& out, SpirvFrom* from = nullptr);
    // A TranslatedShader's words leave it (SpirvFrom) into the recently used: load() and load_stub(), for the info that won the insert (lock_).
    void drop_words(TranslatedShader& info);
    void keep_recent(const TranslatedShader* s, SpirvWords w);
    void drop_idle_words();                                            // the rescan thread
    void pack_prefetch();                                              // own thread
    void preload_done();                                               // the last preload worker as it ends
    void pack_build(size_t missing);                                   // own thread
    void* pack_file_ = nullptr;                                        // HANDLE of preload.pack; set in open(), then read-only
    uint64_t pack_data_end_ = 0;
    std::unordered_map<std::string, PackEntry> pack_;                  // the usable entries; set in open(), then read-only
    std::atomic<bool> pack_stop_{false};
    BigThread pack_prefetch_thread_, pack_build_thread_;
    std::atomic<int> pre_live_{0};                                     // preload workers still running
    std::atomic<uint64_t> pre_from_pack_{0}, pre_from_files_{0};       // .spv reads served by the pack / by separate files

    // The reflection catalogue (<dir>.preload.pack.refl, nvn_shaders_refl.cpp): reflect_module's result for each
    // entry of this exact preload.pack, so a launch neither decompresses nor walks the pack's 1.1 GiB of words to reflect them.
    void cat_open();                                                   // pack_open(), lock_ held
    std::unique_ptr<Preloaded> cat_preload(const std::string& hash, const std::string* record);   // null: not in it (or off)
    void cat_note(const std::string& hash, const StageLayout& refl);   // a pack entry reflected by the parser
    bool cat_has(const std::string& hash) const;
    void cat_write();                                                  // preload_done(): new records, if any
    uint64_t pack_digest_ = 0, pack_size_ = 0;                         // the pack's generation: FNV-1a 64 of its index, its size
    uint32_t pack_count_ = 0;
    std::string cat_bytes_;                                            // the catalogue file; set in open(), then read-only
    std::vector<uint32_t> cat_index_;                                  // pack slot -> record (~0u: none); set in open()
    std::vector<uint32_t> cat_offs_;                                   // record -> offset in cat_bytes_, one past the last at the end
    bool cat_on_ = false;
    std::mutex cat_mu_;
    std::unordered_map<uint32_t, std::string> cat_new_;               // pack slot -> serialized record, reflected this run (cat_mu_)
    std::atomic<uint64_t> cat_hits_{0};
    uint64_t pre_start_ms_ = 0;

    // The shader archive (<dir>.archive/NNNNNN.pack, nvn_shaders.cpp "the shader archive"): every translated shader in a few compressed
    // segment files, written by the launcher instead of (or from) the loose .spv files. A loose <hash>.spv always wins over the archive.
    struct ArchiveEntry {
        uint32_t seg;
        uint32_t csize, usize;
        uint64_t offset;
    };
    void archive_open();                                               // open(), lock_ held, after lines_ is filled
    bool archive_has(const std::string& hash);                         // in the archive and no loose .spv overrides it; any thread
    bool archive_frame(const std::string& hash, std::string& comp, uint32_t& usize);   // the compressed frame as stored; any thread
    bool archive_read(const std::string& hash, std::string& out);      // decompressed; any thread
    void archive_note_rows(const std::vector<RowRef>& rows);           // rescan(): a new loose .spv for an archived hash wins from now on
    std::vector<void*> archive_files_;                                 // HANDLEs of the segments; set in open(), then read-only
    std::unordered_map<std::string, ArchiveEntry> archive_;            // set in open(), then read-only
    std::mutex loose_mu_;
    std::unordered_set<std::string> loose_;                            // archived hashes that also have a loose .spv (loose_mu_)
    std::unordered_set<std::string> pack_stale_;                       // pack_ hashes translated again since open() (loose_mu_)
    std::atomic<uint64_t> from_archive_{0};

    std::mutex pre_mu_;
    std::condition_variable pre_cv_;                                        // a worker finished a read / an entry was taken / stop
    std::unordered_set<std::string> pre_inflight_;                          // hashes a worker is reading right now (pre_mu_)
    size_t pre_bytes_ = 0;                                                  // words held in pre_ (pre_mu_)
    size_t pre_budget_ = 0;                                                 // workers pause above this
    std::mutex order_io_mu_;                                                // serialises appends to the order file
    std::unordered_map<std::string, std::unique_ptr<Preloaded>> pre_;     // prepared, not yet taken
    std::vector<std::string> pre_list_;                                     // the order file of the last run
    size_t pre_next_ = 0;                                                   // next pre_list_ entry for a worker (pre_mu_)
    bool pre_stop_ = false;
    std::vector<BigThread> pre_threads_;
    std::string order_path_;
    std::unordered_set<std::string> order_known_;                           // in the order file (lock_)
    std::string order_pending_;                                             // new lines not yet appended (lock_)

    mutable std::mutex lock_;
    std::string dir_;
    bool open_ = false;
    void* rows_file_ = nullptr;                                             // HANDLE of results.tsv (100 MB: its rows stay on disk); set in open(), then read-only
    size_t rows_end_ = 0;                                                   // bytes of it that lines_ knows
    int resources_col_ = -1;                                                // column index of "resources"
    int stage_col_ = -1;                                                    // column index of "stage" (-1: not there)
    struct RowPlace {
        size_t offset = 0, length = 0;                                      // in the file; length 0: no row
    };
    std::unordered_map<std::string, RowPlace> lines_;                      // by hash
    // One row, or its resources column, read from the file; any thread, no lock. False without a row, or (logged) when the read fails.
    bool read_row(const std::string& hash, RowPlace at, std::string& row);
    bool read_record(const std::string& hash, RowPlace at, std::string& record);
    void close_rows();
    std::unordered_map<std::string, std::unique_ptr<TranslatedShader>> by_hash_; // null: no usable .spv (logged once)
    std::unordered_set<uintptr_t> bad_controls_;                           // malformed control pointers (logged once)
    std::unordered_map<std::string, std::unique_ptr<TranslatedShader>> stubs_;   // load_stub (see there); null: no usable .spv
    size_t loaded_ = 0, missing_ = 0;

    // The words read last (words(), load), newest at the back: the module and its variants of one pipeline ask for the same shader
    // several times in a row. At most kRecentBytes, and none once nobody asked for kRecentIdleMs; an entry still in use elsewhere stays alive
    // through its shared_ptr.
    static constexpr size_t kRecentBytes = 32u << 20;
    static constexpr uint64_t kRecentIdleMs = 30'000;
    uint64_t recent_at_ = 0;                                                // now_ms() of the last use (recent_mu_)
    std::mutex recent_mu_;
    std::vector<std::pair<const TranslatedShader*, SpirvWords>> recent_;         // recent_mu_
    size_t recent_bytes_ = 0;                                               // recent_mu_
    std::unordered_set<std::string> unreadable_;                            // words() failures, logged once (recent_mu_)
};

// The words of any TranslatedShader: its own when it keeps them (SpirvFrom::Memory), else shader_cache().words(s). Null if they cannot be read.
SpirvWords shader_words(const TranslatedShader* s);

// The process-wide cache. Opens itself on first use from config [nvn] shader_cache (environment NXRT_NVN_SHADER_CACHE);
// if that is empty, the first of ./shader_cache/spirv and <executable folder>/shader_cache/spirv that has a
// results.tsv. A failed open is logged once and every find returns null.
ShaderCache& shader_cache();

}  // namespace nxrt::nvn::be
