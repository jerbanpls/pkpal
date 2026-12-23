// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Shared atomic counters made per lane (spirv_ballot_per_lane, declared in nvn_spirv_patch.h).
#include "nvn_spirv_patch.h"

#include "nvn_spirv_graph.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace nxrt::nvn::be::gpu {
namespace {

using namespace spv;

enum : uint32_t {   // what nvn_spirv_graph.h has no name for
    OpSpecConstantOp = 52, OpFunctionParameter = 55, OpIMul = 132, OpShiftRightArithmetic = 195, OpAtomicIIncrement = 232,
    OpAtomicIAdd = 234, OpAtomicISub = 235, OpBallot = 339, OpShuffle = 345, StorageInput = 1, StoragePrivate = 6, DecorationBuiltIn = 11,
    BuiltInLane = 41, BuiltInLtMask = 4420, GlslFindSMsb = 74, GlslFindUMsb = 75,
};

// Finds the counters one leader lane bumps for its whole subgroup, and rewrites them. Every value made from a ballot is known by what
// it can be (a set of Kinds), spread forward from the ballots until nothing changes. Then each use is looked at once: a use that is no
// part of the counting trick makes the counter unsafe. Ballots whose values meet belong to one counter (a union-find over the ballots).
class BallotCounters {
public:
    BallotCounters(const std::vector<uint32_t>& in, const std::vector<Inst>& insts)
        : in_(in), insts_(insts), tags_(in[3]), vars_(in[3]), altered_(in[3]), constants_(in[3]) {}

    // The declarations, the ballots, the variables and the functions. False: no ballot of all lanes, or the rewrite lacks what it needs.
    bool collect() {
        size_t k = 0;
        for (; k < insts_.size() && insts_[k].op != OpFunction; ++k) declaration(insts_[k]);
        first_function_ = k;
        for (; k < insts_.size(); ++k) {
            const Inst& n = insts_[k];
            const uint32_t id = word(n, 2);
            if (n.op == OpFunction) {
                functions_.push_back({id, {}, false});
            } else if (n.op == OpFunctionParameter) {
                functions_.back().parameters.push_back(id);
            } else if (n.op == OpVariable) {
                variable(n);
            } else if (n.op == OpBallot && word(n, 4) && word(n, 4) == true_ && id < tags_.size()) {
                const auto b = static_cast<uint32_t>(ballots_.size());
                tags_[id] = {Ballot, b};
                ballots_.push_back({k, b});
            } else if (n.op == OpStore) {
                if (word(n, 1) < vars_.size()) {
                    Variable& v = vars_[word(n, 1)];
                    v.stores = static_cast<uint8_t>(std::min(v.stores + 1, 2));
                    altered_[word(n, 1)] = 1;
                }
            } else if (n.op != OpLoad) {
                if (n.op == OpShuffle) functions_.back().shuffles = true;
                const bool call = n.op == OpFunctionCall;   // what a call does to a variable depends on the function: call()
                each_value(n, [&](uint32_t used) {
                    if (used >= altered_.size()) return;
                    altered_[used] = 1;
                    if (vars_[used].local && !call) tags_[used].kinds |= Other;
                });
            }
        }
        return !ballots_.empty() && u32_ && lane_var_;
    }

    void analyse(BallotRewrite& stats) {
        if (!spread())
            for (Group& b : ballots_) b.misused = true;
        doubtful_ = false;       // so far seen with half of the values
        hand_outs_.clear();
        std::vector<Add> adds;   // of the function at hand
        for (size_t k = first_function_, function = k; k < insts_.size(); ++k) {
            const Inst& n = insts_[k];
            Tag made;
            if (!use(n, made)) each_value(n, [&](uint32_t id) { misuse(tag(id)); });
            if (n.op == OpFunction) function = k;
            else if (n.op == OpAtomicIAdd && made.kinds == Added) adds.push_back({k, made.ballot});
            else if (n.op == OpFunctionEnd && !adds.empty()) {
                check_arms(function, k, adds);
                adds.clear();
            }
        }
        for (const auto& [count, leader] : hand_outs_) doubtful_ |= ballots_[count].guard != leader;   // of another counter's atomic
        for (uint32_t b = 0; b < ballots_.size(); ++b) {
            Group& r = ballots_[root(b)];
            r.leader |= ballots_[b].leader;
            r.masked |= ballots_[b].masked;
            r.added |= ballots_[b].added;
            r.misused |= ballots_[b].misused;
        }
        for (uint32_t b = 0; b < ballots_.size(); ++b) {
            if (root(b) != b || !counter(b)) continue;
            ++stats.groups;
            if (!ballots_[b].leader || !ballots_[b].added || ballots_[b].misused) ++stats.groups_left;
        }
        if (doubtful_ && !stats.groups_left) stats.groups_left = stats.groups;
    }

