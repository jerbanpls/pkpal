// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <atomic>
#include <cstring>
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "nxrt/gauge.h"
#include "nxrt/hipc.h"
#include "nxrt/ipc.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"

namespace nxrt::ipc {

// What every request counts, per service name, accumulated over sessions. The entries are never freed (objects keep pointers).
struct ServiceCounters {
    std::atomic<uint64_t> requests{0};
    std::atomic<bool> stub{false};

    static std::atomic<ServiceCounters*>& of(Service& s) { return s.counters_; }
};

namespace {

constexpr char kTag[] = "ipc";
constexpr uint32_t kRequestMagic = 0x49434653;   // "SFCI"
constexpr uint32_t kReplyMagic = 0x4F434653;     // "SFCO"
constexpr uint32_t kNoSuchObject = kernel::kSessionClosed;
constexpr uint32_t kPointerBufferSize = 0x8000;  // the SDK picks X/C or A/B descriptors by it: do not change
constexpr uint64_t kMaxMessageBytes = 0x1000;
constexpr size_t kPortNameBytes = 12;
constexpr uint16_t kTipcClose = 15;
constexpr size_t kMaxHandles = 15;               // of each kind: 4-bit counts
constexpr size_t kMaxRawWords = 0x3FF;           // 10-bit count

struct CmifHeader {              // request: command and token; reply: result and interface id
    uint32_t magic;
    uint16_t version, zero;
    uint32_t value;
    uint32_t token;
};
struct DomainRequestHeader {
    uint8_t kind, object_count;
    uint16_t raw_size;
    uint32_t object, zero, token;
};
struct DomainReplyHeader {
    uint32_t object_count, zero[3];
};
static_assert(sizeof(CmifHeader) == 0x10 && sizeof(DomainRequestHeader) == 0x10 && sizeof(DomainReplyHeader) == 0x10);

struct NameCounters : ServiceCounters {
    std::map<uint32_t, uint64_t> unhandled;   // under State::counters_mu
};

// What a client reaches a domain's objects by: their numbers. Shared by a session and its clones; all under State::session_mu.
struct Domain {
    std::unordered_map<uint32_t, std::shared_ptr<Service>> objects;
    uint32_t next_object = 1;                 // the first is the service the session had before
};

struct Session final : kernel::KernelObject {
    static constexpr kernel::ObjectKind kKind = kernel::ObjectKind::Session;
    Session(std::shared_ptr<Service> s, std::shared_ptr<Domain> d) : KernelObject(kKind), service(std::move(s)), domain(std::move(d)) {}

    const std::shared_ptr<Service> service;   // its end does the closing: see Attachment
    std::shared_ptr<Domain> domain;           // null until the session becomes one; under State::session_mu
};

struct Attached {
    std::weak_ptr<Service> ref;
    uint32_t owners = 0;         // Attachment objects alive; above 1 only while an old one is on its way out
};

// Never destroyed: sessions left in the handle table are dropped during process exit, and guest threads may still be sending then.
// No two of the locks are ever held together, and none while a handler, a maker, on_unused or a destructor of a service runs.
struct State {
    std::mutex registry_mu;
    std::map<std::string, ServiceMaker> makers;
    std::set<std::string> stub_names;         // names already reported as having no maker

    std::mutex attached_mu;
    std::unordered_map<Service*, Attached> attached;

    std::mutex session_mu;                    // Session::domain, and what is in every Domain

    std::mutex counters_mu;
    std::map<std::string, NameCounters> counters;

    GaugeCounter domain_objects{"ipc.domain_objects"};
    GaugeCounter pending{"ipc.requests_pending"};
};

State& state() {
    static State* s = new State;
    return *s;
}

// ---- the life of an object ---------------------------------------------------------------------------------------------------
// Sessions and domain tables do not hold a service directly but through one shared Attachment per object: the pointer they keep has the
// Attachment's use count. When the last of them goes (or the last request still running on it), the Attachment ends and closes the service.
struct Attachment {
    std::shared_ptr<Service> service;