    // Every ballot of a counter becomes (1 << lane index, 0, 0, 0). The number of ballots changed; 0 when one has another type.
    int rewrite(std::vector<uint32_t>& out) const {
        std::vector<size_t> targets;
        for (uint32_t b = 0; b < ballots_.size(); ++b) {
            if (!counter(root(b))) continue;
            if (!u32x4_ || word(insts_[ballots_[b].at], 1) != u32x4_) return 0;
            targets.push_back(ballots_[b].at);
        }
        uint32_t bound = in_[3], zero = zero_, one = one_;
        std::vector<uint32_t> made;
        made.reserve(in_.size() + 8 + targets.size() * 12);
        const auto copy = [&](size_t from, size_t to) { made.insert(made.end(), in_.begin() + static_cast<std::ptrdiff_t>(from), in_.begin() + static_cast<std::ptrdiff_t>(to)); };
        size_t done = insts_[first_function_].at;
        copy(0, done);
        for (const auto& [id, value] : {std::pair{&zero, 0u}, std::pair{&one, 1u}}) {
            if (*id) continue;
            *id = bound++;
            made.insert(made.end(), {head(OpConstant, 4), u32_, *id, value});
        }
        for (const size_t k : targets) {
            const Inst& n = insts_[k];
            copy(done, n.at);
            done = n.at + n.len;
            const uint32_t lane = bound++, bit = bound++;
            made.insert(made.end(), {head(OpLoad, 4), u32_, lane, lane_var_});
            made.insert(made.end(), {head(OpShiftLeftLogical, 5), u32_, bit, one, lane});
            made.insert(made.end(), {head(OpCompositeConstruct, 7), u32x4_, word(n, 2), bit, zero, zero, zero});
        }
        copy(done, in_.size());
        made[3] = bound;
        out = std::move(made);
        return static_cast<int>(targets.size());
    }

private:
    // What a value can be. A variable is all that is stored to it, whatever the order.
    enum Kind : uint16_t {
        Other = 1,           // anything else, or values of several ballots
        Lane = 2,            // the lane index
        LtMask = 4,          // SubgroupLtMask
        LtWord = 8,          // its word 0
        Test = 16,           // leader == lane index
        Handed = 32,         // the handed-out result, also with the rank added: the lane's own slot
        Slot = 64,           // that with something else added
        Ballot = 128,
        Word = 256,          // the ballot's word 0
        Leader = 512,        // its highest lane
        Count = 1024,        // its lanes, perhaps times an item size
        Added = 2048,        // what the atomic returned
        Below = 4096,        // the lanes below this one, as bits
        Rank = 8192,         // their number, perhaps scaled
        Strange = 16384,     // made from a ballot in another way
        Restricted = Ballot | Word | Leader | Count | Added | Below | Rank,   // to be used only as use() says; the others are free
    };
    struct Tag {
        uint16_t kinds = 0;
        uint32_t ballot = 0;     // the ballot it comes from, for Test to Rank
    };
    struct Variable {
        bool local = false;      // of Function or Private storage
        uint8_t stores = 0;      // an initializer counts; 2: more than one
    };
    struct Function {
        uint32_t id;
        std::vector<uint32_t> parameters;
        bool shuffles = false;
    };
    struct Group {               // one ballot; the root of a group speaks for all of it in the end
        size_t at;               // its instruction
        uint32_t parent;
        uint32_t guard = None;   // the leader's ballot in the test around the adds of this one's count
        bool leader = false, masked = false, added = false, misused = false;
    };
    struct Add {
        size_t at;
        uint32_t ballot;
    };
    struct Selection {           // a branch on a leader test
        uint32_t ballot;
        int branch, taken, merge;   // blocks
    };
    static constexpr uint32_t None = ~0u;
    static constexpr int MaxPasses = 64;   // the shaders seen need 2 or 3