    explicit Attachment(std::shared_ptr<Service> s) : service(std::move(s)) {}
    Attachment(const Attachment&) = delete;
    Attachment& operator=(const Attachment&) = delete;
    ~Attachment() {
        State& st = state();
        bool sole;
        {
            std::lock_guard lk(st.attached_mu);
            const auto it = st.attached.find(service.get());
            if (--it->second.owners) {        // attached anew meanwhile: the newer Attachment closes it (and keeps it alive here)
                service.reset();
                return;
            }
            st.attached.erase(it);
            sole = service.use_count() == 1;  // otherwise another service or a worker still uses the object
        }
        if (!sole) return;
        std::atomic_thread_fence(std::memory_order_acquire);   // use_count() is a relaxed read: see what the last other user wrote
        service->on_unused();
    }
};

std::shared_ptr<Service> attach(std::shared_ptr<Service> svc) {
    State& st = state();
    std::lock_guard lk(st.attached_mu);
    Attached& a = st.attached[svc.get()];
    if (auto ref = a.ref.lock()) return ref;
    Service* const raw = svc.get();
    auto holder = std::make_shared<Attachment>(std::move(svc));
    a.owners++;
    std::shared_ptr<Service> ref(std::move(holder), raw);
    a.ref = ref;
    return ref;
}

// ---- sessions and domains ----------------------------------------------------------------------------------------------------
// A handle to a new session on an attached object; 0 when the handle table is full.
uint32_t add_session(std::shared_ptr<Service> ref, std::shared_ptr<Domain> dom = nullptr) {
    return kernel::add_handle(std::make_shared<Session>(std::move(ref), std::move(dom)));
}

std::shared_ptr<Domain> new_domain() {
    return {new Domain, [](Domain* d) {
                state().domain_objects.sub(static_cast<int64_t>(d->objects.size()));
                delete d;
            }};
}

// The session's domain or null. A session never leaves its domain, so the pointer is good as long as the session is.
Domain* domain_of(const Session& s) {
    std::lock_guard lk(state().session_mu);
    return s.domain.get();
}

uint32_t domain_add_locked(Domain& d, std::shared_ptr<Service> ref) {
    const uint32_t id = d.next_object++;
    d.objects.emplace(id, std::move(ref));
    ++state().domain_objects;
    return id;
}

uint32_t domain_add(Domain& d, std::shared_ptr<Service> ref) {
    std::lock_guard lk(state().session_mu);
    return domain_add_locked(d, std::move(ref));
}

std::shared_ptr<Service> domain_find_locked(const Domain& d, uint32_t id) {
    const auto it = d.objects.find(id);
    return it == d.objects.end() ? nullptr : it->second;
}

std::shared_ptr<Service> domain_find(const Domain& d, uint32_t id) {
    std::lock_guard lk(state().session_mu);
    return domain_find_locked(d, id);
}

void domain_remove(Domain& d, uint32_t id) {
    decltype(d.objects)::node_type gone;      // destroyed after the lock: it may be the object's last reference
    std::lock_guard lk(state().session_mu);
    gone = d.objects.extract(id);
    if (gone) --state().domain_objects;
}

void make_domain(Session& s) {
    std::lock_guard lk(state().session_mu);
    if (s.domain) return;
    s.domain = new_domain();
    domain_add_locked(*s.domain, s.service);
}

// ---- counters ----------------------------------------------------------------------------------------------------------------
NameCounters& counters_of(Service& s) {
    if (ServiceCounters* c = ServiceCounters::of(s).load(std::memory_order_acquire)) return static_cast<NameCounters&>(*c);
    State& st = state();
    std::lock_guard lk(st.counters_mu);
    NameCounters& c = st.counters[s.name()];
    if (s.is_stand_in()) c.stub.store(true, std::memory_order_relaxed);
    ServiceCounters::of(s).store(&c, std::memory_order_release);
    return c;
}

}  // namespace

namespace detail {
uint32_t unanswered_result();   // stub.cpp

uint64_t note_unhandled(Service& s, uint32_t cmd) {
    NameCounters& c = counters_of(s);
    std::lock_guard lk(state().counters_mu);
    return ++c.unhandled[cmd];
}

}  // namespace detail

std::string request_summary() {
    State& st = state();
    std::lock_guard lk(st.counters_mu);
    if (st.counters.empty()) return "ipc: no service was asked\n";
    std::string text;
    for (const auto& [name, c] : st.counters) {
        uint64_t unknown = 0;
        for (const auto& [cmd, count] : c.unhandled) unknown += count;
        text += "ipc: " + name + ": " + std::to_string(c.requests.load(std::memory_order_relaxed)) + " requests, " +
                std::to_string(unknown) + " unknown commands" + (c.stub.load(std::memory_order_relaxed) ? " (stub)\n" : "\n");
    }
    return text;
}

// ---- registry ----------------------------------------------------------------------------------------------------------------
void offer_service(const std::string& name, ServiceMaker f) {
    State& st = state();
    std::lock_guard lk(st.registry_mu);
    st.makers[name].swap(f);                  // the replaced maker is destroyed by the caller, after the lock
}

std::shared_ptr<Service> service_by_name(const std::string& name) {
    State& st = state();
    ServiceMaker maker;
    {
        std::lock_guard lk(st.registry_mu);
        if (const auto it = st.makers.find(name); it != st.makers.end()) maker = it->second;
    }
    if (!maker && name == "sm:") maker = make_service_manager;
    if (maker) {
        if (auto s = maker()) return s;
    }
    bool first;
    {
        std::lock_guard lk(st.registry_mu);
        first = st.stub_names.insert(name).second;
    }
    if (first) NXLOG_W(kTag, "service \"%s\" is not implemented: a stub answers for it", name.c_str());
    return std::make_shared<StandInService>(name);
}

// ---- requests and services: the parts of nxrt/ipc.h that are not in the header ------------------------------------------------
namespace {
// The n-th of the first list when it has an address, else the n-th of the second; empty beyond its end.
GuestBuffer either(size_t n, const auto& first, const auto& second) {
    if (n < first.size() && first[n].addr) return {first[n].addr, first[n].size};
    if (n < second.size()) return {second[n].addr, second[n].size};
    return {};
}
}  // namespace

GuestBuffer Incoming::input(size_t n) const { return message ? either(n, message->send, message->ptrs) : GuestBuffer{}; }
GuestBuffer Incoming::output(size_t n) const { return message ? either(n, message->recv, message->recv_list) : GuestBuffer{}; }

void Service::on(uint32_t number, const char*, CommandFn run) {
    const auto at = std::ranges::lower_bound(commands_, number, {}, &Command::number);
    if (at != commands_.end() && at->number == number) at->run = std::move(run);
    else commands_.insert(at, {number, std::move(run)});
}

uint32_t Service::respond(Incoming& req, Outgoing& rsp) {
    const auto it = std::ranges::lower_bound(commands_, req.number, {}, &Command::number);
    if (it != commands_.end() && it->number == req.number) return it->run(req, rsp);
    const uint32_t answer = detail::unanswered_result();
    if (detail::note_unhandled(*this, req.number) == 1)
        NXLOG_W(kTag, "%s cmd %u is not implemented (%zu argument bytes) -> 0x%x", name().c_str(), req.number, req.args.size(), answer);
    return answer;
}

// ---- sessions ----------------------------------------------------------------------------------------------------------------
uint32_t new_session_handle(std::shared_ptr<Service> svc) {
    return svc ? add_session(attach(std::move(svc))) : 0;
}

uint32_t connect_to_port(const char* name, uint32_t* out_handle) {
    if (!name || !*name || !out_handle) return kernel::kInvalidAddress;
    const uint32_t h = new_session_handle(service_by_name(std::string(name, strnlen(name, kPortNameBytes))));
    if (!h) return kernel::kOutOfResource;
    *out_handle = h;
    return kernel::kOk;
}

namespace {

// ---- replies -----------------------------------------------------------------------------------------------------------------
enum class Form { Plain, Domain, Short };

// Where the parts of a reply stand, in bytes from its start. A reply has no descriptors, only [2 header words][special word, handles][raw
// data]; except in the short form the raw data has 0x10 bytes of padding, split so that the payload starts on a 0x10 boundary.
struct ReplyLayout {
    size_t raw, payload, data, ids, end;