    uint32_t word(const Inst& n, size_t k) const { return k < n.len ? in_[n.at + k] : 0; }
    Tag tag(uint32_t id) const { return id < tags_.size() ? tags_[id] : Tag{}; }
    bool constant(uint32_t id) const { return id < constants_.size() && constants_[id] != 0; }
    bool counter(uint32_t root) const { return ballots_[root].leader || ballots_[root].masked || ballots_[root].added; }

    uint32_t root(uint32_t b) const {
        while (ballots_[b].parent != b) b = ballots_[b].parent;
        return b;
    }
    void join(uint32_t a, uint32_t b) {
        a = root(a);
        b = root(b);
        ballots_[std::max(a, b)].parent = std::min(a, b);
    }
    void misuse(Tag t) {
        if (t.kinds & Restricted) ballots_[t.ballot].misused = true;
    }

    void declaration(const Inst& n) {
        const bool is_constant = n.op >= OpConstantTrue && n.op <= OpSpecConstantOp;
        const uint32_t id = word(n, is_constant ? 2 : 1);
        if (id >= tags_.size()) return;
        if (n.op == OpDecorate && word(n, 2) == DecorationBuiltIn && n.len == 4) {
            if (word(n, 3) == BuiltInLane) tags_[id].kinds = Lane;
            if (word(n, 3) == BuiltInLtMask) tags_[id].kinds = LtMask;
        } else if (n.op == OpExtInstImport) {
            if (n.len >= 6 && std::strncmp(reinterpret_cast<const char*>(&in_[n.at + 2]), "GLSL.std.450", (n.len - 2) * 4) == 0) glsl_ = id;
        } else if (n.op == OpTypeInt && word(n, 2) == 32 && word(n, 3) == 0) {
            u32_ = id;
        } else if (n.op == OpTypeVector && u32_ && word(n, 2) == u32_ && word(n, 3) == 4) {
            u32x4_ = id;
        } else if (n.op == OpTypePointer && u32_ && word(n, 2) == StorageInput && word(n, 3) == u32_) {
            lane_ptr_ = id;
        } else if (n.op == OpVariable) {
            variable(n);
        } else if (is_constant) {
            constants_[id] = 1;
            if (n.op == OpConstantTrue) true_ = id;
            if (n.op != OpConstant || n.len != 4) return;
            if (word(n, 3) == 0) constants_[id] = Zero;
            if (word(n, 1) == u32_ && word(n, 3) == 0) zero_ = id;
            if (word(n, 1) == u32_ && word(n, 3) == 1) one_ = id;
        }
    }
    void variable(const Inst& n) {
        const uint32_t id = word(n, 2), storage = word(n, 3);
        if (id >= vars_.size()) return;
        if (tags_[id].kinds == Lane && lane_ptr_ && word(n, 1) == lane_ptr_) lane_var_ = id;
        if (storage != StorageFunction && storage != StoragePrivate) return;
        vars_[id] = {true, static_cast<uint8_t>(n.len > 4 ? 1 : 0)};
        if (n.len > 4) tags_[id].kinds = Other;
    }

    // f(id) for each word of a function-body instruction that may name a value.
    template <class F>
    void each_value(const Inst& n, F f) const {
        if (n.op == OpFunction || n.op == OpVariable) return;   // literals and constants only
        for (uint32_t k = 1; k < n.len; ++k)
            if (is_id(n.op, n.len, k)) f(word(n, k));
    }

    // Values take their kinds until nothing changes. More than one pass only where a load stands before the store it reads (loops).
    bool spread() {
        for (int pass = 0; pass < MaxPasses; ++pass) {
            grew_ = false;
            for (size_t k = first_function_; k < insts_.size(); ++k) {
                const Inst& n = insts_[k];
                Tag made;
                if (!use(n, made) && !made.kinds && has_result(n.op))
                    each_value(n, [&](uint32_t id) { if (tag(id).kinds & (Restricted | Strange)) made.kinds = Strange; });
                if (made.kinds) give(word(n, 2), made);
            }
            if (!grew_) return true;
        }
        return false;
    }
    void give(uint32_t id, Tag t) {
        if (id >= tags_.size()) return;
        Tag& has = tags_[id];
        constexpr uint16_t of_ballot = Restricted | Test | Handed | Slot;
        if (!(has.kinds & of_ballot)) {
            has.ballot = t.ballot;
        } else if ((t.kinds & of_ballot) && has.ballot != t.ballot) {
            join(has.ballot, t.ballot);
            t.kinds |= Other;
        }
        grew_ |= (t.kinds & ~has.kinds) != 0;
        has.kinds |= t.kinds;
    }

    // What `n` makes from the values it reads. True when every restricted value among them is used as the counting trick does. A value that
    // can be more than one thing passes through copies and variables, but only the hand-out may take it.
    bool use(const Inst& n, Tag& made) {
        Tag a = tag(word(n, 3)), b = tag(word(n, 4));
        const auto make = [&](Kind k) { made = {k, a.ballot}; return true; };
        switch (n.op) {
            case OpBallot:   // reads constants only; its own result is known from collect()
                return true;
            case OpLoad: case OpCopyObject: case OpBitcast: case OpCopyLogical:
                made = a;
                return true;
            case OpStore:
                return store(word(n, 1), tag(word(n, 2)));
            case OpAccessChain: case OpInBoundsAccessChain:
                return a.kinds == LtMask && n.len == 5 && word(n, 4) < constants_.size() && constants_[word(n, 4)] == Zero && make(LtWord);
            case OpCompositeExtract:
                if (n.len != 5 || word(n, 4) != 0) return false;
                if (a.kinds == LtMask) return make(LtWord);
                return a.kinds == Ballot && make(Word);
            case OpExtInst: {
                const uint32_t f = word(n, 4);
                a = tag(word(n, 5));
                if (!glsl_ || word(n, 3) != glsl_ || (f != GlslFindUMsb && f != GlslFindSMsb) || a.kinds != Word) return false;
                ballots_[a.ballot].leader = true;
                make(Leader);
                return f == GlslFindUMsb;   // FindSMsb finds bit 30, not 31, for lane 31 alone: that lane would lead nothing
            }
            case OpBitCount:
                if (a.kinds == Word) return make(Count);
                return a.kinds == Below && make(Rank);
            case OpIMul: case OpShiftLeftLogical: {
                size_t by = 4;
                if (n.op == OpIMul && !(a.kinds & (Count | Rank))) {
                    std::swap(a, b);
                    by = 3;
                }
                if (a.kinds != Count && a.kinds != Rank) return false;
                return constant(word(n, by)) && make(static_cast<Kind>(a.kinds));
            }
            case OpShiftRightLogical: case OpShiftRightArithmetic:
                return (a.kinds == Rank || a.kinds == Below) && constant(word(n, 4)) && make(static_cast<Kind>(a.kinds));
            case OpBitwiseAnd:
                if (b.kinds == Word) std::swap(a, b);
                if (a.kinds == Word) {
                    if (b.kinds != LtWord) return false;
                    ballots_[a.ballot].masked = true;
                    return make(Below);
                }
                return with_constant(n, a, b, made);
            case OpIAdd:
                if (b.kinds & (Handed | Slot)) std::swap(a, b);
                if ((a.kinds == Handed || a.kinds == Rank) && b.kinds == Rank) {
                    join(a.ballot, b.ballot);
                    return make(static_cast<Kind>(a.kinds));   // the lane's own slot, or two parts of the rank
                }
                if (a.kinds & (Handed | Slot)) {
                    doubtful_ |= (b.kinds & Strange) != 0;   // a rank by another recipe?
                    return !((a.kinds | b.kinds) & Restricted) && make(Slot);
                }
                return with_constant(n, a, b, made);
            case OpIEqual:
                if (b.kinds == Leader) std::swap(a, b);
                return a.kinds == Leader && b.kinds == Lane && make(Test);
            case OpAtomicIAdd: {
                const Tag value = tag(word(n, 6));
                if (value.kinds != Count) return false;
                ballots_[value.ballot].added = true;
                made = {Added, value.ballot};
                return !((a.kinds | b.kinds | tag(word(n, 5)).kinds) & Restricted);
            }
            case OpFunctionCall:
                return call(n, made);
            default:
                return false;
        }
    }