    ReplyLayout(Form form, size_t handles, size_t data_bytes, size_t objects) {
        const size_t padding = form == Form::Short ? 0 : 0x10;
        const size_t headers = form == Form::Short ? sizeof(uint32_t)
                                                   : sizeof(CmifHeader) + (form == Form::Domain ? sizeof(DomainReplyHeader) : 0);
        raw = sizeof(uint32_t) * (handles ? 3 + handles : 2);
        payload = padding ? (raw + 0xF) & ~size_t{0xF} : raw;
        data = payload + headers;
        ids = data + data_bytes;
        end = raw + padding + ((headers + data_bytes + objects * sizeof(uint32_t) + 3) & ~size_t{3});
    }
    size_t raw_words() const { return (end - raw) / sizeof(uint32_t); }
};

// One request on its way through: the caller's buffer, the parsed message, and the form the reply takes.
struct Call {
    Session& session;
    uint32_t* words;
    size_t nwords;
    hipc::Message msg;
    Form form = Form::Plain;
    Domain* dom = nullptr;               // set with Form::Domain

    bool write(uint32_t result, const Outgoing& rsp, const std::vector<uint32_t>& ids);
    void reply(uint32_t result, Outgoing& rsp);
    void reply(uint32_t result) {
        Outgoing none;
        reply(result, none);
    }
    bool header(size_t at, CmifHeader& h) const {   // false: wrong signature. The caller has checked the length
        std::memcpy(&h, msg.raw.data() + at, sizeof h);
        return h.magic == kRequestMagic;
    }
    uint32_t malformed(const char* why) const {
        NXLOG_E(kTag, "%s: cannot read the message (type %u): %s", session.service->name().c_str(), msg.type, why);
        return kernel::kInvalidCombination;
    }
    void invoke(Service& svc, uint32_t cmd, size_t args_at, size_t args_size, std::vector<std::shared_ptr<Service>> passed);
    uint32_t domain_message();
    uint32_t control_to_domain(Outgoing& rsp);
    uint32_t control_copy_object(Outgoing& rsp);
    uint32_t control_clone(Outgoing& rsp);
    uint32_t control_pointer_buffer_size(Outgoing& rsp);
    void control();
    uint32_t run();
};

// Writes a reply over the request. False, with the buffer untouched, when it exceeds the buffer or the format's counts.
bool Call::write(uint32_t result, const Outgoing& rsp, const std::vector<uint32_t>& ids) {
    const size_t copies = rsp.copied.size(), moves = rsp.moved.size();
    const ReplyLayout at(form, copies + moves, rsp.bytes.size(), ids.size());
    if (copies > kMaxHandles || moves > kMaxHandles || at.raw_words() > kMaxRawWords || at.end > nwords * sizeof(uint32_t)) return false;

    auto* const base = reinterpret_cast<uint8_t*>(words);
    const auto put = [base](size_t where, const void* from, size_t bytes) {
        if (bytes) std::memcpy(base + where, from, bytes);
    };
    std::memset(base, 0, at.end);             // type 0, and every padding byte
    words[1] = static_cast<uint32_t>(at.raw_words());
    if (copies + moves) {
        words[1] |= 1u << 31;
        words[2] = static_cast<uint32_t>(copies << 1 | moves << 5);
        put(12, rsp.copied.data(), copies * sizeof(uint32_t));
        put(12 + copies * sizeof(uint32_t), rsp.moved.data(), moves * sizeof(uint32_t));
    }
    if (form == Form::Short) {
        put(at.payload, &result, sizeof result);
    } else {
        if (form == Form::Domain) {
            const DomainReplyHeader d{static_cast<uint32_t>(ids.size()), {}};
            put(at.payload, &d, sizeof d);
        }
        const CmifHeader h{kReplyMagic, 0, 0, result, 0};
        put(at.data - sizeof h, &h, sizeof h);
    }
    put(at.data, rsp.bytes.data(), rsp.bytes.size());
    put(at.ids, ids.data(), ids.size() * sizeof(uint32_t));
    return true;
}

// Answers with what the handler put out, or with the bare result when that is an error. Uses `rsp` up.
void Call::reply(uint32_t result, Outgoing& rsp) {
    const auto drop_output = [&rsp] {
        for (uint32_t h : rsp.moved) kernel::close_handle(h);
        rsp = {};
    };
    if (result != kernel::kOk) drop_output();

    std::vector<uint32_t> ids;
    bool complete = true;
    for (auto& object : rsp.services) {
        if (!object) continue;
        if (form == Form::Domain) {
            ids.push_back(domain_add(*dom, attach(std::move(object))));
            continue;
        }
        const uint32_t h = new_session_handle(std::move(object));
        complete = h != 0;
        if (!complete) break;
        rsp.moved.push_back(h);
    }
    if (complete && write(result, rsp, ids)) return;

    NXLOG_E(kTag, "%s: answer 0x%x dropped, %s (%zu data bytes, %zu copied and %zu moved handles, %zu objects, buffer of %zu words)",
            session.service->name().c_str(), result, complete ? "it does not fit" : "the handle table is full", rsp.bytes.size(),
            rsp.copied.size(), rsp.moved.size(), ids.size(), nwords);
    drop_output();
    for (uint32_t id : ids) domain_remove(*dom, id);
    if (!write(kNoSuchObject, rsp, {}))
        NXLOG_E(kTag, "%s: the caller gets no answer, its buffer is too small for a result", session.service->name().c_str());
}

// ---- requests ----------------------------------------------------------------------------------------------------------------
// Runs a command and answers it. `passed` holds the interfaces sent along as attached references: they keep an object that is released
// meanwhile alive, and are given up before the moved handles are closed, so that a session's end closes its service.
void Call::invoke(Service& svc, uint32_t cmd, size_t args_at, size_t args_size, std::vector<std::shared_ptr<Service>> passed) {
    Incoming req;
    req.number = cmd;
    req.args = std::span(msg.raw).subspan(args_at, args_size);
    req.copied = msg.copy;
    req.sender = msg.pid;
    req.message = &msg;
    req.services.reserve(passed.size());
    for (const auto& ref : passed) req.services.push_back(ref ? ref->shared_from_this() : nullptr);

    counters_of(svc).requests.fetch_add(1, std::memory_order_relaxed);

    Outgoing rsp;
    uint32_t result;
    try {
        result = svc.respond(req, rsp);
    } catch (const std::exception& e) {
        NXLOG_E(kTag, "%s cmd %u threw: %s", svc.name().c_str(), cmd, e.what());
        result = kernel::kInvalidState;
    } catch (...) {
        NXLOG_E(kTag, "%s cmd %u threw", svc.name().c_str(), cmd);
        result = kernel::kInvalidState;
    }
    NXLOG_T(kTag, "%s cmd %u: %zu bytes in, %zu bytes out, %zu objects -> 0x%x", svc.name().c_str(), cmd, args_size, rsp.bytes.size(),
            rsp.services.size(), result);

    if (result != kernel::kOk) rsp.services.clear();
    req.services.clear();
    passed.clear();
    for (uint32_t h : msg.move) kernel::close_handle(h);
    reply(result, rsp);
}

uint32_t Call::domain_message() {
    form = Form::Domain;
    DomainRequestHeader d;
    std::memcpy(&d, msg.raw.data(), sizeof d);
    if (d.kind == 2) {
        domain_remove(*dom, d.object);
        reply(kernel::kOk);
        return kernel::kOk;
    }
    if (d.kind != 1) {
        NXLOG_W(kTag, "%s: domain message of kind %u is neither command nor release", session.service->name().c_str(), d.kind);
        reply(kNoSuchObject);
        return kernel::kOk;
    }
    const size_t ids_at = sizeof d + d.raw_size;
    if (d.raw_size < sizeof(CmifHeader)) return malformed("domain raw size below the request header");
    if (ids_at + d.object_count * sizeof(uint32_t) > msg.raw.size()) return malformed("domain raw size or object count too large");

    CmifHeader h;
    if (!header(sizeof d, h)) {
        reply(kNoSuchObject);
        return kernel::kOk;
    }
    std::shared_ptr<Service> target;
    std::vector<std::shared_ptr<Service>> passed(d.object_count);
    {
        std::lock_guard lk(state().session_mu);
        target = domain_find_locked(*dom, d.object);
        for (size_t i = 0; i < passed.size(); i++) {
            uint32_t id;
            std::memcpy(&id, msg.raw.data() + ids_at + i * sizeof id, sizeof id);
            passed[i] = domain_find_locked(*dom, id);
        }
    }
    if (!target) {
        NXLOG_W(kTag, "%s: cmd %u went to object %u, which the domain does not hold", session.service->name().c_str(), h.value, d.object);
        reply(kNoSuchObject);
        return kernel::kOk;
    }
    invoke(*target, h.value, sizeof d + sizeof h, d.raw_size - sizeof h, std::move(passed));
    return kernel::kOk;
}

// ---- control messages: each fills the response and gives the result ----
uint32_t Call::control_to_domain(Outgoing& rsp) {
    make_domain(session);
    rsp.put(uint32_t{1});                    // the number of the session's own service
    return kernel::kOk;
}

uint32_t Call::control_copy_object(Outgoing& rsp) {
    const Domain* d = domain_of(session);
    if (!d) return kernel::kInvalidState;
    uint32_t id = 0;                          // never an object's number: what a message without one asks for
    if (msg.raw.size() >= sizeof(CmifHeader) + sizeof id) std::memcpy(&id, msg.raw.data() + sizeof(CmifHeader), sizeof id);
    auto ref = domain_find(*d, id);
    if (!ref) return kNoSuchObject;
    const uint32_t h = add_session(std::move(ref));
    if (!h) return kernel::kOutOfResource;
    rsp.moved.push_back(h);
    return kernel::kOk;
}

uint32_t Call::control_clone(Outgoing& rsp) {
    std::shared_ptr<Domain> shared;
    {
        std::lock_guard lk(state().session_mu);
        shared = session.domain;
    }
    const uint32_t h = add_session(session.service, std::move(shared));
    if (!h) return kernel::kOutOfResource;
    rsp.moved.push_back(h);
    return kernel::kOk;
}

uint32_t Call::control_pointer_buffer_size(Outgoing& rsp) {
    rsp.put(kPointerBufferSize);
    return kernel::kOk;
}

void Call::control() {
    static constexpr uint32_t (Call::*kCommands[])(Outgoing&) = {
        &Call::control_to_domain, &Call::control_copy_object, &Call::control_clone, &Call::control_pointer_buffer_size,
        &Call::control_clone,                 // with a tag, which is ignored
    };
    CmifHeader h;
    if (!header(0, h)) return reply(kNoSuchObject);
    if (h.value >= std::size(kCommands)) {
        NXLOG_W(kTag, "%s: control command %u is unknown", session.service->name().c_str(), h.value);
        return reply(kernel::kNotImplemented);
    }
    Outgoing rsp;
    const uint32_t result = (this->*kCommands[h.value])(rsp);
    reply(result, rsp);
}

uint32_t Call::run() {
    // The close message of newer firmware is a bare header. Its type number lies in the range hipc::parse expects aligned raw data for,
    // so it is recognised before parsing.
    const bool tipc_close = nwords >= 2 && static_cast<uint16_t>(words[0]) == kTipcClose;
    std::string why;
    if (!tipc_close && !hipc::parse(words, nwords, msg, &why)) return malformed(why.c_str());
    if (tipc_close || msg.type == hipc::kRelease) {
        words[0] = words[1] = 0;              // the handle stays valid: the guest closes it itself
        return kernel::kOk;
    }

    const auto passed_sessions = [&] {
        std::vector<std::shared_ptr<Service>> v;
        v.reserve(msg.move.size());
        for (uint32_t h : msg.move) {
            const auto s = kernel::object_as<Session>(h);
            v.push_back(s ? s->service : nullptr);
        }
        return v;
    };
    if (hipc::is_tipc(msg.type)) {
        form = Form::Short;
        invoke(*session.service, msg.type - hipc::kTipcBase, 0, msg.raw.size(), passed_sessions());
        return kernel::kOk;
    }
    const bool is_control = msg.type == hipc::kInvoke2ManagerMethodOld || msg.type == hipc::kInvoke2ManagerMethod;
    const bool is_command = msg.type == hipc::kInvokeMethod || msg.type == hipc::kInvokeManagerMethod ||
                            msg.type == hipc::kInvoke2MethodOld || msg.type == hipc::kInvoke2Method;
    if (!is_control && !is_command) return malformed("unknown type");
    if (msg.raw.size() < sizeof(CmifHeader)) return malformed("raw data shorter than its header");
    if (is_control) {
        control();
        return kernel::kOk;
    }
    dom = domain_of(session);
    if (dom) return domain_message();
    CmifHeader h;
    if (!header(0, h)) {
        reply(kNoSuchObject);
        return kernel::kOk;
    }
    invoke(*session.service, h.value, sizeof h, msg.raw.size() - sizeof h, passed_sessions());
    return kernel::kOk;
}

struct PendingScope {
    PendingScope() { ++state().pending; }
    ~PendingScope() { --state().pending; }
};

}  // namespace

uint32_t send_request(uint32_t session_handle, uint64_t msg_addr, uint64_t msg_size) {
    const PendingScope pending;
    const auto session = kernel::object_as<Session>(session_handle);
    if (!session) return kernel::kInvalidHandle;
    if (!msg_addr) return kernel::kInvalidAddress;
    Call call{.session = *session,
              .words = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(msg_addr)),
              .nwords = static_cast<size_t>(std::min(msg_size, kMaxMessageBytes) / sizeof(uint32_t)),
              .msg = {}};
    return call.run();
}

}  // namespace nxrt::ipc