    // The rank (or its bits) and a constant, either way round.
    bool with_constant(const Inst& n, Tag a, Tag b, Tag& made) const {
        const bool fixed = constant(word(n, 3)) || constant(word(n, 4));
        const Tag value = a.kinds ? a : b;
        if (!fixed || (value.kinds != Rank && (value.kinds != Below || n.op != OpBitwiseAnd))) return false;
        made = value;
        return true;
    }

    bool store(uint32_t to, Tag value) {
        if (to >= vars_.size() || !vars_[to].local) return doubt(value);
        // A rank next to other values is not followed: such a variable holds whatever the shader made of its slot.
        if (!value.kinds) value = {Other, 0};
        else if ((value.kinds & (Rank | Below)) && vars_[to].stores > 1) value = {Strange, 0};
        give(to, value);
        return true;
    }

    // Is `t` only perhaps a restricted value, by a variable with several stores? The translator keeps the game's registers in such
    // variables, and the last store may well be another value. That does not speak against this counter, but without better knowledge
    // the module is not changed.
    bool doubt(Tag t) {
        if (!(t.kinds & Restricted) || !(t.kinds & Other)) return false;
        doubtful_ = true;
        return true;
    }

    // The hand-out: a function of the module that shuffles gets the atomic's result and the leader, and gives every lane the leader's
    // result. The lanes that did not add may pass anything, so that argument may hold more than the result. The translator passes pointers
    // to variables; what the function may write there is no longer known.
    bool call(const Inst& n, Tag& made) {
        const auto known = std::find_if(functions_.begin(), functions_.end(), [&](const Function& g) { return g.id == word(n, 3) && g.shuffles; });
        const Function* const f = known == functions_.end() ? nullptr : &*known;
        Tag leader;
        std::vector<uint32_t> others;     // ballots of the other arguments
        uint32_t added = None;
        bool fits = true;
        for (size_t k = 4; k < n.len; ++k) {
            const uint32_t id = word(n, k);
            if (id < vars_.size() && vars_[id].local) {
                const uint32_t parameter = f && k - 4 < f->parameters.size() ? f->parameters[k - 4] : 0;
                if (!parameter || parameter >= altered_.size() || altered_[parameter]) give(id, {Other, 0});
            }
            const Tag t = tag(id);
            if (!(t.kinds & Restricted)) continue;
            if (t.kinds == Leader && !leader.kinds) {
                leader = t;
                continue;
            }
            others.push_back(t.ballot);
            if ((t.kinds & Added) && !(t.kinds & Restricted & ~(Added | Count))) added = t.ballot;
            else fits &= doubt(t);
        }
        if (!f || !leader.kinds) return false;
        for (const uint32_t b : others) join(leader.ballot, b);
        if (added != None) hand_outs_.push_back({added, leader.ballot});
        else doubtful_ = true;            // the leader hands out something else
        made = {Handed, leader.ballot};
        return fits;
    }

    // The function [first, last]: each add must stand in the taken side of a selection on its own counter's leader test. A count taken
    // before the test meets that leader here. One taken inside the arm sees the leader alone, so it is 1 already, and every lane adding 1
    // would change the total: only the hand-out shows that leader and count belong together.
    void check_arms(size_t first, size_t last, const std::vector<Add>& adds) {
        Graph graph;
        const bool known = graph.build(in_, insts_, first, last);
        const auto block_at = [&](size_t k) {
            const auto next = std::upper_bound(graph.blocks.begin(), graph.blocks.end(), k, [](size_t at, const Graph::Block& b) { return at < b.beg; });
            return k > last || next == graph.blocks.begin() ? -1 : static_cast<int>(next - graph.blocks.begin()) - 1;
        };
        std::vector<Selection> selections;
        for (int b = 0; known && b < static_cast<int>(graph.blocks.size()); ++b) {
            const Inst& branch = insts_[graph.blocks[static_cast<size_t>(b)].end - 1];
            const Inst& merge = insts_[graph.blocks[static_cast<size_t>(b)].end - 2];
            if (branch.op != OpBranchConditional || merge.op != OpSelectionMerge || tag(word(branch, 1)).kinds != Test) continue;
            const auto labelled = [&](uint32_t label) { return label < graph.block_of.size() ? graph.block_of[label] : -1; };
            const int taken = labelled(word(branch, 2)), meet = labelled(word(merge, 1));
            if (taken < 0 || meet < 0 || taken == meet || word(branch, 2) == word(branch, 3) || graph.blocks[static_cast<size_t>(taken)].preds.size() != 1) continue;
            selections.push_back({tag(word(branch, 1)).ballot, b, taken, meet});
        }
        // Any other sum in the arm grows once for the group as translated, and would grow once for every lane.
        for (const Selection& s : selections)
            for (size_t b = 0; b < graph.blocks.size(); ++b) {
                if (!graph.dominates(s.taken, static_cast<int>(b)) || graph.dominates(s.merge, static_cast<int>(b))) continue;
                for (size_t k = graph.blocks[b].beg; k < graph.blocks[b].end; ++k)
                    doubtful_ |= insts_[k].op >= OpAtomicIIncrement && insts_[k].op <= OpAtomicISub &&
                                 std::none_of(adds.begin(), adds.end(), [&](const Add& add) { return add.at == k; });
            }
        for (const Add& add : adds) {
            const int block = block_at(add.at), counted = block_at(ballots_[add.ballot].at);
            const Selection* guard = nullptr;   // its own if there is one, else the innermost
            for (const Selection& s : selections) {
                if (!graph.dominates(s.taken, block) || graph.dominates(s.merge, block)) continue;
                const bool own = root(s.ballot) == root(add.ballot), had = guard && root(guard->ballot) == root(add.ballot);
                if (!guard || own > had || (own == had && graph.dominates(guard->taken, s.taken))) guard = &s;
            }
            if (guard && graph.dominates(counted, guard->branch)) join(add.ballot, guard->ballot);
            else if (!guard || !graph.dominates(guard->taken, counted) || root(guard->ballot) != root(add.ballot)) ballots_[add.ballot].misused = true;
            if (!guard) continue;
            uint32_t& leader = ballots_[add.ballot].guard;
            doubtful_ |= leader != None && leader != guard->ballot;
            leader = guard->ballot;
        }
    }

    static constexpr uint8_t Zero = 2;    // in constants_: the constant 0

    const std::vector<uint32_t>& in_;
    const std::vector<Inst>& insts_;
    // By id:
    std::vector<Tag> tags_;
    std::vector<Variable> vars_;
    std::vector<uint8_t> altered_;        // used in another way than a load: for a pointer, it may be written through
    std::vector<uint8_t> constants_;
    std::vector<Function> functions_;
    std::vector<Group> ballots_;
    std::vector<std::pair<uint32_t, uint32_t>> hand_outs_;   // the ballots of the count and of the leader
    size_t first_function_ = 0;
    uint32_t u32_ = 0, u32x4_ = 0, lane_ptr_ = 0, lane_var_ = 0, glsl_ = 0, true_ = 0, zero_ = 0, one_ = 0;
    bool grew_ = false;
    bool doubtful_ = false;               // the module is left alone, though no counter is known to be unsafe
};

}  // namespace

bool spirv_ballot_per_lane(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, BallotRewrite* stats) {
    BallotRewrite found;
    if (stats) *stats = found;
    std::vector<Inst> insts;
    if (!decode(in, insts) || !in[3] || in[3] > MaxBound) return false;
    if (std::none_of(insts.begin(), insts.end(), [](const Inst& n) { return n.op == OpBallot; })) return false;   // most modules end here
    BallotCounters counters(in, insts);
    if (!counters.collect()) return false;
    counters.analyse(found);
    if (found.groups && !found.groups_left) found.ballots = counters.rewrite(out);
    if (stats) *stats = found;
    return found.ballots > 0;
}

}  // namespace nxrt::nvn::be::gpu
